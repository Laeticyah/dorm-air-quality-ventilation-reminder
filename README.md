# 宿舍空气质量与通风提醒

工程学导论课程项目。当前实物通过 ESP32 同时上报 DHT22 温湿度和 MQ-135、MQ-136、MQ-137、MQ-2 四路相对指数，经 MQTT 上传后在网页中显示实时值、独立趋势、三级提醒、通风前后对比和采样完整率。仓库固件是 ESP32-S3 的单路 MQ-135 版本，已按实机源码对齐 DHT22（GPIO5）、板载 RGB（GPIO48）和旧版 `dorm/{room}` 主题，并提供离线缓存和板载 RGB 本地提醒（外接蜂鸣器为可选项）。

> MQ 系列只能提供相对趋势，不能据此得到气体 ppm、识别具体气体或判定环境安全。当前样机没有真实 CO₂ 传感器；CO₂ 字段仅为后续升级预留。

## 当前状态

- 后端：FastAPI + SQLite WAL + MQTT，支持设备、历史、阈值、三级告警、导出、清理和备份。
- 网页：原生 HTML/CSS/JS，支持四路独立小趋势、历史曲线、三级状态条与告警、全屏严重提醒、声音、浏览器通知、API Key、CSV、按通道通风对比和 24/72 小时采样完整率。
- 固件：ESP32-S3-DevKitC-1，5 秒采样、QoS 1、LWT、600 条 LittleFS 离线缓存、板载 RGB 状态/本地报警、WiFi/MQTT 退避、30 秒看门狗；外接 LED/蜂鸣器默认关闭，可按实际接线启用。
- 实物接入：现有设备同时上报 MQ-135、MQ-136、MQ-137 和 MQ-2。保留实物固件，勿用仓库的单路版直接覆盖。页面按通道展示 30 分钟趋势、通风前后均值和 24/72 小时采样完整率。
- 使用：开窗时点击「开始通风」，关窗时点击「结束通风」，再等 5 分钟查看报告。按钮仅记录，不控制窗户。
- 故障链路：后端已兼容旧固件 `dorm/{room}/err` 故障/恢复报文；仓库固件通过带 `SENSOR_ERR` 的数据报文报告故障。
- 测试：65 项自动化测试通过；仓库 ESP32-S3 固件本轮编译成功（RAM 14.4%，Flash 32.0%）。
- 仍需现场完成：取得并合并正在上报的完整多气体固件源码（其中包含 `aqn`、`mq136_*`、`mq137_*`、`mq2_*`、`reconn` 字段）、各通道 MQ 基线校准、仓库固件的断网 10 分钟实测、连续 24/72 小时运行证据和硬件照片。

## 系统组成

```text
DHT22 / MQ-135 / MQ-136 / MQ-137 / MQ-2 ─ ESP32 ─ WiFi/MQTT ─ Mosquitto ─ FastAPI/SQLite ─ Web
```

- 固件：`firmware/`
- 后端：`backend/`
- 前端：`web/`
- 模拟器：`tools/simulate_device.py`、`tools/simulate_mqtt_device.py`
- 测试：`tests/`
- 文档：`docs/`
- 部署：`docker-compose.yml`、`Dockerfile`、`start.bat`、`start.sh`

## 快速启动（Docker，推荐）

```powershell
.\start.bat
```

浏览器打开 `http://127.0.0.1:8000/`。该命令启动 FastAPI、本地 Mosquitto 和 SQLite 数据卷。

本地不使用 Docker：

```powershell
py -m pip install -r .\backend\requirements.txt
$env:AIR_DB_PATH = "$PWD\backend\air_monitor.db"
py -m uvicorn backend.app:app --host 0.0.0.0 --port 8000
```

不设置 `MQTT_HOST` 时，后端以 REST-only 模式运行，仍可用模拟器演示。更多部署和运维说明见 [用户手册](docs/05-用户手册.md)。

## 模拟演示

```powershell
py .\tools\simulate_device.py --scenario normal --count 12 --interval 2
py .\tools\simulate_device.py --scenario rising --count 16 --interval 2
py .\tools\simulate_device.py --scenario window --count 16 --interval 2
py .\tools\simulate_device.py --scenario spike --count 8 --interval 2
py .\tools\simulate_device.py --scenario error --count 4 --interval 2
```

`rising` 和 `window` 使用 MQ-135 相对指数，不生成网页不可见的隐藏 CO₂ 告警。通过 MQTT 联调：

```powershell
py .\tools\simulate_mqtt_device.py --scenario rising --count 16 --interval 1 --host 127.0.0.1
```

## 固件编译

```powershell
cd firmware
pio run -e esp32s3
```

复制 `firmware/include/secrets.example.h` 为 `firmware/include/secrets.h` 并填写 WiFi/MQTT 凭据后再编译；该文件已被 Git 忽略。`config.h` 中已设置实机引脚、`esp32-a1` / `dorm-314` 和旧版主题。实际接线、BOM、校准和上电检查见 [06-硬件BOM与接线.md](docs/06-硬件BOM与接线.md)。

Windows 且项目路径包含中文时，PlatformIO 的链接器可能无法生成 `.map` 文件；本项目把构建目录放到 `${LOCALAPPDATA}/pio_build/dorm_air_quality`。Linux/macOS 可删除该 `build_dir` 行，或在环境中设置 `LOCALAPPDATA`。

## 提醒规则

| 指标 | L1 关注 | L2 警告 | L3 严重 |
|---|---|---|---|
| 温度 | >26 或 <20 ℃ | >30 或 <16 ℃ | >36 或 <8 ℃ |
| 湿度 | >60 或 <40 %RH | >75 或 <30 %RH | 未启用 |
| 空气指数 | >1.0 | >1.5 | >2.5 |

- 连续 3 个采样点进入同一等级才触发；
- 5% 回差恢复，降级同样需要连续 3 点；
- 同一设备、指标、等级 5 分钟静默；
- 传感器连续 2 次失败后只报传感器故障，不按环境指标报警；
- 设备超过 90 秒无新读数时判定离线。

## 测试

```powershell
py -m pip install -r .\backend\requirements-dev.txt
py -m unittest discover -s tests -v
```

测试使用 `httpx` 驱动 FastAPI TestClient；后端运行时依赖仍是 `backend/requirements.txt`。

## 文档

- [需求说明书](docs/01-需求说明书.md)
- [设计文档](docs/02-设计文档.md)
- [接口协议](docs/03-接口协议.md)
- [测试报告](docs/04-测试报告.md)
- [用户手册](docs/05-用户手册.md)
- [硬件 BOM 与接线](docs/06-硬件BOM与接线.md)
- [后端说明](backend/README.md)
- [固件说明](firmware/README.md)

另有方案原文：[室内环境监测系统_9周实施方案.pdf](室内环境监测系统_9周实施方案.pdf)。

## 已知限制与后续工作

- 真实 CO₂、TVOC 和甲醛需要更合适的传感器（如 SCD40/SGP30）；当前不使用 MQ-135 冒充 CO₂。
- MQ-136/MQ-137/MQ-2 可被旧版 MQTT 主题或外部设备写入并展示；仓库主固件当前只采集 DHT22 和 MQ-135。已合并的 `w3_mqtt` 源码仅覆盖 DHT22/MQ-135 和 RGB/错误主题，不能生成当前线上报文里的 `aqn` 与多气体字段。
- 网页阈值只影响后端告警；设备端阈值是编译期配置，尚未通过 MQTT `cmd` 动态下发。
- 未实现固件 TLS、微信推送、完整微信小程序和 1 分钟物化聚合表。
- 根目录 `src/air_monitor.py` 和 `run_simulation.py` 是早期独立 CO₂ 原型，**不参与当前部署**，仅保留用于算法对比；当前系统的状态机在 `backend/app.py` 和固件中。
- `miniprogram/` 是未完成的界面占位工程，不属于当前交付范围。

## 版本

- 仓库版本：v1.2.0（2026-12-17）
- 提交前请确认 `.env`、真实 WiFi/MQTT 凭据、数据库和日志不入库。
