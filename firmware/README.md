# ESP32-S3 固件

对应 ESP32-S3-DevKitC-1、DHT22、MQ-135、MQTT 和板载 RGB 状态灯。固件使用 `256dpi/arduino-mqtt` 支持 QoS 1 发布和 LWT，并保留 600 条 LittleFS 离线缓存。

> 当前正在上报的实机还包含 MQ-136、MQ-137、MQ-2、`aqn` 和 `reconn`，那版完整源码尚未归档。本仓库固件只对齐了当前已确认的基础接线、旧版主题和错误处理；在取得完整多气体源码前，不要直接烧录覆盖实机。

## 功能

- 每 5 秒采集 DHT22 温度和湿度；
- MQ-135 采样 20 次求平均，计算 Rs 和相对 `aq_index = R0 / Rs`；
- MQTT 数据发布 QoS 1；
- 上线状态和 LWT 使用 retained 消息；
- WiFi/MQTT 断线采用 1→2→4→8→16→30 秒退避；
- 600 条、固定记录的 LittleFS 离线缓存；断网时继续采样，恢复后以 `CACHED` 标记补传；
- 设备端 L1/L2/L3 本地状态机、5% 回差、5 分钟重复提醒；
- DHT22/MQ-135 连续 2 次失败进入 `SENSOR_ERR`；
- 30 秒任务看门狗；
- 串口诊断和 MQ-135 基线校准。

## GPIO 约定

| 功能 | 引脚 | 说明 |
|---|---|---|
| DHT22 DATA | GPIO5 | 实机源码确认；GPIO4 实测异常；建议 4.7 kΩ 上拉到 3.3 V |
| MQ-135 AO | GPIO1 | ADC1；AO 经 10 kΩ/10 kΩ 分压 |
| 板载 WS2812 RGB | GPIO48 | DevKitC-1 v1.1；v1.0 为 GPIO38，需按板子修改 |
| 外接蜂鸣器（可选） | GPIO21 | 默认关闭，仅在实际接线并确认电平后启用 |
| 外接绿色 LED（可选） | GPIO47 | 默认关闭，串 220 Ω |
| 外接红色 LED（可选） | GPIO14 | 默认关闭，串 220 Ω |

当前实机源码只确认 DHT22、MQ-135 和板载 RGB。外接 LED、蜂鸣器保留为可选项，默认不会驱动这些引脚。更完整的 BOM、接线和安全提醒见 [../docs/06-硬件BOM与接线.md](../docs/06-硬件BOM与接线.md)。

## 配置

### 本地凭据

复制模板并填写真实值：

```powershell
Copy-Item include\secrets.example.h include\secrets.h
```

`secrets.h` 已加入 `.gitignore`，包含 WiFi/MQTT 主机地址和口令，不得提交到 Git。`config.h` 通过 `__has_include("secrets.h")` 自动引入；没有该文件时才会使用 `YOUR_*` 占位值。

`config.h` 中已设置：

- `DHT_PIN = 5`、`MQ135_PIN = 1`、`RGB_LED_PIN = 48`；
- `DEVICE_ID = "esp32-a1"`、`ROOM = "dorm-314"`；
- `USE_LEGACY_TOPIC = true`；
- `BUZZER_ENABLED = false`、`EXTERNAL_LEDS_ENABLED = false`。

当前固件没有启用 TLS；接入公网 Broker 前应增加 TLS 或使用受控内网。

## 编译与烧录

```powershell
cd firmware
pio run -e esp32s3
pio run -e esp32s3 -t upload
pio device monitor
```

依赖：`adafruit/DHT sensor library`、`256dpi/MQTT`、`bblanchon/ArduinoJson`。

如果 Windows 项目路径含中文，链接器可能无法生成 `.map` 文件。本项目将构建目录设为 `${LOCALAPPDATA}/pio_build/dorm_air_quality`；Linux/macOS 可删除 `platformio.ini` 中的这一行，或设置对应的 `LOCALAPPDATA` 环境变量。

**烧录前检查**：`secrets.h` 存在且已填好；开发板版本对应的 RGB 引脚正确；确认不需要保留实机当前的多气体上报，或已取得并合并完整源码。

## MQTT 主题

默认使用实机课程协议的旧版主题：

- 数据：`dorm/{room}/env`
- 状态：`dorm/{room}/status`

将 `USE_LEGACY_TOPIC` 改为 `false` 后，发送到：

- 数据：`home/{room}/{device}/data`
- 状态：`home/{room}/{device}/status`

启动后先连接 WiFi，再连接 MQTT，并发布 retained `online`。异常断开时 Broker 发布 LWT `offline`。后端还订阅 `dorm/+/err`，用于处理当前实机 `w3_mqtt` 固件主动发送的传感器故障/恢复报文；本仓库固件则通过数据报文内的 `sensor_status`/`flag` 报告故障。

旧版数据报文示例：

```json
{
  "ts": 1797486000,
  "dev": "esp32-a1",
  "room": "dorm-314",
  "t": 23.4,
  "h": 55.2,
  "rs": 22.5,
  "aq": 1.32,
  "aq_raw": 1840,
  "sensor_status": "OK",
  "rssi": -58,
  "flag": "OK"
}
```

`aq_index`（旧版键为 `aq`）只用于相对趋势，不是 ppm 浓度或健康结论。当前固件不发送 MQ-136/137/MQ-2 字段。

## 本地报警

本地阈值与后端默认值一致：

| 指标 | L1 | L2 | L3 |
|---|---|---|---|
| 温度 | >26 / <20 ℃ | >30 / <16 ℃ | >36 / <8 ℃ |
| 湿度 | >60 / <40 %RH | >75 / <30 %RH | 无 |
| 空气指数 | >1.0 | >1.5 | >2.5 |

板载 RGB 状态由当前实机状态和本地告警共同决定：

- 正常：绿色约 1 秒一闪；
- WiFi 未连接：蓝色慢闪；MQTT 未连接：黄色慢闪；发送超时：红色快闪；
- L1：黄色慢闪；L2：红色慢闪；L3：红色快闪；
- 传感器故障：琥珀色闪烁，优先于环境等级提示。

同一等级保持时每 5 分钟重新提醒。外接蜂鸣器和红/绿 LED 需在 `config.h` 中启用并确认实际接线；默认关闭，因此当前默认配置不产生声音，也不驱动 GPIO21/47/14。

本地阈值是编译期配置；网页修改阈值只影响后端，当前尚未实现 MQTT `cmd` 动态下发。

## 断网缓存

缓存文件为 LittleFS 上的 `/air-cache.bin`：

- 600 个槽位 × 384 字节；
- 每条约 50 分钟数据容量（5 秒周期）；
- 断网时继续采样并写入；
- 恢复后按时间顺序补传，QoS 1；
- 补传报文 `flag` 改为 `CACHED`；
- 发布成功后才擦除记录。

## 串口命令

| 命令 | 作用 |
|---|---|
| `status` | WiFi/MQTT、缓存数量、R0、本地报警等级和故障状态 |
| `calibrate` | 用当前 MQ-135 Rs 更新洁净空气 R0 并保存到 Preferences |

`calibrate` 应在传感器预热稳定后执行。串口没有输入回显是正常的。

## 测试与限制

- Python 测试检查固件关键结构；真正编译需运行 `pio run -e esp32s3`；
- 本轮已验证编译成功（RAM 14.4%、Flash 32.0%），但没有在实物上烧录或运行；
- 当前实机正在上报的 `aqn`、MQ-136、MQ-137、MQ-2 和 `reconn` 尚未并入仓库固件；
- 真实 CO₂、TLS、`cmd` 下发和 72 小时长跑需后续完成；
- 传感器校准和接线请按硬件文档执行，避免 5 V 直接进入 GPIO。
