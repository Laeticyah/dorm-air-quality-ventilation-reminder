# ESP32-S3 固件

对应 ESP32-S3-DevKitC-1、DHT22、四路 MQ（MQ-135/MQ-136/MQ-137/MQ-2）、MQTT 和板载 RGB 状态灯。固件来自实机 `11.1.ino`，并保留本仓库的 QoS 1、600 条离线缓存、板载报警、看门狗和串口诊断。

> 当前线上设备仍运行原 11.1 固件。本仓库合并版已经编译但尚未烧录；烧录前请核对实机接线、校准值，并确认不会丢弃现有多气体采集能力。原 11.1 没有离线缓存和本地阈值报警，本合并版增加了这两项。

## 功能

- 每 5 秒采集 DHT22 温度和湿度；
- 四路 MQ 每路采样 20 次求平均，计算 Rs、原始 `aq = R0 / Rs` 和温湿度归一化 `aqn`；
- 默认 R0：MQ-135 126.1、MQ-136 230.4、MQ-137 48.7、MQ-2 836.5 kΩ；可在 NVS 中逐路覆盖；
- 归一化参考点 8.5℃ / 66.7%RH，使用 11.1 的四组 kT/kRH 系数；串口 `o` 可临时关闭归一化；
- 每路 R0 保存在 Preferences 的 `gas` 命名空间（`r0_mq135` 等），可从旧的 `dorm-air/mq135_r0` 迁移；
- MQTT 数据发布 QoS 1，上线状态和 LWT 使用 retained 消息；
- WiFi/MQTT 断线退避重连；记录重连次数并在旧版报文 `reconn` 中上报；QoS 1 的 PUBACK 超时会由 MQTT 库关闭连接并触发重连；
- 600 条、固定记录的 LittleFS 离线缓存；断网时继续采样，恢复后以 `CACHED` 标记补传；
- 设备端 L1/L2/L3 本地状态机，使用归一化 MQ-135 指数，5% 回差、5 分钟重复提醒；
- DHT22 或任一气体通道连续 2 次读取失败进入 `SENSOR_ERR`，当前故障通道的 `rs=0`、指数为 -1；
- 30 分钟预热日志、30 秒任务看门狗；
- 串口标定、状态、清除 R0、重连和归一化开关。

## GPIO 约定

| 功能 | 引脚 | 说明 |
|---|---|---|
| DHT22 DATA | GPIO5 | 实机源码确认；GPIO4 实测异常；建议 4.7 kΩ 上拉到 3.3 V |
| MQ-135 AO | GPIO1 | ADC1；AO 经 10 kΩ/10 kΩ 分压 |
| MQ-136 AO | GPIO2 | ADC1；同上 |
| MQ-137 AO | GPIO6 | ADC1；同上 |
| MQ-2 AO | GPIO7 | ADC1；同上 |
| 板载 WS2812 RGB | GPIO48 | DevKitC-1 v1.1；v1.0 为 GPIO38，需按板子修改 |
| 外接蜂鸣器（可选） | GPIO21 | 默认关闭，仅在实际接线并确认电平后启用 |
| 外接绿色 LED（可选） | GPIO47 | 默认关闭，串 220 Ω |
| 外接红色 LED（可选） | GPIO14 | 默认关闭，串 220 Ω |

四路 MQ 加热器由独立 5 V 供电，电源负极必须与 ESP32 GND 共地；不要把外部 5 V 直接接到 ESP32 的 5V 引脚。更完整的 BOM、接线和安全提醒见 [../docs/06-硬件BOM与接线.md](../docs/06-硬件BOM与接线.md)。

## 配置

### 本地凭据

复制模板并填写真实值：

```powershell
Copy-Item include\secrets.example.h include\secrets.h
```

`secrets.h` 已加入 `.gitignore`，包含 WiFi/MQTT 主机地址和口令，不得提交到 Git。`config.h` 通过 `__has_include("secrets.h")` 自动引入；没有该文件时使用 `YOUR_*` 占位值，可用于 CI 编译。

`config.h` 中已设置：

- `DHT_PIN = 5`、`MQ135_PIN = 1`、`MQ136_PIN = 2`、`MQ137_PIN = 6`、`MQ2_PIN = 7`、`RGB_LED_PIN = 48`；
- 四路默认 R0、参考温湿度 `8.5℃ / 66.7%RH` 和默认归一化开关；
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

**烧录前检查**：`secrets.h` 已填好；开发板版本对应的 RGB 引脚正确；四路气体和 5V 独立供电共地；确认已读懂当前实机 11.1 与合并版的差异。合并版新增缓存、本地报警、QoS 1 和看门狗，但没有实现原 PubSubClient 的回环探针。

## MQTT 主题

默认使用实机课程的旧版主题：

- 数据：`dorm/{room}/env`
- 状态：`dorm/{room}/status`

将 `USE_LEGACY_TOPIC` 改为 `false` 后，发送到：

- 数据：`home/{room}/{device}/data`
- 状态：`home/{room}/{device}/status`

启动后连接 WiFi 和 MQTT，发布 retained `online`；异常断开由 Broker 发布 LWT `offline`。后端同时兼容旧版 `/err` 报文；本仓库固件优先通过数据中的 `sensor_status`/`flag` 报告故障。

旧版数据报文示例（与 11.1 字段兼容）：

```json
{
  "ts": 1797486000,
  "dev": "esp32-a1",
  "room": "dorm-314",
  "t": 19.4,
  "h": 48.8,
  "rs": 72.4,
  "aq": 1.74,
  "aqn": 3.04,
  "aq_raw": 2231,
  "mq136_rs": 171.1,
  "mq136_aq": 1.35,
  "mq136_aqn": 2.12,
  "mq137_rs": 35.5,
  "mq137_aq": 1.37,
  "mq137_aqn": 1.83,
  "mq2_rs": 245.4,
  "mq2_aq": 3.41,
  "mq2_aqn": 5.09,
  "reconn": 0,
  "sensor_status": "OK",
  "rssi": -49,
  "flag": "OK"
}
```

`aq`/`mq*_aq` 是设备原始 R0/Rs；`aqn`/`mq*_aqn` 是温度湿度归一化值。后端和页面优先读取 `aqn`。二者都是相对趋势，不是 ppm 浓度或健康结论。

## 归一化

每个通道按 11.1 的拟合系数计算：

```text
corr = exp(kT * (T - 8.5) + kRH * (RH - 66.7))
aqn = (R0 / Rs) * corr
```

当温湿度缺失、通道故障、R0 未设置或 Rs 无效时，`aqn=-1`。`normEnabled=false` 时 `aqn` 等于 `aq`。默认系数为 MQ-135 (+4.88%/℃, -0.14%/%)、MQ-136 (+4.05%/℃, -0.08%/%)、MQ-137 (+0.86%/℃, -1.09%/%)、MQ-2 (+4.12%/℃, +0.27%/%)；这些系数来自两晚拟合，仍需受控实验复核。

## 本地报警

本地阈值与后端默认值一致，使用 MQ-135 的归一化指数 `aqn`：

| 指标 | L1 | L2 | L3 |
|---|---|---|---|
| 温度 | >26 / <20 ℃ | >30 / <16 ℃ | >36 / <8 ℃ |
| 湿度 | >60 / <40 %RH | >75 / <30 %RH | 无 |
| 归一化空气指数 | >1.0 | >1.5 | >2.5 |

板载 RGB 状态：

- 正常：绿色约 1 秒一闪；
- WiFi 未连接：蓝色慢闪；MQTT 未连接：黄色慢闪；发送超时：红色快闪；
- L1：黄色慢闪；L2：红色慢闪；L3：红色快闪；
- 传感器故障：琥珀色闪烁，优先于环境等级提示。

同一等级保持时每 5 分钟重新提醒。外接蜂鸣器和红/绿 LED 默认关闭；如实际接线并启用，需自行验证电平和驱动。

## 断网缓存

缓存文件 `/air-cache.bin`：

- 600 个槽位 × 384 字节，最大 JSON 372 字节；当前四路完整报文约 334 字节，能放入一槽；
- 断网时继续采样并写入，恢复后按时间顺序 QoS 1 补传；
- 补传报文 `flag` 改为 `CACHED`；发布成功后才擦除记录；
- 若报文因异常字段超长，会打印 `[CACHE] drop oversized payload`，此时应检查配置和 JSON 长度。

## 串口命令

命令通过串口发送，按回车结束：

| 命令 | 作用 |
|---|---|
| `c` / `calibrate` | 四路各采 30 次、间隔 1 秒，求平均水平写入各自的 `r0_*`；会阻塞约 30 秒并持续喂看门狗 |
| `i` / `status` | 显示 WiFi/MQTT、缓存、重连次数、归一化开关、四路 R0/Rs/aq/aqn 和故障 |
| `x` / `clear` | 清除四路 NVS R0 并恢复代码默认值，同时清理旧的 `dorm-air/mq135_r0` |
| `r` / `reconnect` | 立即断开并重连 MQTT |
| `o` / `norm` | 打开/关闭温湿度归一化 |

`c/calibrate` 应在通风、无烟、无香水、传感器稳定预热后执行；采样期间不要喷任何东西。串口没有输入回显是正常的。

## 测试与限制

- Python 测试检查固件关键结构；真正编译需运行 `pio run -e esp32s3`；
- 本轮已验证编译成功（RAM 14.5%、Flash 32.2%），没有在实物上烧录或运行；
- 合并版尚未验证断网 10 分钟、看门狗复位、四路本地阈值和 NVS 迁移；当前线上设备仍运行 11.1；
- 归一化系数和 R0 需要受控实验与现场复校；归一化值不是 ppm；
- 真实 CO₂、TLS、`cmd` 下发和 72 小时长跑需后续完成；
- 传感器校准和接线请按硬件文档执行，避免 5 V 直接进入 GPIO。
