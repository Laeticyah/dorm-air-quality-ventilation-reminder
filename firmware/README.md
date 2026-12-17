# ESP32-S3 固件

对应 ESP32-S3-DevKitC-1、DHT22、MQ-135、MQTT 和本地声光报警。固件使用 `256dpi/arduino-mqtt` 以支持 QoS 1 发布和 LWT。

## 功能

- 每 5 秒采集温度和湿度；
- MQ-135 采样 20 次求平均，计算 Rs 和相对 `aq_index = R0 / Rs`；
- MQTT 数据发布 QoS 1；
- 上线状态和 LWT 使用 retained 消息；
- WiFi/MQTT 断线采用 1→2→4→8→16→30 秒退避；
- 600 条、固定记录的 LittleFS 离线缓存；断网时继续采样，恢复后以 `CACHED` 标记补传；
- 设备端 L1/L2/L3 本地提醒、5% 回差、5 分钟重复提醒；
- DHT22/MQ-135 连续 2 次失败进入 `SENSOR_ERR`；
- 30 秒任务看门狗；
- 串口诊断和 MQ-135 基线校准。

## GPIO 约定

| 功能 | 引脚 | 说明 |
|---|---|---|
| DHT22 DATA | GPIO4 | 建议 4.7 kΩ 上拉到 3.3 V |
| MQ-135 AO | GPIO1 | ADC1；AO 经 10 kΩ/10 kΩ 分压 |
| 蜂鸣器 | GPIO21 | 高电平有效；用模块或三极管驱动 |
| 绿色 LED | GPIO47 | 高电平点亮，串 220 Ω |
| 红色 LED | GPIO14 | 高电平点亮，串 220 Ω |

更完整的 BOM、接线和安全提醒见 [../docs/06-硬件BOM与接线.md](../docs/06-硬件BOM与接线.md)。

## 配置

编辑 `include/config.h`：

- `WIFI_SSID`、`WIFI_PASSWORD`；
- `MQTT_HOST`、`MQTT_PORT`、`MQTT_USERNAME`、`MQTT_PASSWORD`；
- `DEVICE_ID`、`ROOM`；
- 引脚、阈值、采样/重连参数和缓存参数。

`config.h` 中的真实凭据不得提交到 Git。当前固件没有启用 TLS；接入公网 Broker 前应增加 TLS 或使用受控内网。

## 编译与烧录

```powershell
cd firmware
pio run -e esp32s3
pio run -e esp32s3 -t upload
pio device monitor
```

依赖：`adafruit/DHT sensor library`、`256dpi/MQTT`、`bblanchon/ArduinoJson`。

如果 Windows 项目路径含中文，链接器可能无法生成 `.map` 文件。本项目将构建目录设为 `${LOCALAPPDATA}/pio_build/dorm_air_quality`；Linux/macOS 可删除 `platformio.ini` 中的这一行，或设置对应的 `LOCALAPPDATA` 环境变量。

## MQTT 主题

- 数据：`home/{room}/{device}/data`
- 状态：`home/{room}/{device}/status`

启动后先连接 WiFi，再连接 MQTT，并发布 retained `online`。异常断开时 Broker 发布 LWT `offline`。

报文示例：

```json
{
  "device_id": "esp32s3-a1",
  "room": "dorm-302",
  "ts": 1797486000,
  "temp": 23.4,
  "humi": 55.2,
  "aq_raw": 1840,
  "aq_index": 1.32,
  "rs_kohm": 22.5,
  "co2_ppm": null,
  "co2_valid": false,
  "sensor_status": "OK",
  "rssi": -58,
  "flag": "OK"
}
```

`co2_ppm` 和 `co2_valid` 是预留字段，当前不能测 CO₂。MQ-135 指数只用于相对趋势。

## 本地报警

本地阈值与后端默认值一致：

| 指标 | L1 | L2 | L3 |
|---|---|---|---|
| 温度 | >26 / <20 ℃ | >30 / <16 ℃ | >36 / <8 ℃ |
| 湿度 | >60 / <40 %RH | >75 / <30 %RH | 无 |
| 空气指数 | >1.0 | >1.5 | >2.5 |

- 连续 3 个采样点进入同一等级才触发；
- 5% 回差；
- L1：绿灯常亮；
- L2：红灯闪烁，短鸣 3 声；
- L3：红灯常亮，长鸣 10 秒；
- 同一等级每 5 分钟重复提醒；
- 传感器故障时红灯快闪，环境蜂鸣停止。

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

- Python 测试检查固件关键结构，真正编译需运行 `pio run -e esp32s3`；
- 本轮已验证编译成功，但没有在实物上烧录或运行；
- 真实 CO₂、多气体扩展、TLS、`cmd` 下发和 72 小时长跑需后续完成；
- 传感器校准和接线请按硬件文档执行，避免 5 V 直接进入 GPIO。
