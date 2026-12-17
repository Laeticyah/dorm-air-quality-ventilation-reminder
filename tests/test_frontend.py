import re
import unittest
from pathlib import Path


class FrontendTests(unittest.TestCase):
    def test_dashboard_does_not_display_or_process_co2_data(self) -> None:
        html = (Path(__file__).parent.parent / "web" / "index.html").read_text(
            encoding="utf-8"
        )

        self.assertNotRegex(html, re.compile(r"co2|co₂|二氧化碳", re.IGNORECASE))

    def test_dashboard_renders_combined_temperature_humidity_history(self) -> None:
        html = (Path(__file__).parent.parent / "web" / "index.html").read_text(
            encoding="utf-8"
        )

        self.assertIn('id="tempHumiChart"', html)
        self.assertIn("async function refreshTemperatureHumidityHistory()", html)
        self.assertIn('fetchMetric("temp")', html)
        self.assertIn('fetchMetric("humi")', html)
        self.assertIn("drawTemperatureHumidityChart(tempPoints, humiPoints)", html)

    def test_air_index_chart_uses_finer_vertical_scale(self) -> None:
        html = (Path(__file__).parent.parent / "web" / "index.html").read_text(
            encoding="utf-8"
        )

        self.assertIn("const tickCount = relativeIndex ? 6 : 4;", html)
        self.assertIn("plotHeight * index / (tickCount - 1)", html)
        self.assertIn("(maximum - minimum) * index / (tickCount - 1)", html)
        self.assertIn("const tickDigits = relativeIndex ? 2 : 1;", html)
        self.assertIn("number(labelValue, tickDigits)", html)

    def test_dashboard_displays_multigas_sensor_readings_and_trends(self) -> None:
        html = (Path(__file__).parent.parent / "web" / "index.html").read_text(
            encoding="utf-8"
        )

        for field in ("mq136_aq", "mq137_aq", "mq2_aq"):
            self.assertIn(f'<option value="{field}">', html)
        for element_id in ("mq136Value", "mq137Value", "mq2Value"):
            self.assertIn(f'id="{element_id}"', html)
        self.assertIn("H₂S", html)
        self.assertIn("氨气", html)
        self.assertIn("烟雾", html)
        self.assertIn("<th>H₂S 指数</th>", html)
        self.assertIn("<th>氨气指数</th>", html)
        self.assertIn("<th>烟雾指数</th>", html)
        self.assertIn("无有效指数", html)
        self.assertIn("Number(value) >= 0", html)

    def test_dashboard_describes_normalized_gas_indices(self) -> None:
        html = (Path(__file__).parent.parent / "web" / "index.html").read_text(
            encoding="utf-8"
        )
        self.assertIn("归一化", html)
        self.assertIn("温湿度", html)

    def test_dashboard_offers_confirmed_selected_device_data_clear(self) -> None:
        html = (Path(__file__).parent.parent / "web" / "index.html").read_text(
            encoding="utf-8"
        )

        self.assertIn('id="clearDataButton"', html)
        self.assertIn("/api/maintenance/clear", html)
        self.assertIn("window.confirm(", html)
        self.assertIn("readingSummary", html)
        self.assertIn("deleted_readings", html)
        self.assertIn("deleted_alarms", html)

    def test_dashboard_has_three_level_threshold_controls(self) -> None:
        html = (Path(__file__).parent.parent / "web" / "index.html").read_text(
            encoding="utf-8"
        )

        for field_id in (
            "noticeLoInput",
            "noticeHiInput",
            "warnLoInput",
            "warnHiInput",
            "alertLoInput",
            "alertHiInput",
        ):
            self.assertIn(f'id="{field_id}"', html)
        self.assertIn("DEFAULT_THRESHOLDS", html)
        self.assertIn("连续 3 个采样点", html)
        self.assertIn("5% 回差", html)

    def test_dashboard_handles_api_key_and_csv_export(self) -> None:
        html = (Path(__file__).parent.parent / "web" / "index.html").read_text(
            encoding="utf-8"
        )

        self.assertIn('id="apiKeyButton"', html)
        self.assertIn("X-API-Key", html)
        self.assertIn("api_key_enabled", html)
        self.assertIn("async function exportCsv()", html)
        self.assertIn("response.blob()", html)

    def test_dashboard_renders_active_levels_and_critical_alert(self) -> None:
        html = (Path(__file__).parent.parent / "web" / "index.html").read_text(
            encoding="utf-8"
        )

        self.assertIn('id="severityBanner"', html)
        self.assertIn("activeLevelMap(reading)", html)
        self.assertIn("L3 严重", html)
        self.assertIn('id="criticalOverlay"', html)
        self.assertIn("showCriticalAlert", html)
        self.assertIn('id="soundButton"', html)
        self.assertIn("playAlarmTone", html)
        self.assertIn("sensor", html)
        self.assertIn("const POLL_INTERVAL_MS = 5000;", html)


if __name__ == "__main__":
    unittest.main()
