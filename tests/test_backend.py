import tempfile
import unittest
import json
from contextlib import closing
from pathlib import Path
from types import SimpleNamespace
from fastapi.testclient import TestClient

from backend import app as backend


class BackendTests(unittest.TestCase):
    def setUp(self) -> None:
        self.temp_dir = tempfile.TemporaryDirectory()
        backend.DB_PATH = Path(self.temp_dir.name) / "air.db"
        backend.init_db()

    def tearDown(self) -> None:
        self.temp_dir.cleanup()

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
        self.assertTrue(all(row["level"] == "L3" for row in alarms))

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
            self.assertIn("rs_kohm", columns)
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
