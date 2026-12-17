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
// Four gas channels (w3_mqtt/11.1 wiring, calibration and normalization)
// ---------------------------------------------------------------------------
struct GasCh {
  const char *key;
  const char *name;
  const char *r0Key;
  uint8_t pin;
  float r0;
  float kT;
  float kRH;
  float rs;
  float aq;
  float aqn;
  int raw;
  bool fault;
  const char *why;
};

GasCh gasChannels[] = {
    {"mq135", "MQ-135", "r0_mq135", MQ135_PIN, MQ135_DEFAULT_R0_KOHM,
     0.0488f, -0.00140f, 0, 0, 0, 0, false, ""},
    {"mq136", "MQ-136", "r0_mq136", MQ136_PIN, MQ136_DEFAULT_R0_KOHM,
     0.0405f, -0.00080f, 0, 0, 0, 0, false, ""},
    {"mq137", "MQ-137", "r0_mq137", MQ137_PIN, MQ137_DEFAULT_R0_KOHM,
     0.0086f, -0.01090f, 0, 0, 0, 0, false, ""},
    {"mq2", "MQ-2", "r0_mq2", MQ2_PIN, MQ2_DEFAULT_R0_KOHM,
     0.0412f, 0.00270f, 0, 0, 0, 0, false, ""},
};
constexpr size_t GAS_N = sizeof(gasChannels) / sizeof(gasChannels[0]);
constexpr float GAS_DEFAULT_R0[] = {
    MQ135_DEFAULT_R0_KOHM, MQ136_DEFAULT_R0_KOHM,
    MQ137_DEFAULT_R0_KOHM, MQ2_DEFAULT_R0_KOHM};
bool normalizationEnabled = NORMALIZATION_ENABLED_DEFAULT;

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
uint32_t mqttReconnectCount = 0;
uint32_t mqttDownAt = 0;
bool mqttEverConnected = false;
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
void readGas(GasCh &channel) {
  long sum = 0;
  int minimum = 4095;
  int maximum = 0;
  for (uint8_t index = 0; index < GAS_SAMPLE_COUNT; index++) {
    const int reading = analogRead(channel.pin);
    minimum = min(minimum, reading);
    maximum = max(maximum, reading);
    sum += reading;
    delay(GAS_SAMPLE_GAP_MS);
  }
  const float averageRaw = sum / static_cast<float>(GAS_SAMPLE_COUNT);
  channel.raw = static_cast<int>(averageRaw);
  const float pinVoltage = averageRaw * 3.3f / 4095.0f;
  float sensorVoltage = pinVoltage * MQ135_DIVIDER;
  if (sensorVoltage < 0.02f) sensorVoltage = 0.02f;
  const float rs = (MQ135_VC - sensorVoltage) / sensorVoltage * MQ135_RL_KOHM;

  channel.fault = false;
  channel.why = "";
  if (minimum >= ADC_SAT_HIGH) {
    channel.fault = true;
    channel.why = "adc_saturated";
  } else if (maximum <= ADC_SAT_LOW) {
    channel.fault = true;
    channel.why = "adc_zero";
  } else if (sensorVoltage >= MQ135_VC) {
    channel.fault = true;
    channel.why = "voltage_overflow";
  }

  if (channel.fault) {
    channel.rs = 0.0f;
    channel.aq = -1.0f;
    channel.aqn = -1.0f;
    return;
  }
  channel.rs = rs;
  channel.aq = channel.r0 > 1.0f ? channel.r0 / rs : -1.0f;
  channel.aqn = channel.aq;
}

void computeNormalization(float temperature, float humidity, bool dhtValid) {
  for (size_t i = 0; i < GAS_N; i++) {
    GasCh &channel = gasChannels[i];
    if (!dhtValid || channel.fault || channel.r0 <= 1.0f ||
        channel.rs <= 0.1f) {
      channel.aqn = -1.0f;
      continue;
    }
    float correction = 1.0f;
    if (normalizationEnabled) {
      correction = expf(channel.kT * (temperature - AQ_TREF) +
                        channel.kRH * (humidity - AQ_RHREF));
    }
    channel.aqn = channel.aq * correction;
  }
}

Measurement readMeasurement() {
  Measurement result;
  const float temperature = dht.readTemperature();
  const float humidity = dht.readHumidity();
  result.dhtValid = !isnan(temperature) && !isnan(humidity) &&
                    !(temperature == 0.0f && humidity == 0.0f) &&
                    temperature >= -40.0f && temperature <= 80.0f &&
                    humidity >= 0.0f && humidity <= 100.0f;
  if (result.dhtValid) {
    result.temperature = temperature;
    result.humidity = humidity;
    dhtFailureCount = 0;
  } else if (dhtFailureCount < 2) {
    dhtFailureCount++;
  }

  bool anyGasFault = false;
  for (size_t i = 0; i < GAS_N; i++) {
    readGas(gasChannels[i]);
    if (gasChannels[i].fault) anyGasFault = true;
  }
  if (anyGasFault) {
    if (mqFailureCount < 2) mqFailureCount++;
  } else {
    mqFailureCount = 0;
  }
  computeNormalization(temperature, humidity, result.dhtValid);

  result.mqValid = !gasChannels[0].fault && gasChannels[0].rs > 0.0f;
  result.aqRaw = result.mqValid ? gasChannels[0].raw : 0;
  result.rsKohm = result.mqValid ? gasChannels[0].rs : NAN;
  result.aqIndex = result.mqValid ? gasChannels[0].aqn : NAN;
  sensorFault = dhtFailureCount >= 2 || mqFailureCount >= 2;
  return result;
}

String buildReadingPayload(const Measurement &measurement) {
  JsonDocument doc;
  const time_t now = time(nullptr);
  const bool timeValid = now > static_cast<time_t>(NTP_VALID_AFTER);
  if (USE_LEGACY_TOPIC) {
    // w3_mqtt/11.1 legacy field names, plus backend-only status fields.
    // Raw aq and normalized aqn are both sent so the server can switch
    // without losing the original device values.
    if (timeValid) doc["ts"] = static_cast<uint32_t>(now);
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
    doc["rs"] = gasChannels[0].fault ? 0.0f : gasChannels[0].rs;
    doc["aq"] = gasChannels[0].aq;
    doc["aqn"] = gasChannels[0].aqn;
    if (gasChannels[0].fault) doc["aq_raw"] = nullptr;
    else doc["aq_raw"] = gasChannels[0].raw;
    doc["mq136_rs"] = gasChannels[1].fault ? 0.0f : gasChannels[1].rs;
    doc["mq136_aq"] = gasChannels[1].aq;
    doc["mq136_aqn"] = gasChannels[1].aqn;
    doc["mq137_rs"] = gasChannels[2].fault ? 0.0f : gasChannels[2].rs;
    doc["mq137_aq"] = gasChannels[2].aq;
    doc["mq137_aqn"] = gasChannels[2].aqn;
    doc["mq2_rs"] = gasChannels[3].fault ? 0.0f : gasChannels[3].rs;
    doc["mq2_aq"] = gasChannels[3].aq;
    doc["mq2_aqn"] = gasChannels[3].aqn;
    doc["reconn"] = mqttReconnectCount;
    doc["sensor_status"] = sensorFault ? "SENSOR_ERR" : "OK";
    doc["rssi"] = WiFi.RSSI();
    doc["flag"] = sensorFault ? "SENSOR_ERR" : "OK";
    String payload;
    serializeJson(doc, payload);
    return payload;
  }
  doc["device_id"] = DEVICE_ID;
  doc["room"] = ROOM;
  if (timeValid) doc["ts"] = static_cast<uint32_t>(now);
  else doc["ts"] = nullptr;
  if (measurement.dhtValid) {
    doc["temp"] = measurement.temperature;
    doc["humi"] = measurement.humidity;
  } else {
    doc["temp"] = nullptr;
    doc["humi"] = nullptr;
  }
  if (gasChannels[0].fault) doc["aq_raw"] = nullptr;
  else doc["aq_raw"] = gasChannels[0].raw;
  doc["aq_index"] = gasChannels[0].aq;
  doc["aqn"] = gasChannels[0].aqn;
  doc["rs_kohm"] = gasChannels[0].fault ? 0.0f : gasChannels[0].rs;
  doc["mq136_rs"] = gasChannels[1].fault ? 0.0f : gasChannels[1].rs;
  doc["mq136_aq"] = gasChannels[1].aq;
  doc["mq136_aqn"] = gasChannels[1].aqn;
  doc["mq137_rs"] = gasChannels[2].fault ? 0.0f : gasChannels[2].rs;
  doc["mq137_aq"] = gasChannels[2].aq;
  doc["mq137_aqn"] = gasChannels[2].aqn;
  doc["mq2_rs"] = gasChannels[3].fault ? 0.0f : gasChannels[3].rs;
  doc["mq2_aq"] = gasChannels[3].aq;
  doc["mq2_aqn"] = gasChannels[3].aqn;
  doc["co2_ppm"] = nullptr;
  doc["co2_valid"] = false;
  doc["reconn"] = mqttReconnectCount;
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
    if (measurement.mqValid && measurement.aqIndex >= 0.0f) {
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
      if (mqttDownAt == 0) mqttDownAt = now;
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
    if (mqttEverConnected) {
      mqttReconnectCount++;
      Serial.printf("[NET] MQTT reconnected (count=%lu)\n",
                    static_cast<unsigned long>(mqttReconnectCount));
    } else {
      mqttEverConnected = true;
    }
    if (mqttDownAt != 0) {
      Serial.printf("[NET] Link restored after %lu s\n",
                    static_cast<unsigned long>((now - mqttDownAt) / 1000UL));
      mqttDownAt = 0;
    }
    mqttWasConnected = true;
    mqttRetryDelay = MQTT_RETRY_MIN_MS;
    Serial.println("[MQTT] Connected");
    const bool statusPublished = mqtt.publish(statusTopic.c_str(), "online", true, 1);
    if (statusPublished) lastTxSuccessAt = now;
    Serial.printf("[MQTT] status_publish=%s\n", statusPublished ? "OK" : "FAILED");
    lastCacheFlushAt = now - CACHE_FLUSH_INTERVAL_MS;
  } else {
    mqttWasConnected = false;
    if (mqttDownAt == 0) mqttDownAt = now;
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
void printDeviceStatus() {
  Serial.printf(
      "[STATUS] wifi=%d mqtt=%d cache=%u local_level=%u fault=%d "
      "reconn=%lu norm=%s\n",
      WiFi.status() == WL_CONNECTED ? 1 : 0, mqtt.connected() ? 1 : 0,
      cacheCount, indicatedAlarmLevel, sensorFault ? 1 : 0,
      static_cast<unsigned long>(mqttReconnectCount),
      normalizationEnabled ? "on" : "off");
  for (size_t i = 0; i < GAS_N; i++) {
    const GasCh &gas = gasChannels[i];
    Serial.printf(
        "[GAS] %-6s pin=%u R0=%.1f Rs=%.1f aq=%.2f aqn=%.2f fault=%d %s\n",
        gas.key, gas.pin, gas.r0, gas.rs, gas.aq, gas.aqn, gas.fault ? 1 : 0,
        gas.fault ? gas.why : "");
  }
}

void loadCalibration() {
  if (!preferences.begin("gas", false)) {
    Serial.println("[NVS] failed to open gas calibration namespace");
    return;
  }
  for (size_t i = 0; i < GAS_N; i++) {
    const float stored = preferences.getFloat(gasChannels[i].r0Key, 0.0f);
    if (stored > 1.0f) gasChannels[i].r0 = stored;
  }
  Preferences legacy;
  if (legacy.begin("dorm-air", true)) {
    const float oldR0 = legacy.getFloat("mq135_r0", 0.0f);
    legacy.end();
    if (oldR0 > 1.0f && preferences.getFloat("r0_mq135", 0.0f) <= 1.0f) {
      gasChannels[0].r0 = oldR0;
      preferences.putFloat("r0_mq135", oldR0);
      Serial.println("[NVS] migrated legacy mq135_r0 to gas/r0_mq135");
    }
  }
  Serial.println("[NVS] gas calibration loaded:");
  for (size_t i = 0; i < GAS_N; i++) {
    Serial.printf("[NVS] %-6s pin=%u R0=%.1f kOhm\n", gasChannels[i].key,
                  gasChannels[i].pin, gasChannels[i].r0);
  }
}

void clearCalibration() {
  Serial.println("[NVS] clearing four gas R0 values");
  for (size_t i = 0; i < GAS_N; i++) {
    preferences.remove(gasChannels[i].r0Key);
    gasChannels[i].r0 = GAS_DEFAULT_R0[i];
  }
  Preferences legacy;
  if (legacy.begin("dorm-air", false)) {
    legacy.remove("mq135_r0");
    legacy.end();
  }
  Serial.println("[NVS] defaults restored; gas local alarm will use new baseline");
}

void calibrateAll() {
  Serial.println();
  Serial.println("[CAL] calibrate all four gas sensors (clean air)");
  Serial.println("[CAL] keep the sensor powered >=2h; do not spray anything");
  float accumulators[GAS_N] = {};
  int rounds = 0;
  for (uint8_t round = 0; round < 30; round++) {
    for (size_t i = 0; i < GAS_N; i++) {
      long sampleSum = 0;
      for (uint8_t sample = 0; sample < 8; sample++) {
        sampleSum += analogRead(gasChannels[i].pin);
        delay(2);
      }
      float sensorVoltage =
          (sampleSum / 8.0f) * 3.3f / 4095.0f * MQ135_DIVIDER;
      if (sensorVoltage < 0.02f) sensorVoltage = 0.02f;
      accumulators[i] +=
          (MQ135_VC - sensorVoltage) / sensorVoltage * MQ135_RL_KOHM;
    }
    rounds++;
    if (mqtt.connected()) mqtt.loop();
    esp_task_wdt_reset();
    if (round % 10 == 9) Serial.printf("[CAL] progress %d/30\n", round + 1);
    delay(1000);
  }
  for (size_t i = 0; i < GAS_N; i++) {
    const float r0 = accumulators[i] / rounds;
    gasChannels[i].r0 = r0;
    preferences.putFloat(gasChannels[i].r0Key, r0);
    Serial.printf("[CAL] %-6s Rs=%.2f kOhm -> R0 saved\n", gasChannels[i].key,
                  r0);
  }
  Serial.println("[CAL] done; clean-air aqn should approach 1.00");
  Serial.println();
}

void forceMqttReconnectNow() {
  if (mqtt.connected()) mqtt.disconnect();
  wifiClient.stop();
  mqttWasConnected = false;
  mqttRetryDelay = MQTT_RETRY_MIN_MS;
  lastMqttAttempt = 0;
  if (mqttDownAt == 0) mqttDownAt = millis();
  Serial.println("[NET] manual reconnect requested");
}

void processSerialCommand(String command) {
  command.trim();
  command.toLowerCase();
  if (command == "calibrate" || command == "c") {
    calibrateAll();
    return;
  }
  if (command == "status" || command == "i") {
    printDeviceStatus();
    return;
  }
  if (command == "clear" || command == "x") {
    clearCalibration();
    return;
  }
  if (command == "reconnect" || command == "r") {
    forceMqttReconnectNow();
    return;
  }
  if (command == "norm" || command == "o") {
    normalizationEnabled = !normalizationEnabled;
    Serial.printf("[NORM] temperature/humidity normalization %s\n",
                  normalizationEnabled ? "on" : "off");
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
  for (size_t i = 0; i < GAS_N; i++) {
    analogSetPinAttenuation(gasChannels[i].pin, ADC_11db);
  }
  dht.begin();

  if (!LittleFS.begin(true)) {
    Serial.println("[FS] LittleFS mount failed; offline cache disabled");
  }
  initCache();

  loadCalibration();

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
  WiFi.setAutoReconnect(true);
  WiFi.begin(WIFI_SSID, WIFI_PASSWORD);
  lastWifiAttempt = millis();
  configTime(8 * 3600, 0, "pool.ntp.org", "ntp.aliyun.com");
  timeConfigured = true;

  mqtt.begin(MQTT_HOST, MQTT_PORT, wifiClient);
  mqtt.setOptions(30, true, MQTT_CLIENT_TIMEOUT_MS);
  lastSampleAt = millis();
  lastCacheFlushAt = millis();

  Serial.printf("[BOOT] device_id=%s room=%s\n", DEVICE_ID, ROOM);
  Serial.printf(
      "[BOOT] MQTT %s:%u, %u gas channels, normalization=%s, local alarms enabled\n",
      MQTT_HOST, MQTT_PORT, static_cast<unsigned>(GAS_N),
      normalizationEnabled ? "on" : "off");
  Serial.println("Serial: c/calibrate=calibrate all, i/status=show, "
                 "x/clear=reset R0, r/reconnect, o/norm=toggle normalization");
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
      if (mqttDownAt == 0) mqttDownAt = now;
      mqttRetryDelay = MQTT_RETRY_MIN_MS;
      Serial.printf("[MQTT] Disconnected; error=%u\n",
                    static_cast<unsigned>(mqtt.lastError()));
    }
  }

  static uint32_t lastWarmupLogAt = 0;
  if (millis() < WARMUP_MS && millis() - lastWarmupLogAt >= 60000UL) {
    lastWarmupLogAt = millis();
    Serial.printf(
        "[WARMUP] powered %lu s; MQ 4-channel heaters are still warming up\n",
        static_cast<unsigned long>(millis() / 1000UL));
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
