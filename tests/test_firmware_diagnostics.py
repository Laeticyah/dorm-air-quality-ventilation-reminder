import unittest
from pathlib import Path


class FirmwareDiagnosticsTests(unittest.TestCase):
    def test_firmware_reports_wifi_mqtt_and_publish_status(self) -> None:
        source = (
            Path(__file__).parent.parent / "firmware" / "src" / "main.cpp"
        ).read_text(encoding="utf-8")

        self.assertIn("[WIFI] Connected", source)
        self.assertIn("[WIFI] Disconnected", source)
        self.assertIn("[MQTT] Connected", source)
        self.assertIn("[MQTT] Connect failed", source)
        self.assertIn("[PUB] OK topic=", source)
        self.assertIn("[PUB] FAILED topic=", source)
        self.assertIn("[CACHE] restored", source)

    def test_firmware_has_offline_cache_local_alarm_and_qos1(self) -> None:
        source = (
            Path(__file__).parent.parent / "firmware" / "src" / "main.cpp"
        ).read_text(encoding="utf-8")
        header = (
            Path(__file__).parent.parent / "firmware" / "include" / "config.h"
        ).read_text(encoding="utf-8")
        platformio = (
            Path(__file__).parent.parent / "firmware" / "platformio.ini"
        ).read_text(encoding="utf-8")

        self.assertIn("CACHE_SLOT_COUNT = 600", header)
        self.assertIn("cacheAppend(payload)", source)
        self.assertIn('doc["flag"] = "CACHED"', source)
        self.assertIn("mqtt.publish(dataTopic.c_str(), payload, false, 1)", source)
        self.assertIn("startBuzzPattern", source)
        self.assertIn("serviceLeds", source)
        self.assertIn("esp_task_wdt_add", source)
        self.assertIn("256dpi/MQTT", platformio)
        self.assertIn("build_dir = ${sysenv.LOCALAPPDATA}/pio_build", platformio)
        self.assertNotIn("C:/pio_build", platformio)
        self.assertNotIn("PubSubClient", platformio)

    def test_firmware_matches_confirmed_board_wiring_and_topic(self) -> None:
        root = Path(__file__).parent.parent
        source = (root / "firmware" / "src" / "main.cpp").read_text(encoding="utf-8")
        header = (root / "firmware" / "include" / "config.h").read_text(encoding="utf-8")

        self.assertIn("DHT_PIN = 5", header)
        self.assertIn("RGB_LED_PIN = 48", header)
        self.assertIn('DEVICE_ID[] = "esp32-a1"', header)
        self.assertIn('ROOM[] = "dorm-314"', header)
        self.assertIn("USE_LEGACY_TOPIC = true", header)
        self.assertIn("rgbLedWrite", source)
        self.assertIn('dataTopic = "dorm/"', source)
        self.assertIn('statusTopic = "dorm/"', source)

    def test_firmware_secrets_are_local_only(self) -> None:
        root = Path(__file__).parent.parent
        header = (root / "firmware" / "include" / "config.h").read_text(encoding="utf-8")
        ignored = (root / ".gitignore").read_text(encoding="utf-8")
        example = root / "firmware" / "include" / "secrets.example.h"

        self.assertIn('__has_include("secrets.h")', header)
        self.assertIn("firmware/include/secrets.h", ignored)
        self.assertTrue(example.exists())
        self.assertIn("YOUR_WIFI_SSID", example.read_text(encoding="utf-8"))

    def test_firmware_merges_four_gas_normalization_and_calibration(self) -> None:
        root = Path(__file__).parent.parent
        source = (root / "firmware" / "src" / "main.cpp").read_text(encoding="utf-8")
        header = (root / "firmware" / "include" / "config.h").read_text(encoding="utf-8")

        for token in (
            "MQ136_PIN = 2",
            "MQ137_PIN = 6",
            "MQ2_PIN = 7",
            "MQ135_DEFAULT_R0_KOHM = 126.1f",
            "MQ136_DEFAULT_R0_KOHM = 230.4f",
            "MQ137_DEFAULT_R0_KOHM = 48.7f",
            "MQ2_DEFAULT_R0_KOHM = 836.5f",
            "AQ_TREF = 8.5f",
            "AQ_RHREF = 66.7f",
            "WARMUP_MS = 20UL * 60UL * 1000UL",
            "MQTT_CLIENT_TIMEOUT_MS = 3000",
        ):
            self.assertIn(token, header)
        for token in (
            '"r0_mq135"',
            '"r0_mq136"',
            '"r0_mq137"',
            '"r0_mq2"',
            'preferences.begin("gas"',
            '"aqn"',
            '"mq136_aqn"',
            '"mq137_aqn"',
            '"mq2_aqn"',
            '"reconn"',
            "computeNormalization",
            "calibrateAll",
            "mqttReconnectCount",
        ):
            self.assertIn(token, source)

    def test_firmware_uses_receive_safe_sensor_failure_handling(self) -> None:
        source = (
            Path(__file__).parent.parent / "firmware" / "src" / "main.cpp"
        ).read_text(encoding="utf-8")

        self.assertIn("dhtFailureCount >= 2", source)
        self.assertIn("mqFailureCount >= 2", source)
        self.assertIn("sensor_status", source)
        self.assertIn('"SENSOR_ERR"', source)


if __name__ == "__main__":
    unittest.main()
