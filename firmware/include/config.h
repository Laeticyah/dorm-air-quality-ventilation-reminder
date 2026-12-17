#pragma once

#include <Arduino.h>

// ---------------------------------------------------------------------------
// Board and wiring
// 实际样机使用 ESP32-S3-DevKitC-1。接线表见 firmware/README.md 与 docs/。
// 其余开发板请同步修改引脚、模拟输入衰减和 PlatformIO 板型。
// ---------------------------------------------------------------------------
constexpr uint8_t DHT_PIN = 4;
constexpr uint8_t DHT_TYPE = DHT22;
constexpr uint8_t MQ135_PIN = 1;
constexpr uint8_t BUZZER_PIN = 21;
constexpr uint8_t LED_GREEN_PIN = 47;
constexpr uint8_t LED_RED_PIN = 14;
constexpr bool BUZZER_ACTIVE_HIGH = true;
constexpr bool LED_ACTIVE_HIGH = true;

// ---------------------------------------------------------------------------
// Network and MQTT
// 请填写真实值后再烧录；不要把包含真实口令的版本提交到 Git。
// ---------------------------------------------------------------------------
constexpr char WIFI_SSID[] = "YOUR_WIFI_SSID";
constexpr char WIFI_PASSWORD[] = "YOUR_WIFI_PASSWORD";
constexpr char MQTT_HOST[] = "YOUR_MQTT_HOST";
constexpr uint16_t MQTT_PORT = 1883;
constexpr char MQTT_USERNAME[] = "";
constexpr char MQTT_PASSWORD[] = "";
constexpr char DEVICE_ID[] = "esp32s3-a1";
constexpr char ROOM[] = "dorm-302";

// ---------------------------------------------------------------------------
// Timing and buffering
// ---------------------------------------------------------------------------
constexpr uint32_t SAMPLE_INTERVAL_MS = 5000;
constexpr uint32_t WIFI_RETRY_MIN_MS = 1000;
constexpr uint32_t WIFI_RETRY_MAX_MS = 30000;
constexpr uint32_t MQTT_RETRY_MIN_MS = 1000;
constexpr uint32_t MQTT_RETRY_MAX_MS = 30000;
constexpr uint32_t CACHE_FLUSH_INTERVAL_MS = 1000;
constexpr uint8_t CACHE_FLUSH_PER_CYCLE = 4;
constexpr uint32_t WATCHDOG_TIMEOUT_MS = 30000;

// 600 records * 384 bytes = 230400 bytes. The record size leaves room for a
// larger JSON payload while keeping a fixed-size ring file on LittleFS.
constexpr uint16_t CACHE_SLOT_COUNT = 600;
constexpr uint16_t CACHE_RECORD_BYTES = 384;

// ---------------------------------------------------------------------------
// MQ-135 electrical constants and local fallback alarm thresholds
// 同后端默认阈值：L1/L2/L3 = 关注/警告/严重。NAN 表示该侧不启用。
// ---------------------------------------------------------------------------
constexpr float MQ135_VC = 5.0f;
constexpr float MQ135_RL_KOHM = 10.0f;
constexpr float MQ135_DIVIDER = 2.0f;
constexpr float MQ135_DEFAULT_R0_KOHM = 22.0f;

constexpr float NO_LIMIT = -9999.0f;
constexpr float TEMP_NOTICE_LO = 20.0f;
constexpr float TEMP_NOTICE_HI = 26.0f;
constexpr float TEMP_WARN_LO = 16.0f;
constexpr float TEMP_WARN_HI = 30.0f;
constexpr float TEMP_ALERT_LO = 8.0f;
constexpr float TEMP_ALERT_HI = 36.0f;
constexpr float HUMI_NOTICE_LO = 40.0f;
constexpr float HUMI_NOTICE_HI = 60.0f;
constexpr float HUMI_WARN_LO = 30.0f;
constexpr float HUMI_WARN_HI = 75.0f;
constexpr float HUMI_ALERT_LO = NO_LIMIT;
constexpr float HUMI_ALERT_HI = NO_LIMIT;
constexpr float AQ_NOTICE_LO = NO_LIMIT;
constexpr float AQ_NOTICE_HI = 1.0f;
constexpr float AQ_WARN_LO = NO_LIMIT;
constexpr float AQ_WARN_HI = 1.5f;
constexpr float AQ_ALERT_LO = NO_LIMIT;
constexpr float AQ_ALERT_HI = 2.5f;
constexpr float LOCAL_ALARM_HYSTERESIS = 0.05f;
constexpr uint8_t LOCAL_ALARM_CONSECUTIVE = 3;
constexpr uint32_t LOCAL_ALARM_REMINDER_MS = 5UL * 60UL * 1000UL;
