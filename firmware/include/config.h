#pragma once

#include <Arduino.h>

// ---------------------------------------------------------------------------
// Board and wiring
// 实际样机使用 ESP32-S3-DevKitC-1。接线表见 firmware/README.md 与 docs/。
// 其余开发板请同步修改引脚、模拟输入衰减和 PlatformIO 板型。
// ---------------------------------------------------------------------------
// 来自当前实机源码 w3_mqtt：DHT22 接 GPIO5（GPIO4 实测异常），
// 板载 WS2812 RGB 在 GPIO48（DevKitC-1 v1.0 为 GPIO38，需按板子修改）。
constexpr uint8_t DHT_PIN = 5;
constexpr uint8_t DHT_TYPE = DHT22;
constexpr uint8_t MQ135_PIN = 1;
constexpr uint8_t MQ136_PIN = 2;
constexpr uint8_t MQ137_PIN = 6;
constexpr uint8_t MQ2_PIN = 7;
constexpr uint8_t GAS_SAMPLE_COUNT = 20;
constexpr uint8_t GAS_SAMPLE_GAP_MS = 4;
constexpr uint16_t ADC_SAT_HIGH = 4090;
constexpr uint16_t ADC_SAT_LOW = 3;
constexpr uint8_t RGB_LED_PIN = 48;
constexpr uint8_t RGB_LED_BRIGHTNESS = 40;
constexpr bool RGB_STATUS_ENABLED = true;
constexpr uint32_t RGB_REFRESH_MS = 100;
// 外接红/绿 LED 和蜂鸣器不是当前实机源码确认的硬件。
// 如实际已经焊接，请按引脚表改为 true 并核对电平。
constexpr uint8_t BUZZER_PIN = 21;
constexpr uint8_t LED_GREEN_PIN = 47;
constexpr uint8_t LED_RED_PIN = 14;
constexpr bool BUZZER_ACTIVE_HIGH = true;
constexpr bool LED_ACTIVE_HIGH = true;
constexpr bool BUZZER_ENABLED = false;
constexpr bool EXTERNAL_LEDS_ENABLED = false;

// ---------------------------------------------------------------------------
// Network and MQTT
// 真实凭据放在本地 firmware/include/secrets.h（已加入 .gitignore），
// 该文件缺失时才使用这里的占位值。secrets.example.h 是模板。
// ---------------------------------------------------------------------------
#if __has_include("secrets.h")
#include "secrets.h"
#else
constexpr char WIFI_SSID[] = "YOUR_WIFI_SSID";
constexpr char WIFI_PASSWORD[] = "YOUR_WIFI_PASSWORD";
constexpr char MQTT_HOST[] = "YOUR_MQTT_HOST";
constexpr uint16_t MQTT_PORT = 1883;
constexpr char MQTT_USERNAME[] = "";
constexpr char MQTT_PASSWORD[] = "";
#endif
constexpr char DEVICE_ID[] = "esp32-a1";
constexpr char ROOM[] = "dorm-314";
// 当前实机和课程旧版协议使用 dorm/{room}/env；改成 false 则发布到
// home/{room}/{device}/data。后端同时兼容两种主题。
constexpr bool USE_LEGACY_TOPIC = true;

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
constexpr uint32_t MQTT_CLIENT_TIMEOUT_MS = 3000;
constexpr uint32_t WARMUP_MS = 20UL * 60UL * 1000UL;
constexpr uint32_t NTP_VALID_AFTER = 1600000000UL;

// 600 records * 384 bytes = 230400 bytes. The record size leaves room for a
// larger JSON payload while keeping a fixed-size ring file on LittleFS.
constexpr uint16_t CACHE_SLOT_COUNT = 600;
constexpr uint16_t CACHE_RECORD_BYTES = 384;

// ---------------------------------------------------------------------------
// MQ gas electrical constants, calibration and normalization reference.
// w3_mqtt/11.1: R0 values are 12-15 night outdoor clean-air medians at
// 8.5 C / 66.7 %RH. They are defaults only; NVS values take precedence.
// ---------------------------------------------------------------------------
constexpr float MQ135_VC = 5.0f;
constexpr float MQ135_RL_KOHM = 10.0f;
constexpr float MQ135_DIVIDER = 2.0f;
constexpr float MQ135_DEFAULT_R0_KOHM = 126.1f;
constexpr float MQ136_DEFAULT_R0_KOHM = 230.4f;
constexpr float MQ137_DEFAULT_R0_KOHM = 48.7f;
constexpr float MQ2_DEFAULT_R0_KOHM = 836.5f;
constexpr float AQ_TREF = 8.5f;
constexpr float AQ_RHREF = 66.7f;
constexpr bool NORMALIZATION_ENABLED_DEFAULT = true;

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
