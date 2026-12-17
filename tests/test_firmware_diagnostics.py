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
