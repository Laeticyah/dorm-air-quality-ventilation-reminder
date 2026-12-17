import json
import unittest
from pathlib import Path


class MiniProgramScaffoldTests(unittest.TestCase):
    def test_native_mini_program_has_valid_entry_page_and_placeholder_appid(self) -> None:
        root = Path(__file__).parent.parent / "miniprogram"
        app_config = json.loads((root / "app.json").read_text(encoding="utf-8"))
        project_config = json.loads(
            (root / "project.config.json").read_text(encoding="utf-8")
        )

        self.assertIn("pages/index/index", app_config["pages"])
        self.assertEqual(project_config["appid"], "touristappid")
        for extension in ("js", "json", "wxml", "wxss"):
            self.assertTrue((root / "pages/index" / f"index.{extension}").is_file())


if __name__ == "__main__":
    unittest.main()
