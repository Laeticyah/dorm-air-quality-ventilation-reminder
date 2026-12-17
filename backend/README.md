# FastAPI + MQTT + SQLite 后端

## 启动

Docker 方式（推荐，一条命令启动后端和本地 Mosquitto）：

```powershell
.\start.bat
```

本地 Python 方式：

```powershell
py -m pip install -r .\backend\requirements.txt
$env:AIR_DB_PATH = "$PWD\backend\air_monitor.db"
$env:MQTT_HOST = "127.0.0.1"
py -m uvicorn backend.app:app --host 0.0.0.0 --port 8000
```

不设置 `MQTT_HOST` 时，后端以 REST-only 模式工作。也可通过 Docker 连接外部 Broker；此时请在 `.env` 中设置 `MQTT_HOST`、认证和端口。

启动后访问 `http://127.0.0.1:8000/`。页面由 FastAPI 静态托管，不能直接双击 HTML 文件打开。

## 提醒规则

- L1/L2/L3 对应 `notice_* / warn_* / alert_*` 阈值；
- 连续 3 个采样点进入同一等级才触发；
- 对当前等级使用 5% 回差，降级同样需要连续 3 点；
- 同设备、同指标、同等级 5 分钟静默，默认 `ALARM_DEDUP_SECONDS=300`；
- 传感器连续 2 次失败时生成 `sensor` L2 告警，不按环境指标报警；
- 设备超过 90 秒没有新上报时生成设备离线告警。

默认值：

| 指标 | L1 | L2 | L3 |
|---|---|---|---|
| 温度 | >26 / <20 ℃ | >30 / <16 ℃ | >36 / <8 ℃ |
| 湿度 | >60 / <40 %RH | >75 / <30 %RH | 未启用 |
| 空气指数 | >1.0 | >1.5 | >2.5 |
| CO₂（预留） | >1000 | >1400 | >1800 |

四路 MQ 指数都是相对趋势，不是 CO₂ 或目标气体浓度；前端不展示 CO₂。当前实物上报告 MQ-136/MQ-137/MQ-2，仓库固件尚未包含这三路采集。

## 接口

- `GET /api/health`：健康检查、MQTT 和 API Key 状态。
- `POST /api/readings`：写入读数，通常由 MQTT 订阅调用。
- `GET /api/latest?device_id=...`：最新采样；返回体中 `levels` 为当前活动等级。
- `GET /api/devices`、`POST /api/devices`、`GET/PUT/DELETE /api/devices/{device_id}`：设备管理。
- `POST /api/devices/{device_id}/online|offline`：手动更新设备状态。
- `GET /api/history`：按设备、指标、时间范围和 raw/1m/1h 查询。
- `GET /api/readings/page`：原始读数分页。
- `GET /api/summary`：总览统计。
- `GET /api/statistics`、`GET /api/statistics/alarms`：单指标和告警统计。
- `GET /api/alarms`、`GET /api/alarms/page`：告警查询。
- `POST /api/alarms/{id}/ack`：确认告警。
- `PUT /api/threshold`：更新三级阈值；`GET /api/thresholds`：查询已保存阈值。
- `GET/PUT /api/config`：采样/推送周期，预留供后续 MQTT `cmd` 使用。
- `GET /api/export.csv`：导出 CSV。
- `GET/POST /api/ventilation-events`：通风事件列表与开始记录；`POST /api/ventilation-events/{id}/finish`：结束当前记录。
- `GET /api/ventilation-events/{id}/analysis`：开始前和结束后各 5 分钟的四路 MQ 与温湿度对比；保留原有 CO₂ 字段。
- `GET /api/trends?device_id=...`：四路 MQ 近 30 分钟每分钟均值及前后 5 分钟变化百分比。
- `GET /api/quality?device_id=...&hours=24|72`：按 5 秒格统计采样完整率、最长连续缺采和各通道均值、最低、最高、有效格数。
- `POST /api/maintenance/cleanup`：清理过期数据。
- `POST /api/maintenance/clear`：清除指定设备采样、告警和去抖状态，保留设备、阈值和配置。
- `POST /api/maintenance/backup`、`GET /api/maintenance/backups`：SQLite 备份。

### 阈值请求体

```json
{
  "device_id": "esp32s3-a1",
  "metric": "temp",
  "notice_lo": 20,
  "notice_hi": 26,
  "warn_lo": 16,
  "warn_hi": 30,
  "alert_lo": 8,
  "alert_hi": 36
}
```

后端会检查上限递增、下限递减、同等级上下限关系和允许的下限指标；非法请求返回 HTTP 400。

### MQTT

订阅主题：

- `home/+/+/data`
- `home/+/+/status`
- `dorm/+/env`（旧版兼容）
- `dorm/+/status`（旧版兼容）
- `dorm/+/err`（旧版传感器故障和恢复报文）

MQTT 连接成功和重连成功都会重新订阅。后端支持 MQTT 用户名、密码和 TLS 环境变量。缓存补传的报文 `flag` 为 `CACHED`，但服务端仍按原始 `ts` 入库。在线/离线使用 retained 状态和 LWT。

旧版 `dorm/{room}/env` 字段映射：`dev→device_id`、`t→temp`、`h→humi`、`aq→aq_index`、`rs→rs_kohm`。同时保存 `mq136_rs/mq136_aq`、`mq137_rs/mq137_aq`、`mq2_rs/mq2_aq`，但不把它们解释为 ppm 或环境安全结论。主题房间与报文 room 不一致时丢弃。当前实物正在通过这条兼容路径上报，并发送 `aqn`、`mq136_aqn`、`mq137_aqn`、`mq2_aqn`、`reconn`。后端在字段存在时用 `aqn`/`mq*_aqn` 覆盖页面和告警使用的 `aq_index`/`mq*_aq`；`reconn` 当前不入库。任一气体通道的 `rs` 为 0 时，该通道指数记为 -1 并标记为 `SENSOR_ERR`，避免把 ADC 故障误当成空气指数。

`dorm/{room}/err` 报文格式为 `{ts,dev,room,err,detail,rssi}`。后端把普通故障记录为 `SENSOR_ERR` 读数，连续 2 次生成 `sensor` L2；`detail=recovered` 记录一次恢复读数并标记告警恢复。主题和报文的 `room` 必须一致；缺少 `dev` 或 `err` 的报文忽略。

### 安全

- 设置 `API_KEY` 后，除 `/api/health` 外所有 `/api/*` 请求必须带 `X-API-Key`；网页右上角“设置 API 密钥”可在当前浏览器会话中输入。
- 生产环境应配置 `CORS_ORIGINS` 白名单、TLS 或反向代理，并关闭 MQTT 匿名访问。
- `.env`、数据库和真实 MQTT 凭据不要提交到 Git。

## 部署与数据

- Docker Compose 默认后端连接服务名 `mosquitto`；云端 Broker 可通过 `.env` 覆盖。
- 数据默认保留 30 天，清理周期由 `CLEANUP_INTERVAL_SECONDS` 控制。
- 数据库备份默认写入 `BACKUP_DIR`。
- Dockerfile 只复制 `backend/` 和 `web/`，`.dockerignore` 排除 `.env`、数据库和测试数据。

## 测试

```powershell
py -m pip install -r .\backend\requirements-dev.txt
py -m unittest discover -s tests -v
```

当前测试为 69 项。`requirements-dev.txt` 中的 `httpx` 是 FastAPI TestClient 的测试依赖，不是运行时依赖。
