#include <Arduino.h>
#include <ArduinoJson.h>
#include <DHT.h>
#include <PubSubClient.h>
#include <WiFi.h>
#include <time.h>
#include <Preferences.h>
#include <LittleFS.h>

constexpr uint8_t DHT_PIN = 4;
constexpr uint8_t DHT_TYPE = DHT22;
constexpr uint8_t MQ135_PIN = 1;

const char *WIFI_SSID = "YOUR_WIFI_SSID";
const char *WIFI_PASSWORD = "YOUR_WIFI_PASSWORD";
const char *MQTT_HOST = "YOUR_MQTT_HOST";
constexpr uint16_t MQTT_PORT = 1883;
const char *DEVICE_ID = "esp32s3-a1";
const char *ROOM = "dorm-302";

DHT dht(DHT_PIN, DHT_TYPE);
WiFiClient wifiClient;
PubSubClient mqtt(wifiClient);
Preferences preferences;
unsigned long lastPublish = 0;
unsigned long lastWifiAttempt = 0;
unsigned long lastMqttAttempt = 0;
constexpr unsigned long PUBLISH_INTERVAL_MS = 5000;
constexpr unsigned long RECONNECT_INTERVAL_MS = 5000;
constexpr char CACHE_FILE[] = "/mqtt-cache.txt";
constexpr float VC = 5.0f;
constexpr float RL_KOHM = 10.0f;
constexpr float DIVIDER = 2.0f;

float mq135R0 = 22.0f;

String buildReadingPayload(bool dhtValid, bool mqValid) {
  const float temperature = dhtValid ? dht.readTemperature() : NAN;
  const float humidity = dhtValid ? dht.readHumidity() : NAN;
  float rs = NAN;
  int aqRaw = 0;
  float aqIndex = NAN;

  if (mqValid) {
    long sum = 0;
    for (int i = 0; i < 50; i++) {
      sum += analogRead(MQ135_PIN);
      delay(4);
    }
    aqRaw = (int)(sum / 50);
    const float pinVoltage = (sum / 50.0f) * 3.3f / 4095.0f;
    const float sensorVoltage = pinVoltage * DIVIDER;
    if (sensorVoltage >= 0.02f && sensorVoltage < VC) {
      rs = (VC - sensorVoltage) / sensorVoltage * RL_KOHM;
      aqIndex = rs > 0.0f ? mq135R0 / rs : NAN;
    }
  }

  JsonDocument doc;
  doc["device_id"] = DEVICE_ID;
  doc["room"] = ROOM;
  const time_t now = time(nullptr);
  if (now > 100000) doc["ts"] = (uint32_t)now;
  else doc["ts"] = nullptr;
  if (dhtValid) doc["temp"] = temperature;
  else doc["temp"] = nullptr;
  if (dhtValid) doc["humi"] = humidity;
  else doc["humi"] = nullptr;
  if (mqValid) doc["aq_raw"] = aqRaw;
  else doc["aq_raw"] = nullptr;
  if (mqValid && isfinite(aqIndex)) doc["aq_index"] = aqIndex;
  else doc["aq_index"] = nullptr;
  doc["co2_ppm"] = nullptr;
  doc["co2_valid"] = false;
  doc["sensor_status"] = dhtValid && mqValid ? "OK" : "SENSOR_ERR";
  doc["rssi"] = WiFi.RSSI();
  doc["flag"] = dhtValid && mqValid ? "OK" : "SENSOR_ERR";

  String payload;
  serializeJson(doc, payload);
  return payload;
}

void cachePayload(const String &payload) {
  File file = LittleFS.open(CACHE_FILE, FILE_APPEND);
  if (!file) return;
  file.println(payload);
  file.close();

  file = LittleFS.open(CACHE_FILE, FILE_READ);
  if (!file) return;
  const bool overflow = file.size() > 65536;
  file.close();
  if (overflow) {
    // Retain roughly the newest 120 samples (about 10 minutes at 5-second intervals).
    File source = LittleFS.open(CACHE_FILE, FILE_READ);
    String lines[120];
    int lineCount = 0;
    int writeIndex = 0;
    while (source.available()) {
      String line = source.readStringUntil('\n');
      if (line.length()) {
        lines[writeIndex % 120] = line;
        writeIndex++;
        if (lineCount < 120) lineCount++;
      }
    }
    source.close();
    LittleFS.remove(CACHE_FILE);
    File trimmed = LittleFS.open(CACHE_FILE, FILE_APPEND);
    int start = writeIndex >= 120 ? (writeIndex % 120 + 1) % 120 : 0;
    for (int i = 0; i < lineCount; i++) {
      trimmed.println(lines[(start + i) % 120]);
    }
    trimmed.close();
  }
}

void flushCache() {
  if (!mqtt.connected() || !LittleFS.exists(CACHE_FILE)) return;
  File source = LittleFS.open(CACHE_FILE, FILE_READ);
  if (!source) return;
  String payload;
  while (source.available()) {
    payload = source.readStringUntil('\n');
    if (!payload.length()) continue;
    const String topic = "home/" + String(ROOM) + "/" + String(DEVICE_ID) + "/data";
    if (!mqtt.publish(topic.c_str(), payload.c_str(), false)) {
      source.close();
      return;
    }
  }
  source.close();
  LittleFS.remove(CACHE_FILE);
}

void connectWifi() {
  if (WiFi.status() == WL_CONNECTED) return;
  WiFi.mode(WIFI_STA);
  WiFi.begin(WIFI_SSID, WIFI_PASSWORD);
}

void connectMqtt() {
  if (mqtt.connected() || WiFi.status() != WL_CONNECTED) return;
  String statusTopic = "home/" + String(ROOM) + "/" + String(DEVICE_ID) + "/status";
  String clientId = String(DEVICE_ID) + "-" + String((uint32_t)ESP.getEfuseMac(), HEX);
  if (mqtt.connect(clientId.c_str(), nullptr, nullptr, statusTopic.c_str(), 1, true, "offline")) {
    mqtt.publish(statusTopic.c_str(), "online", true);
  }
}

void publishReading() {
  const float temperature = dht.readTemperature();
  const float humidity = dht.readHumidity();
  const bool valid = !isnan(temperature) && !isnan(humidity);
  const String payload = buildReadingPayload(valid, true);
  const String topic = "home/" + String(ROOM) + "/" + String(DEVICE_ID) + "/data";
  if (!mqtt.publish(topic.c_str(), payload.c_str(), false)) {
    cachePayload(payload);
  }
}

void setup() {
  Serial.begin(115200);
  while (!Serial && millis() < 3000) delay(10);
  analogReadResolution(12);
  analogSetPinAttenuation(MQ135_PIN, ADC_11db);
  LittleFS.begin(true);
  preferences.begin("dorm-air", false);
  mq135R0 = preferences.getFloat("mq135_r0", 22.0f);
  dht.begin();
  connectWifi();
  configTime(8 * 3600, 0, "pool.ntp.org", "ntp.aliyun.com");
  mqtt.setServer(MQTT_HOST, MQTT_PORT);
}

void loop() {
  const unsigned long now = millis();
  if (WiFi.status() != WL_CONNECTED && now - lastWifiAttempt >= RECONNECT_INTERVAL_MS) {
    lastWifiAttempt = now;
    connectWifi();
  }
  if (!mqtt.connected() && now - lastMqttAttempt >= RECONNECT_INTERVAL_MS) {
    lastMqttAttempt = now;
    connectMqtt();
  }
  mqtt.loop();
  flushCache();

  if (mqtt.connected() && now - lastPublish >= PUBLISH_INTERVAL_MS) {
    lastPublish = now;
    publishReading();
  }
}
