import unittest

from tools.simulate_device import build_reading


class SimulatorScenarioTests(unittest.TestCase):
    def test_active_demo_uses_mq135_index_not_reserved_gas_fields(self) -> None:
        reading = build_reading("esp32-sim", "dorm-302", 1000, 0, "normal")

        self.assertEqual(reading["sensor_status"], "OK")
        self.assertIn("aq_index", reading)
        self.assertNotIn("co2_ppm", reading)

    def test_rising_scenario_reaches_critical_air_index(self) -> None:
        readings = [
            build_reading("esp32-sim", "dorm-302", 1000 + step, step, "rising")
            for step in range(12)
        ]

        self.assertGreaterEqual(readings[-1]["aq_index"], 2.5)
        self.assertEqual(readings[0]["sensor_status"], "OK")

    def test_error_scenario_marks_sensor_error_and_clears_values(self) -> None:
        reading = build_reading("esp32-sim", "dorm-302", 1000, 0, "error")

        self.assertEqual(reading["sensor_status"], "SENSOR_ERR")
        self.assertIsNone(reading["temp"])
        self.assertIsNone(reading["humi"])
        self.assertIsNone(reading["aq_index"])


if __name__ == "__main__":
    unittest.main()
