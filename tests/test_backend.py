import tempfile
import time
import unittest
import json
from contextlib import closing
from pathlib import Path
from types import SimpleNamespace
from fastapi.testclient import TestClient

from backend import app as backend
from tools.simulate_device import build_reading


class BackendTests(unittest.TestCase):
    def setUp(self) -> None:
        self.temp_dir = tempfile.TemporaryDirectory()
        backend.DB_PATH = Path(self.temp_dir.name) / "air.db"
        backend.init_db()

    def tearDown(self) -> None:
        self.temp_dir.cleanup()

    def test_mqtt_connection_restores_subscriptions_after_reconnect(self) -> None:
        class FakeMqttClient:
            def __init__(self) -> None:
                self.subscriptions = []

            def subscribe(self, topics: list[tuple[str, int]]) -> tuple[int, int]:
                self.subscriptions.append(topics)
                return 0, len(self.subscriptions)

        client = FakeMqttClient()
        backend.mqtt_connected(
            client,
            None,
            None,
            SimpleNamespace(is_failure=False),
            None,
        )

        self.assertEqual(
            client.subscriptions,
            [[
                (backend.MQTT_TOPIC, 1),
                (backend.MQTT_STATUS_TOPIC, 1),
                (backend.MQTT_LEGACY_TOPIC, 1),
                (backend.MQTT_LEGACY_STATUS_TOPIC, 1),
                (backend.MQTT_LEGACY_ERROR_TOPIC, 1),
            ]],
        )

    def test_reading_creates_device_and_deduplicates_alarm(self) -> None:
        payload = backend.ReadingIn(
            device_id="esp32-a1",
            room="dorm-302",
            ts=1000,
            temp=31,
            humi=80,
            aq_index=3.0,
        )
        for timestamp in (1000, 1030, 1060):
            backend.save_reading(payload.model_copy(update={"ts": timestamp}))
        with closing(backend.connect_db()) as db:
            devices = db.execute("SELECT device_id, online FROM device").fetchall()
            alarms = db.execute("SELECT metric, level FROM alarm").fetchall()
        self.assertEqual([(row["device_id"], row["online"]) for row in devices], [("esp32-a1", 1)])
        self.assertEqual(len(alarms), 3)
        self.assertEqual(
            sorted((row["metric"], row["level"]) for row in alarms),
            [("aq_index", "L3"), ("humi", "L2"), ("temp", "L2")],
        )

    def test_temp_alarm_has_three_levels_and_five_percent_hysteresis(self) -> None:
        for timestamp in (1000, 1010, 1020):
            backend.save_reading(
                backend.ReadingIn(
                    device_id="level-device",
                    room="dorm-302",
                    ts=timestamp,
                    temp=27,
                )
            )
        for timestamp in (1030, 1040, 1050):
            backend.save_reading(
                backend.ReadingIn(
                    device_id="level-device",
                    room="dorm-302",
                    ts=timestamp,
                    temp=31,
                )
            )
        for timestamp in (1060, 1070, 1080):
            backend.save_reading(
                backend.ReadingIn(
                    device_id="level-device",
                    room="dorm-302",
                    ts=timestamp,
                    temp=37,
                )
            )
        latest = backend.latest("level-device")[0]
        self.assertEqual(latest["levels"]["temp"], "L3")

        # At 29.5 the raw level is already L1, but it is still inside the 5%
        # recovery band below the L2 threshold (30 * 0.95 = 28.5).
        for timestamp in (1090, 1100, 1110):
            backend.save_reading(
                backend.ReadingIn(
                    device_id="level-device",
                    room="dorm-302",
                    ts=timestamp,
                    temp=29.5,
                )
            )
        self.assertEqual(backend.latest("level-device")[0]["levels"]["temp"], "L2")
        for timestamp in (1120, 1130, 1140):
            backend.save_reading(
                backend.ReadingIn(
                    device_id="level-device",
                    room="dorm-302",
                    ts=timestamp,
                    temp=28.4,
                )
            )
        self.assertEqual(backend.latest("level-device")[0]["levels"]["temp"], "L1")
        for timestamp in (1150, 1160, 1170):
            backend.save_reading(
                backend.ReadingIn(
                    device_id="level-device",
                    room="dorm-302",
                    ts=timestamp,
                    temp=25,
                )
            )
        self.assertEqual(backend.latest("level-device")[0]["levels"]["temp"], "L1")
        for timestamp in (1180, 1190, 1200):
            backend.save_reading(
                backend.ReadingIn(
                    device_id="level-device",
                    room="dorm-302",
                    ts=timestamp,
                    temp=24,
                )
            )
        self.assertEqual(backend.latest("level-device")[0]["levels"], {})
        with closing(backend.connect_db()) as db:
            levels = {
                row["level"]
                for row in db.execute(
                    "SELECT level FROM alarm WHERE device_id=? AND metric='temp'",
                    ("level-device",),
                )
            }
            unrecovered = db.execute(
                """
                SELECT COUNT(*) FROM alarm
                WHERE device_id=? AND metric='temp' AND recovered=0
                """,
                ("level-device",),
            ).fetchone()[0]
        self.assertEqual(levels, {"L1", "L2", "L3"})
        self.assertEqual(unrecovered, 0)

    def test_demo_rising_scenario_creates_visible_air_index_alarm(self) -> None:
        for step in range(12):
            backend.save_reading(
                backend.ReadingIn(
                    **build_reading(
                        "demo-device", "dorm-302", 1000 + step * 5, step, "rising"
                    )
                )
            )
        self.assertEqual(
            backend.latest("demo-device")[0]["levels"].get("aq_index"), "L3"
        )
        with closing(backend.connect_db()) as db:
            levels = {
                row["level"]
                for row in db.execute(
                    "SELECT level FROM alarm WHERE device_id=? AND metric='aq_index'",
                    ("demo-device",),
                )
            }
        self.assertIn("L3", levels)
        self.assertFalse(
            any(
                row["metric"] == "co2_ppm"
                for row in self._device_alarms("demo-device")
            )
        )

    @staticmethod
    def _device_alarms(device_id: str) -> list[dict]:
        with closing(backend.connect_db()) as db:
            return [
                dict(row)
                for row in db.execute(
                    "SELECT metric FROM alarm WHERE device_id=?", (device_id,)
                )
            ]

    def test_invalid_threshold_interval_is_rejected(self) -> None:
        client = TestClient(backend.app)
        response = client.put(
            "/api/threshold",
            json={
                "device_id": "esp32-a1",
                "metric": "temp",
                "warn_hi": 30,
                "alert_hi": 29,
            },
        )
        self.assertEqual(response.status_code, 400)
        response = client.put(
            "/api/threshold",
            json={
                "device_id": "esp32-a1",
                "metric": "temp",
                "notice_lo": 22,
                "warn_lo": 23,
            },
        )
        self.assertEqual(response.status_code, 400)

    def test_two_sensor_errors_create_and_clear_a_sensor_alarm(self) -> None:
        for timestamp in (1000, 1010):
            backend.save_reading(
                backend.ReadingIn(
                    device_id="sensor-device",
                    room="dorm-302",
                    ts=timestamp,
                    temp=24,
                    humi=50,
                    sensor_status="SENSOR_ERR",
                    flag="SENSOR_ERR",
                )
            )
        with closing(backend.connect_db()) as db:
            alarms = db.execute(
                "SELECT metric, level, recovered FROM alarm WHERE device_id=?",
                ("sensor-device",),
            ).fetchall()
        self.assertEqual(
            [(row["metric"], row["level"], row["recovered"]) for row in alarms],
            [("sensor", "L2", 0)],
        )
        self.assertEqual(backend.latest("sensor-device")[0]["levels"]["sensor"], "L2")

        backend.save_reading(
            backend.ReadingIn(
                device_id="sensor-device",
                room="dorm-302",
                ts=1020,
                temp=24,
                humi=50,
                sensor_status="OK",
                flag="OK",
            )
        )
        with closing(backend.connect_db()) as db:
            alarm = db.execute(
                "SELECT recovered FROM alarm WHERE device_id=? AND metric='sensor'",
                ("sensor-device",),
            ).fetchone()
        self.assertEqual(alarm["recovered"], 1)
        self.assertEqual(backend.latest("sensor-device")[0]["levels"], {})

    def test_latest_uses_sample_time_not_insert_order(self) -> None:
        backend.save_reading(
            backend.ReadingIn(
                device_id="backfill-device",
                room="dorm-302",
                ts=2000,
                temp=24,
            )
        )
        backend.save_reading(
            backend.ReadingIn(
                device_id="backfill-device",
                room="dorm-302",
                ts=1000,
                temp=28,
                flag="CACHED",
            )
        )
        latest = backend.latest("backfill-device")[0]
        self.assertEqual(latest["ts"], 2000)
        self.assertEqual(latest["temp"], 24)
        self.assertGreaterEqual(
            backend.devices()[0]["last_seen"], int(time.time()) - 5
        )

    def test_history_can_aggregate_by_minute(self) -> None:
        for timestamp, value in ((60, 1.0), (90, 2.0), (120, 4.0)):
            backend.save_reading(
                backend.ReadingIn(
                    device_id="esp32-a1",
                    room="dorm-302",
                    ts=timestamp,
                    aq_index=value,
                )
            )
        rows = backend.history("esp32-a1", metric="aq_index", from_ts=0, to_ts=200, bucket="1m")
        self.assertEqual(rows[0]["ts"], 60)
        self.assertAlmostEqual(rows[0]["value"], 1.5)
        self.assertEqual(rows[1]["ts"], 120)

    def test_stale_device_is_reported_offline(self) -> None:
        backend.save_reading(
            backend.ReadingIn(
                device_id="esp32-a1",
                room="dorm-302",
                ts=100,
                temp=24,
            )
        )
        # last_seen is the server receive time (supporting cached backfill),
        # so simulate a missed heartbeat explicitly.
        with closing(backend.connect_db()) as db:
            db.execute(
                "UPDATE device SET last_seen=? WHERE device_id=?",
                (int(time.time()) - 1000, "esp32-a1"),
            )
            db.commit()
        rows = backend.devices()
        self.assertEqual(rows[0]["online"], 0)

    def test_thresholds_can_be_updated_and_read(self) -> None:
        payload = backend.ThresholdUpdate(
            device_id="esp32-a1",
            metric="temp",
            warn_hi=28.5,
            alert_hi=30.0,
        )
        self.assertEqual(backend.update_threshold(payload)["updated"], True)
        rows = backend.thresholds("esp32-a1")
        self.assertEqual(rows[0]["metric"], "temp")
        self.assertEqual(rows[0]["warn_hi"], 28.5)

    def test_co2_reading_generates_alarm_and_is_available_in_history(self) -> None:
        for timestamp in (1000, 1030, 1060):
            backend.save_reading(
                backend.ReadingIn(
                    device_id="esp32-a1",
                    room="dorm-302",
                    ts=timestamp,
                    co2_ppm=1500,
                    co2_valid=True,
                )
            )
        with closing(backend.connect_db()) as db:
            row = db.execute(
                "SELECT co2_ppm, co2_valid FROM reading"
            ).fetchone()
            alarm = db.execute(
                "SELECT metric, level FROM alarm WHERE metric='co2_ppm'"
            ).fetchone()
        self.assertEqual(row["co2_ppm"], 1500)
        self.assertEqual(row["co2_valid"], 1)
        self.assertEqual((alarm["metric"], alarm["level"]), ("co2_ppm", "L2"))

    def test_ventilation_event_can_be_created_and_listed(self) -> None:
        backend.save_reading(
            backend.ReadingIn(
                device_id="esp32-a1",
                room="dorm-302",
                ts=1000,
                co2_ppm=1200,
            )
        )
        event = backend.create_ventilation_event(
            backend.VentilationEventIn(
                device_id="esp32-a1",
                started_at=1010,
                ended_at=1090,
                note="开窗通风",
            )
        )
        rows = backend.ventilation_events(device_id="esp32-a1")
        self.assertTrue(event["created"])
        self.assertEqual(len(rows), 1)
        self.assertEqual(rows[0]["note"], "开窗通风")

    def test_export_contains_co2_columns(self) -> None:
        backend.save_reading(
            backend.ReadingIn(
                device_id="esp32-a1",
                room="dorm-302",
                ts=1000,
                co2_ppm=900,
                rs_kohm=15.3,
            )
        )
        client = TestClient(backend.app)
        response = client.get("/api/export.csv?from=900&to=1100")
        self.assertEqual(response.status_code, 200)
        self.assertIn("co2_ppm", response.text)
        self.assertIn("rs_kohm", response.text)
        self.assertIn("15.3", response.text)
        self.assertIn("900", response.text)

    def test_device_detail_and_update(self) -> None:
        backend.save_reading(
            backend.ReadingIn(
                device_id="esp32-a1",
                room="dorm-302",
                ts=1000,
                temp=24,
            )
        )
        updated = backend.update_device(
            "esp32-a1",
            backend.DeviceUpdate(name="模拟设备", room="dorm-303"),
        )
        detail = backend.device_detail("esp32-a1")
        self.assertEqual(updated["room"], "dorm-303")
        self.assertEqual(detail["name"], "模拟设备")
        self.assertEqual(detail["reading_count"], 1)

    def test_alarm_page_supports_ack_filter_and_offset(self) -> None:
        for timestamp, temp, humi in (
            (1000, 31, None),
            (1010, 31, None),
            (1020, 31, None),
            (1030, None, 80),
            (1040, None, 80),
            (1050, None, 80),
        ):
            backend.save_reading(
                backend.ReadingIn(
                    device_id="esp32-a1",
                    room="dorm-302",
                    ts=timestamp,
                    temp=temp,
                    humi=humi,
                )
            )
        backend.acknowledge_alarm(1, backend.AlarmAck(acked_by="tester"))
        rows = backend.alarm_page(device_id="esp32-a1", acked=False, limit=1, offset=0)
        self.assertEqual(len(rows), 1)
        self.assertEqual(rows[0]["acked"], 0)

    def test_device_registration_pagination_and_safe_delete(self) -> None:
        created = backend.create_device(
            backend.DeviceCreate(
                device_id="esp32-b2",
                room="dorm-303",
                name="备用设备",
            )
        )
        self.assertTrue(created["created"])
        backend.save_reading(
            backend.ReadingIn(
                device_id="esp32-b2",
                room="dorm-303",
                ts=1000,
                co2_ppm=700,
            )
        )
        rows = backend.readings_page(device_id="esp32-b2", limit=1, offset=0)
        self.assertEqual(len(rows), 1)
        with self.assertRaises(Exception):
            backend.delete_device("esp32-b2")
        result = backend.delete_device("esp32-b2", delete_readings=True)
        self.assertTrue(result["deleted"])

    def test_alarm_is_marked_recovered_after_returning_below_warn_level(self) -> None:
        for timestamp in (1000, 1010, 1020):
            backend.save_reading(
                backend.ReadingIn(
                    device_id="esp32-a1",
                    room="dorm-302",
                    ts=timestamp,
                    co2_ppm=1500,
                )
            )
        for timestamp in (1100, 1110, 1120):
            backend.save_reading(
                backend.ReadingIn(
                    device_id="esp32-a1",
                    room="dorm-302",
                    ts=timestamp,
                    co2_ppm=900,
                )
            )
        with closing(backend.connect_db()) as db:
            alarm = db.execute(
                "SELECT recovered, recovered_at FROM alarm WHERE metric='co2_ppm'"
            ).fetchone()
        self.assertEqual(alarm["recovered"], 1)
        self.assertEqual(alarm["recovered_at"], 1120)

    def test_statistics_returns_metric_summary(self) -> None:
        for timestamp, co2 in ((1000, 800), (1010, 1200), (1020, 1600)):
            backend.save_reading(
                backend.ReadingIn(
                    device_id="esp32-a1",
                    room="dorm-302",
                    ts=timestamp,
                    co2_ppm=co2,
                )
            )
        result = backend.statistics(
            device_id="esp32-a1",
            metric="co2_ppm",
            from_ts=900,
            to_ts=1100,
        )
        self.assertEqual(result["count"], 3)
        self.assertEqual(result["minimum"], 800)
        self.assertEqual(result["maximum"], 1600)
        self.assertAlmostEqual(result["average"], 1200)

    def test_ventilation_analysis_calculates_co2_drop(self) -> None:
        backend.save_reading(
            backend.ReadingIn(
                device_id="esp32-a1",
                room="dorm-302",
                ts=1000,
                co2_ppm=1700,
            )
        )
        backend.save_reading(
            backend.ReadingIn(
                device_id="esp32-a1",
                room="dorm-302",
                ts=1600,
                co2_ppm=900,
            )
        )
        event = backend.create_ventilation_event(
            backend.VentilationEventIn(
                device_id="esp32-a1",
                started_at=1010,
                ended_at=1600,
            )
        )
        result = backend.ventilation_analysis(event["id"])
        self.assertEqual(result["before_co2"], 1700)
        self.assertEqual(result["after_co2"], 900)
        self.assertEqual(result["drop_ppm"], 800)
        self.assertTrue(result["effective"])

    def test_database_backup_creates_file(self) -> None:
        backup_dir = Path(self.temp_dir.name) / "backups"
        original = backend.BACKUP_DIR
        backend.BACKUP_DIR = backup_dir
        try:
            target = backend.backup_database()
            self.assertTrue(target.exists())
            self.assertGreater(target.stat().st_size, 0)
        finally:
            backend.BACKUP_DIR = original

    def test_health_reports_database_and_mqtt_configuration(self) -> None:
        result = backend.health()
        self.assertEqual(result["status"], "ok")
        self.assertEqual(result["database"], "ok")
        self.assertFalse(result["mqtt"])
        self.assertIn("mqtt_configured", result)

    def test_device_status_endpoints_update_state(self) -> None:
        backend.create_device(
            backend.DeviceCreate(device_id="esp32-status", room="dorm-304")
        )
        online = backend.mark_device_online("esp32-status")
        offline = backend.mark_device_offline("esp32-status")
        self.assertTrue(online["online"])
        self.assertFalse(offline["online"])

    def test_query_range_limit_is_enforced(self) -> None:
        original = backend.MAX_QUERY_RANGE_SECONDS
        backend.MAX_QUERY_RANGE_SECONDS = 60
        try:
            with self.assertRaises(Exception):
                backend.history(
                    "esp32-a1",
                    metric="co2_ppm",
                    from_ts=0,
                    to_ts=61,
                    bucket="raw",
                )
        finally:
            backend.MAX_QUERY_RANGE_SECONDS = original

    def test_backup_listing_returns_created_backups(self) -> None:
        original = backend.BACKUP_DIR
        backend.BACKUP_DIR = Path(self.temp_dir.name) / "backups"
        try:
            backend.backup_database()
            rows = backend.list_backups()
            self.assertEqual(len(rows), 1)
            self.assertTrue(rows[0]["name"].startswith("air_monitor_"))
        finally:
            backend.BACKUP_DIR = original

    def test_clear_device_data_removes_only_readings_and_alarms(self) -> None:
        client = TestClient(backend.app)
        for device_id, room, timestamp in (
            ("selected-device", "dorm-301", 1000),
            ("other-device", "dorm-302", 1001),
        ):
            backend.save_reading(
                backend.ReadingIn(
                    device_id=device_id,
                    room=room,
                    ts=timestamp,
                    temp=31,
                )
            )
        with closing(backend.connect_db()) as db:
            db.execute(
                "INSERT INTO alarm(device_id, metric, level, value, ts) VALUES (?, ?, ?, ?, ?)",
                ("selected-device", "temp", "L2", 31, 1000),
            )
            db.execute(
                "INSERT INTO alarm(device_id, metric, level, value, ts) VALUES (?, ?, ?, ?, ?)",
                ("other-device", "temp", "L2", 31, 1001),
            )
            db.execute(
                """
                INSERT INTO alarm_state(device_id, metric, high_count) VALUES (?, ?, ?)
                ON CONFLICT(device_id, metric) DO UPDATE SET high_count=excluded.high_count
                """,
                ("selected-device", "temp", 2),
            )
            db.execute(
                "INSERT INTO threshold(device_id, metric, warn_hi) VALUES (?, ?, ?)",
                ("selected-device", "temp", 28),
            )
            db.execute(
                "INSERT INTO config(device_id, sample_interval, push_interval) VALUES (?, ?, ?)",
                ("selected-device", 5, 30),
            )
            db.commit()

        response = client.post(
            "/api/maintenance/clear",
            json={"device_id": "selected-device"},
        )

        self.assertEqual(response.status_code, 200)
        self.assertEqual(
            response.json(),
            {
                "device_id": "selected-device",
                "deleted_readings": 1,
                "deleted_alarms": 1,
            },
        )
        with closing(backend.connect_db()) as db:
            self.assertEqual(
                db.execute(
                    "SELECT COUNT(*) FROM reading WHERE device_id='selected-device'"
                ).fetchone()[0],
                0,
            )
            self.assertEqual(
                db.execute(
                    "SELECT COUNT(*) FROM alarm WHERE device_id='selected-device'"
                ).fetchone()[0],
                0,
            )
            self.assertEqual(
                db.execute(
                    "SELECT COUNT(*) FROM alarm_state WHERE device_id='selected-device'"
                ).fetchone()[0],
                0,
            )
            self.assertEqual(
                db.execute(
                    "SELECT COUNT(*) FROM reading WHERE device_id='other-device'"
                ).fetchone()[0],
                1,
            )
            self.assertEqual(
                db.execute(
                    "SELECT COUNT(*) FROM alarm WHERE device_id='other-device'"
                ).fetchone()[0],
                1,
            )
            self.assertEqual(
                db.execute(
                    "SELECT COUNT(*) FROM device WHERE device_id='selected-device'"
                ).fetchone()[0],
                1,
            )
            self.assertEqual(
                db.execute(
                    "SELECT COUNT(*) FROM threshold WHERE device_id='selected-device'"
                ).fetchone()[0],
                1,
            )
            self.assertEqual(
                db.execute(
                    "SELECT COUNT(*) FROM config WHERE device_id='selected-device'"
                ).fetchone()[0],
                1,
            )

    def test_clear_device_data_rejects_unknown_device_without_mutation(self) -> None:
        backend.save_reading(
            backend.ReadingIn(
                device_id="existing-device",
                room="dorm-301",
                ts=1000,
                temp=24,
            )
        )

        response = TestClient(backend.app).post(
            "/api/maintenance/clear",
            json={"device_id": "missing-device"},
        )

        self.assertEqual(response.status_code, 404)
        self.assertEqual(len(backend.latest("existing-device")), 1)

    def test_api_key_middleware_protects_api_when_enabled(self) -> None:
        original = backend.API_KEY
        backend.API_KEY = "test-key"
        try:
            client = TestClient(backend.app)
            self.assertEqual(client.get("/api/summary").status_code, 401)
            self.assertEqual(
                client.get("/api/summary", headers={"X-API-Key": "test-key"}).status_code,
                200,
            )
            self.assertEqual(client.get("/api/health").status_code, 200)
        finally:
            backend.API_KEY = original

    def test_mqtt_data_callback_parses_and_stores_reading(self) -> None:
        payload = backend.ReadingIn(
            device_id="mqtt-device",
            room="dorm-mqtt",
            ts=1000,
            co2_ppm=1200,
        ).model_dump()
        message = SimpleNamespace(
            topic="home/dorm-mqtt/mqtt-device/data",
            payload=json.dumps(payload).encode("utf-8"),
        )
        backend.mqtt_message(None, None, message)
        latest = backend.latest("mqtt-device")
        self.assertEqual(len(latest), 1)
        self.assertEqual(latest[0]["co2_ppm"], 1200)

    def test_mqtt_legacy_environment_format_is_normalized_and_stored(self) -> None:
        payload = {
            "ts": 1000,
            "dev": "lkc",
            "room": "dorm-314",
            "t": 26.4,
            "h": 68.2,
            "rs": 15.3,
            "aq": 1.18,
            "rssi": -55,
        }
        message = SimpleNamespace(
            topic="dorm/dorm-314/env",
            payload=json.dumps(payload).encode("utf-8"),
        )

        backend.mqtt_message(None, None, message)

        latest = backend.latest("lkc")
        self.assertEqual(len(latest), 1)
        self.assertEqual(latest[0]["room"], "dorm-314")
        self.assertEqual(latest[0]["temp"], 26.4)
        self.assertEqual(latest[0]["humi"], 68.2)
        self.assertEqual(latest[0]["aq_index"], 1.18)
        self.assertEqual(latest[0]["rs_kohm"], 15.3)
        self.assertIsNone(latest[0]["co2_ppm"])
        self.assertEqual(latest[0]["co2_valid"], 0)

    def test_mqtt_legacy_environment_stores_multi_gas_sensor_fields(self) -> None:
        payload = {
            "ts": 1000,
            "dev": "esp32-a1",
            "room": "dorm-314",
            "t": 14.5,
            "h": 68.3,
            "rs": 98.3,
            "aq": 0.47,
            "mq136_rs": 60.7,
            "mq136_aq": -1.0,
            "mq137_rs": 31.5,
            "mq137_aq": -1.0,
            "mq2_rs": 146.2,
            "mq2_aq": -1.0,
            "rssi": -56,
        }
        message = SimpleNamespace(
            topic="dorm/dorm-314/env",
            payload=json.dumps(payload).encode("utf-8"),
        )

        backend.mqtt_message(None, None, message)

        latest = backend.latest("esp32-a1")[0]
        self.assertEqual(
            {
                field: latest[field]
                for field in (
                    "mq136_rs",
                    "mq136_aq",
                    "mq137_rs",
                    "mq137_aq",
                    "mq2_rs",
                    "mq2_aq",
                )
            },
            {
                "mq136_rs": 60.7,
                "mq136_aq": -1.0,
                "mq137_rs": 31.5,
                "mq137_aq": -1.0,
                "mq2_rs": 146.2,
                "mq2_aq": -1.0,
            },
        )
        page = backend.readings_page(device_id="esp32-a1", limit=1)
        self.assertEqual(page[0]["mq137_rs"], 31.5)
        history = TestClient(backend.app).get(
            "/api/history?device_id=esp32-a1&metric=mq136_aq&from=0&to=2000"
        )
        self.assertEqual(history.status_code, 200)
        self.assertEqual(history.json()[0]["value"], -1.0)
        csv_response = TestClient(backend.app).get("/api/export.csv?from=0&to=2000")
        self.assertEqual(csv_response.status_code, 200)
        self.assertIn("mq136_aq", csv_response.text)
        self.assertIn("-1.0", csv_response.text)

    def test_readings_page_returns_multiple_rows_with_rs_values(self) -> None:
        for timestamp, rs in ((1000, 15.3), (1005, 14.8), (1010, 14.2)):
            backend.save_reading(
                backend.ReadingIn(
                    device_id="lkc",
                    room="dorm-314",
                    ts=timestamp,
                    rs_kohm=rs,
                )
            )

        rows = backend.readings_page(device_id="lkc", limit=2)

        self.assertEqual([row["ts"] for row in rows], [1010, 1005])
        self.assertEqual([row["rs_kohm"] for row in rows], [14.2, 14.8])

    def test_init_db_adds_rs_column_to_existing_readings_table(self) -> None:
        original_path = backend.DB_PATH
        legacy_path = Path(self.temp_dir.name) / "legacy.db"
        try:
            backend.DB_PATH = legacy_path
            with closing(backend.connect_db()) as db:
                db.execute(
                    """
                    CREATE TABLE reading (
                        device_id TEXT NOT NULL, ts INTEGER NOT NULL,
                        temp REAL, humi REAL, aq_raw INTEGER, aq_index REAL,
                        co2_ppm REAL, co2_valid INTEGER NOT NULL DEFAULT 1,
                        sensor_status TEXT NOT NULL DEFAULT 'OK', lux REAL,
                        rssi INTEGER, flag TEXT NOT NULL
                    )
                    """
                )
            backend.init_db()
            with closing(backend.connect_db()) as db:
                columns = {
                    row["name"] for row in db.execute("PRAGMA table_info(reading)")
                }
            self.assertTrue(
                {
                    "rs_kohm",
                    "mq136_rs",
                    "mq136_aq",
                    "mq137_rs",
                    "mq137_aq",
                    "mq2_rs",
                    "mq2_aq",
                }.issubset(columns)
            )
        finally:
            backend.DB_PATH = original_path

    def test_mqtt_legacy_status_updates_unique_device_in_room(self) -> None:
        backend.save_reading(
            backend.ReadingIn(device_id="lkc", room="dorm-314", ts=1000)
        )
        message = SimpleNamespace(
            topic="dorm/dorm-314/status",
            payload=b"offline",
        )

        backend.mqtt_legacy_status_message(None, None, message)

        self.assertEqual(backend.device_detail("lkc")["online"], 0)

    def test_mqtt_legacy_environment_rejects_topic_room_mismatch(self) -> None:
        message = SimpleNamespace(
            topic="dorm/dorm-314/env",
            payload=json.dumps(
                {"dev": "lkc", "room": "dorm-other", "t": 26, "h": 60, "aq": 1.2}
            ).encode("utf-8"),
        )

        backend.mqtt_message(None, None, message)

        self.assertEqual(backend.latest("lkc"), [])

    def test_mqtt_legacy_error_trigger_and_recovery_are_recorded(self) -> None:
        def send(payload: dict) -> None:
            backend.mqtt_legacy_error_message(
                None,
                None,
                SimpleNamespace(
                    topic="dorm/dorm-314/err",
                    payload=json.dumps(payload).encode("utf-8"),
                ),
            )

        send({"dev": "w3-board", "room": "dorm-314", "ts": 1000, "err": "dht", "detail": "read_nan", "rssi": -60})
        send({"dev": "w3-board", "room": "dorm-314", "ts": 1030, "err": "sensors", "detail": "dht:read_nan,mq135:adc_zero", "rssi": -61})
        with closing(backend.connect_db()) as db:
            alarms = db.execute(
                "SELECT metric, level, recovered FROM alarm WHERE device_id='w3-board'"
            ).fetchall()
            readings = db.execute(
                "SELECT sensor_status, flag FROM reading WHERE device_id='w3-board' ORDER BY ts"
            ).fetchall()
        self.assertEqual([(a["metric"], a["level"], a["recovered"]) for a in alarms], [("sensor", "L2", 0)])
        self.assertEqual([(r["sensor_status"], r["flag"]) for r in readings], [("SENSOR_ERR", "SENSOR_ERR")] * 2)

        send({"dev": "w3-board", "room": "dorm-314", "ts": 1060, "err": "sensors", "detail": "recovered", "rssi": -62})
        with closing(backend.connect_db()) as db:
            alarm = db.execute("SELECT recovered FROM alarm WHERE device_id='w3-board'").fetchone()
            last = db.execute("SELECT sensor_status, flag FROM reading WHERE device_id='w3-board' ORDER BY ts DESC LIMIT 1").fetchone()
        self.assertEqual(alarm["recovered"], 1)
        self.assertEqual((last["sensor_status"], last["flag"]), ("OK", "RECOVERED"))

    def test_mqtt_legacy_error_rejects_wrong_room_and_missing_fields(self) -> None:
        backend.mqtt_legacy_error_message(
            None,
            None,
            SimpleNamespace(
                topic="dorm/dorm-314/err",
                payload=json.dumps({"dev": "bad", "room": "other", "ts": 1000, "err": "dht"}).encode(),
            ),
        )
        backend.mqtt_legacy_error_message(
            None,
            None,
            SimpleNamespace(topic="dorm/dorm-314/err", payload=b"{}"),
        )
        with closing(backend.connect_db()) as db:
            self.assertEqual(db.execute("SELECT count(*) FROM reading WHERE device_id='bad'").fetchone()[0], 0)

    def test_legacy_payload_prefers_normalized_gas_values_and_flags_bad_channel(self) -> None:
        payload = {
            "ts": 2000,
            "dev": "norm-board",
            "room": "dorm-314",
            "t": 22,
            "h": 50,
            "rs": 100,
            "aq": 0.8,
            "aqn": 1.2,
            "mq136_rs": 0,
            "mq136_aq": 0.5,
            "mq136_aqn": 0.7,
            "mq137_rs": 40,
            "mq137_aq": 0.8,
            "mq137_aqn": 1.1,
            "mq2_rs": 500,
            "mq2_aq": 1.2,
            "mq2_aqn": 1.4,
            "reconn": 2,
        }
        backend.mqtt_message(
            None,
            None,
            SimpleNamespace(
                topic="dorm/dorm-314/env",
                payload=json.dumps(payload).encode("utf-8"),
            ),
        )
        latest = backend.latest("norm-board")[0]
        self.assertEqual(latest["aq_index"], 1.2)
        self.assertEqual(latest["mq136_aq"], -1)
        self.assertEqual(latest["mq137_aq"], 1.1)
        self.assertEqual(latest["mq2_aq"], 1.4)
        self.assertEqual(latest["sensor_status"], "SENSOR_ERR")

    def test_standard_payload_prefers_normalized_values_when_present(self) -> None:
        backend.mqtt_message(
            None,
            None,
            SimpleNamespace(
                topic="home/dorm-314/std-board/data",
                payload=json.dumps(
                    {
                        "device_id": "std-board",
                        "room": "dorm-314",
                        "ts": 2001,
                        "temp": 22,
                        "humi": 50,
                        "aq_index": 0.8,
                        "aqn": 1.2,
                        "mq136_rs": 100,
                        "mq136_aq": 0.5,
                        "mq136_aqn": 1.1,
                        "mq137_rs": 40,
                        "mq137_aq": 0.6,
                        "mq137_aqn": 0.9,
                        "mq2_rs": 500,
                        "mq2_aq": 1.0,
                        "mq2_aqn": 1.3,
                    }
                ).encode("utf-8"),
            ),
        )
        latest = backend.latest("std-board")[0]
        self.assertEqual(latest["aq_index"], 1.2)
        self.assertEqual(latest["mq136_aq"], 1.1)
        self.assertEqual(latest["mq137_aq"], 0.9)
        self.assertEqual(latest["mq2_aq"], 1.3)

    def test_mqtt_status_callback_updates_device_state(self) -> None:
        backend.create_device(
            backend.DeviceCreate(device_id="mqtt-status", room="dorm-mqtt")
        )
        online = SimpleNamespace(
            topic="home/dorm-mqtt/mqtt-status/status",
            payload=b"online",
        )
        offline = SimpleNamespace(
            topic="home/dorm-mqtt/mqtt-status/status",
            payload=b"offline",
        )
        backend.mqtt_status_message(None, None, online)
        self.assertEqual(backend.device_detail("mqtt-status")["online"], 1)
        backend.mqtt_status_message(None, None, offline)
        self.assertEqual(backend.device_detail("mqtt-status")["online"], 0)


if __name__ == "__main__":
    unittest.main()
