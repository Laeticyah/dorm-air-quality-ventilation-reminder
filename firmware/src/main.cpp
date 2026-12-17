#include <Arduino.h>
#include <ArduinoJson.h>
#include <DHT.h>
#include <LittleFS.h>
#include <MQTT.h>
#include <Preferences.h>
#include <WiFi.h>
#include <esp32-hal-rgb-led.h>
#include <esp_task_wdt.h>
#include <math.h>
#include <time.h>

#include "config.h"

// ---------------------------------------------------------------------------
// Local fallback alarm
// The backend is the source of truth for the web UI; this small state machine
// lets the hardware still indicate a problem when the network is unavailable.
// ---------------------------------------------------------------------------
struct AlarmLimits {
  float noticeLo;
  float noticeHi;
  float warnLo;
  float warnHi;
  float alertLo;
  float alertHi;
};

constexpr AlarmLimits TEMP_ALARM = {
    TEMP_NOTICE_LO, TEMP_NOTICE_HI, TEMP_WARN_LO,
    TEMP_WARN_HI, TEMP_ALERT_LO, TEMP_ALERT_HI};
constexpr AlarmLimits HUMI_ALARM = {
    HUMI_NOTICE_LO, HUMI_NOTICE_HI, HUMI_WARN_LO,
    HUMI_WARN_HI, HUMI_ALERT_LO, HUMI_ALERT_HI};
constexpr AlarmLimits AQ_ALARM = {
    AQ_NOTICE_LO, AQ_NOTICE_HI, AQ_WARN_LO,
    AQ_WARN_HI, AQ_ALERT_LO, AQ_ALERT_HI};

struct DebouncedAlarm {
  uint8_t level = 0;
  uint8_t pendingLevel = 0;
  uint8_t pendingCount = 0;
};

struct BuzzStep {
  uint16_t onMs;
  uint16_t gapMs;
};

constexpr BuzzStep SHORT_BEEP_PATTERN[] = {
    {150, 150}, {150, 150}, {150, 600}};
constexpr BuzzStep LONG_BEEP_PATTERN[] = {{10000, 60000}};

DebouncedAlarm tempAlarm;
DebouncedAlarm humiAlarm;
DebouncedAlarm aqAlarm;
uint8_t dhtFailureCount = 0;
uint8_t mqFailureCount = 0;
bool sensorFault = false;
uint8_t indicatedAlarmLevel = 0;
uint32_t lastReminderAt = 0;
const BuzzStep *buzzPattern = nullptr;
uint8_t buzzStepCount = 0;
uint8_t buzzStepIndex = 0;
bool buzzOutputOn = false;
uint32_t buzzPhaseStarted = 0;

// ---------------------------------------------------------------------------
// Devices and connectivity
// ---------------------------------------------------------------------------
DHT dht(DHT_PIN, DHT_TYPE);
WiFiClient wifiClient;
MQTTClient mqtt(1024);
Preferences preferences;
float mq135R0 = MQ135_DEFAULT_R0_KOHM;

String dataTopic;
String statusTopic;
String clientId;
bool mqttReady() { return WiFi.status() == WL_CONNECTED && mqtt.connected(); }
bool wifiWasConnected = false;
bool mqttWasConnected = false;
bool timeConfigured = false;
uint32_t lastWifiAttempt = 0;
uint32_t lastMqttAttempt = 0;
uint32_t wifiRetryDelay = WIFI_RETRY_MIN_MS;
uint32_t mqttRetryDelay = MQTT_RETRY_MIN_MS;
uint32_t lastSampleAt = 0;
uint32_t lastCacheFlushAt = 0;
uint32_t lastTxSuccessAt = 0;
uint32_t lastRgbUpdateAt = 0;
String serialCommand;

// ---------------------------------------------------------------------------
// Persistent offline cache: a 600-slot fixed-size ring on LittleFS.
// ---------------------------------------------------------------------------
constexpr char CACHE_FILE[] = "/air-cache.bin";
constexpr uint32_t CACHE_MAGIC = 0x41495231UL;
constexpr uint16_t CACHE_HEADER_BYTES = 12;
constexpr uint16_t CACHE_MAX_PAYLOAD = CACHE_RECORD_BYTES - CACHE_HEADER_BYTES;
uint32_t cacheNextSeq = 1;
uint32_t cacheOldestSeq = 1;
uint16_t cacheCount = 0;

struct Measurement {
  bool dhtValid = false;
  bool mqValid = false;
  float temperature = NAN;
  float humidity = NAN;
  float rsKohm = NAN;
  float aqIndex = NAN;
  int aqRaw = 0;
};

void writeU32(uint8_t *target, uint32_t value) {
  memcpy(target, &value, sizeof(value));
}

uint32_t readU32(const uint8_t *source) {
  uint32_t value = 0;
  memcpy(&value, source, sizeof(value));
  return value;
}

void writeU16(uint8_t *target, uint16_t value) {
  memcpy(target, &value, sizeof(value));
}

uint16_t readU16(const uint8_t *source) {
  uint16_t value = 0;
  memcpy(&value, source, sizeof(value));
  return value;
}

void resetCacheIndex() {
  cacheNextSeq = 1;
  cacheOldestSeq = 1;
  cacheCount = 0;
}

void initCache() {
  if (!LittleFS.exists(CACHE_FILE)) {
    resetCacheIndex();
    return;
  }
  File file = LittleFS.open(CACHE_FILE, FILE_READ);
  if (!file) {
    resetCacheIndex();
    return;
  }
  const size_t fileSize = file.size();
  uint32_t highestSequence = 0;
  uint16_t validRecords = 0;
  for (uint16_t slot = 0; slot < CACHE_SLOT_COUNT; slot++) {
    const size_t offset = static_cast<size_t>(slot) * CACHE_RECORD_BYTES;
    if (offset + CACHE_HEADER_BYTES > fileSize) break;
    uint8_t header[CACHE_HEADER_BYTES];
    if (!file.seek(offset) || file.read(header, sizeof(header)) != sizeof(header)) {
      break;
    }
    const uint32_t magic = readU32(header);
    const uint32_t sequence = readU32(header + 4);
    const uint16_t length = readU16(header + 8);
    if (magic == CACHE_MAGIC && sequence > 0 && length > 0 &&
        length <= CACHE_MAX_PAYLOAD) {
      validRecords++;
      highestSequence = max(highestSequence, sequence);
    }
  }
  file.close();
  if (validRecords == 0) {
    LittleFS.remove(CACHE_FILE);
    resetCacheIndex();
    return;
  }
  cacheCount = min<uint16_t>(validRecords, CACHE_SLOT_COUNT);
  cacheNextSeq = highestSequence + 1;
  cacheOldestSeq = highestSequence - cacheCount + 1;
  Serial.printf("[CACHE] restored count=%u next=%lu\n", cacheCount,
                static_cast<unsigned long>(cacheNextSeq));
}

void cacheAppend(const String &payload) {
  if (payload.length() == 0 || payload.length() > CACHE_MAX_PAYLOAD) {
    Serial.printf("[CACHE] drop oversized payload=%u\n",
                  static_cast<unsigned>(payload.length()));
    return;
  }
  File file = LittleFS.open(CACHE_FILE, "r+");
  if (!file) {
    file = LittleFS.open(CACHE_FILE, FILE_WRITE);
    if (file) file.close();
    file = LittleFS.open(CACHE_FILE, "r+");
  }
  if (!file) {
    Serial.println("[CACHE] cannot open cache file");
    return;
  }
  const uint32_t sequence = cacheNextSeq;
  const uint16_t slot = static_cast<uint16_t>((sequence - 1) % CACHE_SLOT_COUNT);
  const size_t offset = static_cast<size_t>(slot) * CACHE_RECORD_BYTES;
  uint8_t record[CACHE_RECORD_BYTES] = {0};
  writeU32(record, CACHE_MAGIC);
  writeU32(record + 4, sequence);
  writeU16(record + 8, static_cast<uint16_t>(payload.length()));
  memcpy(record + CACHE_HEADER_BYTES, payload.c_str(), payload.length());
  const bool ok = file.seek(offset) &&
                  file.write(record, sizeof(record)) == sizeof(record);
  file.close();
  if (!ok) {
    Serial.println("[CACHE] write failed");
    return;
  }
  if (cacheCount >= CACHE_SLOT_COUNT) {
    cacheOldestSeq++;
  } else {
    cacheCount++;
  }
  cacheNextSeq++;
}

bool cacheRead(uint32_t sequence, char *payload, size_t &length) {
  const uint16_t slot = static_cast<uint16_t>((sequence - 1) % CACHE_SLOT_COUNT);
  const size_t offset = static_cast<size_t>(slot) * CACHE_RECORD_BYTES;
  File file = LittleFS.open(CACHE_FILE, FILE_READ);
  if (!file) return false;
  uint8_t header[CACHE_HEADER_BYTES];
  if (!file.seek(offset) || file.read(header, sizeof(header)) != sizeof(header)) {
    file.close();
    return false;
  }
  const uint32_t magic = readU32(header);
  const uint32_t storedSequence = readU32(header + 4);
  length = readU16(header + 8);
  if (magic != CACHE_MAGIC || storedSequence != sequence || length == 0 ||
      length > CACHE_MAX_PAYLOAD) {
    file.close();
    return false;
  }
  const size_t read = file.read(reinterpret_cast<uint8_t *>(payload), length);
  file.close();
  if (read != length) return false;
  payload[length] = '\0';
  return true;
}

void cacheErase(uint32_t sequence) {
  const uint16_t slot = static_cast<uint16_t>((sequence - 1) % CACHE_SLOT_COUNT);
  const size_t offset = static_cast<size_t>(slot) * CACHE_RECORD_BYTES;
  File file = LittleFS.open(CACHE_FILE, "r+");
  if (!file) return;
  uint8_t zero[CACHE_HEADER_BYTES] = {0};
  if (file.seek(offset)) file.write(zero, sizeof(zero));
  file.close();
}

void clearCacheIfEmpty() {
  if (cacheCount != 0) return;
  if (LittleFS.exists(CACHE_FILE)) LittleFS.remove(CACHE_FILE);
  resetCacheIndex();
}

void flushCache(uint32_t now) {
  if (cacheCount == 0 || !mqttReady()) return;
  if (now - lastCacheFlushAt < CACHE_FLUSH_INTERVAL_MS) return;
  lastCacheFlushAt = now;
  for (uint8_t index = 0; index < CACHE_FLUSH_PER_CYCLE && cacheCount > 0;
       index++) {
    char payload[CACHE_MAX_PAYLOAD + 1];
    size_t length = 0;
    if (!cacheRead(cacheOldestSeq, payload, length)) {
      Serial.println("[CACHE] corrupt record dropped");
      cacheErase(cacheOldestSeq);
      cacheOldestSeq++;
      cacheCount--;
      continue;
    }
    JsonDocument doc;
    if (deserializeJson(doc, payload, length)) {
      Serial.println("[CACHE] invalid JSON record dropped");
      cacheErase(cacheOldestSeq);
      cacheOldestSeq++;
      cacheCount--;
      continue;
    }
    doc["flag"] = "CACHED";
    String replay;
    serializeJson(doc, replay);
    if (!mqtt.publish(dataTopic.c_str(), replay, false, 1)) {
      Serial.printf("[CACHE] publish failed fc=%u\n", mqtt.lastError());
      break;
    }
    lastTxSuccessAt = now;
    cacheErase(cacheOldestSeq);
    cacheOldestSeq++;
    cacheCount--;
    esp_task_wdt_reset();
  }
  clearCacheIfEmpty();
}

// ---------------------------------------------------------------------------
// Sensors
// ---------------------------------------------------------------------------
float readMqResistance(int &averageRaw) {
  long sum = 0;
  const int samples = 20;
  for (int index = 0; index < samples; index++) {
    sum += analogRead(MQ135_PIN);
    delay(2);
  }
  averageRaw = static_cast<int>(sum / samples);
  const float pinVoltage = (sum / static_cast<float>(samples)) * 3.3f / 4095.0f;
  const float sensorVoltage = pinVoltage * MQ135_DIVIDER;
  if (sensorVoltage < 0.02f || sensorVoltage >= MQ135_VC) return NAN;
  return (MQ135_VC - sensorVoltage) / sensorVoltage * MQ135_RL_KOHM;
}

Measurement readMeasurement() {
  Measurement result;
  const float temperature = dht.readTemperature();
  const float humidity = dht.readHumidity();
  result.dhtValid = !isnan(temperature) && !isnan(humidity) &&
                    temperature >= -40.0f && temperature <= 80.0f &&
                    humidity >= 0.0f && humidity <= 100.0f;
  if (result.dhtValid) {
    result.temperature = temperature;
    result.humidity = humidity;
    dhtFailureCount = 0;
  } else if (dhtFailureCount < 2) {
    dhtFailureCount++;
  }

  int raw = 0;
  const float rs = readMqResistance(raw);
  if (!isnan(rs) && rs > 0.0f && raw > 0) {
    result.mqValid = true;
    result.aqRaw = raw;
    result.rsKohm = rs;
    result.aqIndex = mq135R0 / rs;
    mqFailureCount = 0;
  } else if (mqFailureCount < 2) {
    mqFailureCount++;
  }
  sensorFault = dhtFailureCount >= 2 || mqFailureCount >= 2;
  return result;
}

String buildReadingPayload(const Measurement &measurement) {
  JsonDocument doc;
  if (USE_LEGACY_TOPIC) {
    // Keep the field names used by the course's dorm/{room}/env contract.
    // sensor_status and flag are additive fields used by our backend for
    // fault tracking and cached replay.
    const time_t now = time(nullptr);
    if (now > 100000) doc["ts"] = static_cast<uint32_t>(now);
    else doc["ts"] = nullptr;
    doc["dev"] = DEVICE_ID;
    doc["room"] = ROOM;
    if (measurement.dhtValid) {
      doc["t"] = measurement.temperature;
      doc["h"] = measurement.humidity;
    } else {
      doc["t"] = nullptr;
      doc["h"] = nullptr;
    }
    if (measurement.mqValid) {
      doc["rs"] = measurement.rsKohm;
      doc["aq"] = measurement.aqIndex;
      doc["aq_raw"] = measurement.aqRaw;
    } else {
      doc["rs"] = nullptr;
      doc["aq"] = nullptr;
      doc["aq_raw"] = nullptr;
    }
    doc["sensor_status"] = sensorFault ? "SENSOR_ERR" : "OK";
    doc["rssi"] = WiFi.RSSI();
    doc["flag"] = sensorFault ? "SENSOR_ERR" : "OK";
    String payload;
    serializeJson(doc, payload);
    return payload;
  }
  doc["device_id"] = DEVICE_ID;
  doc["room"] = ROOM;
  const time_t now = time(nullptr);
  if (now > 100000) doc["ts"] = static_cast<uint32_t>(now);
  else doc["ts"] = nullptr;
  if (measurement.dhtValid) {
    doc["temp"] = measurement.temperature;
    doc["humi"] = measurement.humidity;
  } else {
    doc["temp"] = nullptr;
    doc["humi"] = nullptr;
  }
  if (measurement.mqValid) {
    doc["aq_raw"] = measurement.aqRaw;
    doc["aq_index"] = measurement.aqIndex;
    doc["rs_kohm"] = measurement.rsKohm;
  } else {
    doc["aq_raw"] = nullptr;
    doc["aq_index"] = nullptr;
    doc["rs_kohm"] = nullptr;
  }
  doc["co2_ppm"] = nullptr;
  doc["co2_valid"] = false;
  doc["sensor_status"] = sensorFault ? "SENSOR_ERR" : "OK";
  doc["rssi"] = WiFi.RSSI();
  doc["flag"] = sensorFault ? "SENSOR_ERR" : "OK";
  String payload;
  serializeJson(doc, payload);
  return payload;
}

// ---------------------------------------------------------------------------
// Local alarm state, beeper and LEDs
// ---------------------------------------------------------------------------
bool limitEnabled(float limit) { return limit > -1000.0f; }

uint8_t rawLevel(float value, const AlarmLimits &limits) {
  if (limitEnabled(limits.alertHi) && value > limits.alertHi) return 3;
  if (limitEnabled(limits.alertLo) && value < limits.alertLo) return 3;
  if (limitEnabled(limits.warnHi) && value > limits.warnHi) return 2;
  if (limitEnabled(limits.warnLo) && value < limits.warnLo) return 2;
  if (limitEnabled(limits.noticeHi) && value > limits.noticeHi) return 1;
  if (limitEnabled(limits.noticeLo) && value < limits.noticeLo) return 1;
  return 0;
}

uint8_t effectiveLevel(float value, const AlarmLimits &limits,
                       uint8_t currentLevel) {
  uint8_t effective = rawLevel(value, limits);
  for (uint8_t rank = 1; rank <= currentLevel; rank++) {
    float high = NO_LIMIT;
    float low = NO_LIMIT;
    if (rank == 1) {
      high = limits.noticeHi;
      low = limits.noticeLo;
    } else if (rank == 2) {
      high = limits.warnHi;
      low = limits.warnLo;
    } else if (rank == 3) {
      high = limits.alertHi;
      low = limits.alertLo;
    }
    if (limitEnabled(high) && value > high * (1.0f - LOCAL_ALARM_HYSTERESIS)) {
      effective = max(effective, rank);
    }
    if (limitEnabled(low) && value < low * (1.0f + LOCAL_ALARM_HYSTERESIS)) {
      effective = max(effective, rank);
    }
  }
  return effective;
}

void updateLocalMetric(DebouncedAlarm &state, float value,
                       const AlarmLimits &limits) {
  const uint8_t desired = effectiveLevel(value, limits, state.level);
  if (desired == state.level) {
    state.pendingLevel = 0;
    state.pendingCount = 0;
    return;
  }
  if (state.pendingLevel == desired) {
    state.pendingCount++;
  } else {
    state.pendingLevel = desired;
    state.pendingCount = 1;
  }
  if (state.pendingCount >= LOCAL_ALARM_CONSECUTIVE) {
    state.level = desired;
    state.pendingLevel = 0;
    state.pendingCount = 0;
  }
}

void setBuzzer(bool on) {
  if (!BUZZER_ENABLED) return;
  const uint8_t level = on == BUZZER_ACTIVE_HIGH ? HIGH : LOW;
  digitalWrite(BUZZER_PIN, level);
  buzzOutputOn = on;
}

void setLed(uint8_t pin, bool on) {
  if (!EXTERNAL_LEDS_ENABLED) return;
  const uint8_t level = on == LED_ACTIVE_HIGH ? HIGH : LOW;
  digitalWrite(pin, level);
}

void stopBuzzPattern() {
  buzzPattern = nullptr;
  buzzStepCount = 0;
  buzzStepIndex = 0;
  setBuzzer(false);
}

void startBuzzPattern(uint8_t level) {
  if (!BUZZER_ENABLED) return;
  stopBuzzPattern();
  if (level == 2) {
    buzzPattern = SHORT_BEEP_PATTERN;
    buzzStepCount = sizeof(SHORT_BEEP_PATTERN) / sizeof(SHORT_BEEP_PATTERN[0]);
  } else if (level == 3) {
    buzzPattern = LONG_BEEP_PATTERN;
    buzzStepCount = sizeof(LONG_BEEP_PATTERN) / sizeof(LONG_BEEP_PATTERN[0]);
  } else {
    return;
  }
  buzzStepIndex = 0;
  buzzPhaseStarted = millis();
  setBuzzer(true);
}

void serviceBuzzPattern(uint32_t now) {
  if (buzzPattern == nullptr || buzzStepCount == 0) return;
  const BuzzStep &step = buzzPattern[buzzStepIndex];
  if (buzzOutputOn) {
    if (now - buzzPhaseStarted >= step.onMs) {
      setBuzzer(false);
      buzzPhaseStarted = now;
    }
    return;
  }
  if (now - buzzPhaseStarted < step.gapMs) return;
  buzzStepIndex++;
  if (buzzStepIndex >= buzzStepCount) {
    buzzPattern = nullptr;
    return;
  }
  buzzPhaseStarted = now;
  setBuzzer(true);
}

void updateLocalAlarm(const Measurement &measurement) {
  if (!sensorFault) {
    if (measurement.dhtValid) {
      updateLocalMetric(tempAlarm, measurement.temperature, TEMP_ALARM);
      updateLocalMetric(humiAlarm, measurement.humidity, HUMI_ALARM);
    }
    if (measurement.mqValid) {
      updateLocalMetric(aqAlarm, measurement.aqIndex, AQ_ALARM);
    }
  }
  const uint8_t level = sensorFault ? 0 : max(tempAlarm.level, max(humiAlarm.level, aqAlarm.level));
  const uint32_t now = millis();
  if (level != indicatedAlarmLevel) {
    indicatedAlarmLevel = level;
    if (level == 0 || level == 1) {
      stopBuzzPattern();
    } else {
      startBuzzPattern(level);
    }
    lastReminderAt = now;
  } else if (level >= 2 && now - lastReminderAt >= LOCAL_ALARM_REMINDER_MS) {
    startBuzzPattern(level);
    lastReminderAt = now;
  }
}

void serviceLeds(uint32_t now) {
  if (sensorFault) {
    const bool blink = (now / 200) % 2 == 0;
    setLed(LED_GREEN_PIN, false);
    setLed(LED_RED_PIN, blink);
    return;
  }
  switch (indicatedAlarmLevel) {
    case 1:
      setLed(LED_GREEN_PIN, true);
      setLed(LED_RED_PIN, false);
      break;
    case 2:
      setLed(LED_GREEN_PIN, false);
      setLed(LED_RED_PIN, (now / 400) % 2 == 0);
      break;
    case 3:
      setLed(LED_GREEN_PIN, false);
      setLed(LED_RED_PIN, true);
      break;
    default:
      setLed(LED_GREEN_PIN, false);
      setLed(LED_RED_PIN, false);
      break;
  }
}

void serviceRgbStatus(uint32_t now) {
  if (!RGB_STATUS_ENABLED) return;
  if (now - lastRgbUpdateAt < RGB_REFRESH_MS) return;
  lastRgbUpdateAt = now;
  uint8_t red = 0;
  uint8_t green = 0;
  uint8_t blue = 0;
  const uint8_t bright = RGB_LED_BRIGHTNESS;
  const auto pulse = [now](uint32_t period, uint32_t onMs) {
    return (now % period) < onMs;
  };
  if (sensorFault) {
    if (pulse(450, 150)) {
      red = bright;
      green = bright / 2;
    }
  } else if (indicatedAlarmLevel == 3) {
    if (pulse(600, 300)) red = bright;
  } else if (indicatedAlarmLevel == 2) {
    if (pulse(1000, 120)) red = bright;
  } else if (indicatedAlarmLevel == 1) {
    if (pulse(1000, 120)) {
      red = bright;
      green = bright / 2;
    }
  } else if (WiFi.status() != WL_CONNECTED) {
    if (pulse(1000, 120)) blue = bright;
  } else if (!mqttReady()) {
    if (pulse(1000, 120)) {
      red = bright;
      green = bright / 2;
    }
  } else if (lastTxSuccessAt == 0 || now - lastTxSuccessAt >= 15000) {
    if (pulse(600, 300)) red = bright;
  } else if (pulse(1000, 150)) {
    green = bright;
  }
  rgbLedWrite(RGB_LED_PIN, red, green, blue);
}

// ---------------------------------------------------------------------------
// Wi-Fi / MQTT
// ---------------------------------------------------------------------------
void serviceWifi(uint32_t now) {
  const bool connected = WiFi.status() == WL_CONNECTED;
  if (connected != wifiWasConnected) {
    wifiWasConnected = connected;
    if (connected) {
      Serial.printf("[WIFI] Connected; ip=%s rssi=%d\n",
                    WiFi.localIP().toString().c_str(), WiFi.RSSI());
      wifiRetryDelay = WIFI_RETRY_MIN_MS;
    } else {
      Serial.printf("[WIFI] Disconnected; status=%d\n",
                    static_cast<int>(WiFi.status()));
      mqttRetryDelay = MQTT_RETRY_MIN_MS;
    }
  }
  if (connected) {
    if (!timeConfigured) {
      configTime(8 * 3600, 0, "pool.ntp.org", "ntp.aliyun.com");
      timeConfigured = true;
    }
    return;
  }
  if (now - lastWifiAttempt < wifiRetryDelay) return;
  lastWifiAttempt = now;
  Serial.printf("[WIFI] Connecting; retry_ms=%lu\n",
                static_cast<unsigned long>(wifiRetryDelay));
  WiFi.mode(WIFI_STA);
  WiFi.begin(WIFI_SSID, WIFI_PASSWORD);
  wifiRetryDelay = min(wifiRetryDelay * 2, WIFI_RETRY_MAX_MS);
}

void serviceMqtt(uint32_t now) {
  if (WiFi.status() != WL_CONNECTED) return;
  if (mqtt.connected()) {
    if (!mqttWasConnected) {
      mqttWasConnected = true;
      mqttRetryDelay = MQTT_RETRY_MIN_MS;
      Serial.println("[MQTT] Connected");
    }
    return;
  }
  if (now - lastMqttAttempt < mqttRetryDelay) return;
  lastMqttAttempt = now;
  mqtt.setWill(statusTopic.c_str(), "offline", true, 1);
  Serial.printf("[MQTT] Connecting to %s:%u\n", MQTT_HOST, MQTT_PORT);
  const bool connected = strlen(MQTT_USERNAME) > 0
                             ? mqtt.connect(clientId.c_str(), MQTT_USERNAME, MQTT_PASSWORD)
                             : mqtt.connect(clientId.c_str());
  if (connected) {
    mqttWasConnected = true;
    mqttRetryDelay = MQTT_RETRY_MIN_MS;
    Serial.println("[MQTT] Connected");
    const bool statusPublished = mqtt.publish(statusTopic.c_str(), "online", true, 1);
    if (statusPublished) lastTxSuccessAt = now;
    Serial.printf("[MQTT] status_publish=%s\n", statusPublished ? "OK" : "FAILED");
    lastCacheFlushAt = now - CACHE_FLUSH_INTERVAL_MS;
  } else {
    mqttWasConnected = false;
    Serial.printf("[MQTT] Connect failed, error=%u return=%u retry_ms=%lu\n",
                  static_cast<unsigned>(mqtt.lastError()),
                  static_cast<unsigned>(mqtt.returnCode()),
                  static_cast<unsigned long>(mqttRetryDelay));
    mqttRetryDelay = min(mqttRetryDelay * 2, MQTT_RETRY_MAX_MS);
  }
}

// ---------------------------------------------------------------------------
// Serial diagnostics / calibration
// ---------------------------------------------------------------------------
void processSerialCommand(String command) {
  command.trim();
  command.toLowerCase();
  if (command == "calibrate") {
    int raw = 0;
    const float rs = readMqResistance(raw);
    if (isnan(rs) || rs <= 0.0f || raw <= 0) {
      Serial.println("[CAL] MQ-135 read failed; calibration not changed.");
      return;
    }
    mq135R0 = rs;
    preferences.putFloat("mq135_r0", mq135R0);
    Serial.printf("[CAL] clean-air R0=%.2f kOhm; next aq_index baseline=1.00\n",
                  mq135R0);
    return;
  }
  if (command == "status") {
    Serial.printf(
        "[STATUS] wifi=%d mqtt=%d cache=%u r0=%.2f local_level=%u fault=%d\n",
        WiFi.status() == WL_CONNECTED ? 1 : 0, mqtt.connected() ? 1 : 0,
        cacheCount, mq135R0, indicatedAlarmLevel, sensorFault ? 1 : 0);
    return;
  }
  if (command.length() > 0) {
    Serial.printf("[CMD] unknown command: %s\n", command.c_str());
  }
}

void pollSerialCommands() {
  while (Serial.available() > 0) {
    const char character = static_cast<char>(Serial.read());
    if (character == '\r' || character == '\n') {
      if (serialCommand.length() > 0) {
        processSerialCommand(serialCommand);
        serialCommand = "";
      }
    } else if (serialCommand.length() < 48) {
      serialCommand += character;
    }
  }
}

// ---------------------------------------------------------------------------
// Sampling and publishing
// ---------------------------------------------------------------------------
void takeAndPublishMeasurement() {
  Measurement measurement = readMeasurement();
  updateLocalAlarm(measurement);
  const String payload = buildReadingPayload(measurement);
  if (measurement.dhtValid || measurement.mqValid) {
    Serial.printf(
        "[SAMPLE] temp=%.1f humi=%.1f aq=%.2f rs=%.1f fault=%d level=%u\n",
        measurement.temperature, measurement.humidity, measurement.aqIndex,
        measurement.rsKohm, sensorFault ? 1 : 0, indicatedAlarmLevel);
  } else {
    Serial.printf("[SAMPLE] sensor read failed; fault=%d\n", sensorFault ? 1 : 0);
  }
  if (mqttReady()) {
    const bool published = mqtt.publish(dataTopic.c_str(), payload, false, 1);
    if (published) {
      lastTxSuccessAt = millis();
      Serial.printf("[PUB] OK topic=%s\n", dataTopic.c_str());
    } else {
      Serial.printf("[PUB] FAILED topic=%s error=%u\n", dataTopic.c_str(),
                    static_cast<unsigned>(mqtt.lastError()));
      cacheAppend(payload);
    }
  } else {
    cacheAppend(payload);
    Serial.printf("[CACHE] queued offline count=%u\n", cacheCount);
  }
}

void setup() {
  Serial.begin(115200);
  delay(300);

  if (BUZZER_ENABLED) pinMode(BUZZER_PIN, OUTPUT);
  if (EXTERNAL_LEDS_ENABLED) {
    pinMode(LED_GREEN_PIN, OUTPUT);
    pinMode(LED_RED_PIN, OUTPUT);
  }
  if (RGB_STATUS_ENABLED) rgbLedWrite(RGB_LED_PIN, 0, 0, 0);
  setBuzzer(false);
  setLed(LED_GREEN_PIN, false);
  setLed(LED_RED_PIN, false);

  analogReadResolution(12);
  analogSetPinAttenuation(MQ135_PIN, ADC_11db);
  dht.begin();

  if (!LittleFS.begin(true)) {
    Serial.println("[FS] LittleFS mount failed; offline cache disabled");
  }
  initCache();

  preferences.begin("dorm-air", false);
  mq135R0 = preferences.getFloat("mq135_r0", MQ135_DEFAULT_R0_KOHM);

  esp_task_wdt_config_t watchdogConfig = {
      WATCHDOG_TIMEOUT_MS, 0, true};
  if (esp_task_wdt_init(&watchdogConfig) == ESP_ERR_INVALID_STATE) {
    esp_task_wdt_reconfigure(&watchdogConfig);
  }
  esp_task_wdt_add(nullptr);

  if (USE_LEGACY_TOPIC) {
    dataTopic = "dorm/" + String(ROOM) + "/env";
    statusTopic = "dorm/" + String(ROOM) + "/status";
  } else {
    dataTopic = "home/" + String(ROOM) + "/" + String(DEVICE_ID) + "/data";
    statusTopic = "home/" + String(ROOM) + "/" + String(DEVICE_ID) + "/status";
  }
  clientId = String(DEVICE_ID) + "-" + String(static_cast<uint32_t>(ESP.getEfuseMac()), HEX);

  WiFi.mode(WIFI_STA);
  WiFi.setSleep(false);
  WiFi.begin(WIFI_SSID, WIFI_PASSWORD);
  lastWifiAttempt = millis();
  configTime(8 * 3600, 0, "pool.ntp.org", "ntp.aliyun.com");
  timeConfigured = true;

  mqtt.begin(MQTT_HOST, MQTT_PORT, wifiClient);
  mqtt.setOptions(30, true, 1500);
  lastSampleAt = millis();
  lastCacheFlushAt = millis();

  Serial.printf("[BOOT] device_id=%s room=%s\n", DEVICE_ID, ROOM);
  Serial.printf("[BOOT] MQTT %s:%u, R0=%.2f kOhm, local fallback alarms enabled\n",
                MQTT_HOST, MQTT_PORT, mq135R0);
}

void loop() {
  const uint32_t now = millis();
  esp_task_wdt_reset();

  pollSerialCommands();
  serviceWifi(now);
  serviceMqtt(now);
  if (WiFi.status() == WL_CONNECTED) {
    const bool linkUp = mqtt.loop();
    if (mqttWasConnected && (!linkUp || !mqtt.connected())) {
      mqttWasConnected = false;
      Serial.printf("[MQTT] Disconnected; error=%u\n",
                    static_cast<unsigned>(mqtt.lastError()));
    }
  }

  if (now - lastSampleAt >= SAMPLE_INTERVAL_MS) {
    lastSampleAt = now;
    takeAndPublishMeasurement();
  }
  flushCache(now);
  if (cacheCount == 0 && LittleFS.exists(CACHE_FILE)) clearCacheIfEmpty();
  serviceBuzzPattern(now);
  serviceLeds(now);
  serviceRgbStatus(now);

  esp_task_wdt_reset();
  delay(2);
}
