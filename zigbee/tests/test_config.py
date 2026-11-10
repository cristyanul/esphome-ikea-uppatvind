"""Configuration/code-generation checks; use zigbee/requirements.txt environment."""
import base64
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile
import unittest

SOURCE = Path(__file__).resolve().parents[1]


class ConfigTests(unittest.TestCase):
    def setUp(self):
        self.temp = tempfile.TemporaryDirectory()
        self.addCleanup(self.temp.cleanup)
        self.config_dir = Path(self.temp.name)
        shutil.copytree(SOURCE / "components", self.config_dir / "components")
        for filename in ("uppatvind-zigbee.yaml", "partitions.csv"):
            shutil.copy(SOURCE / filename, self.config_dir / filename)
        # Public test credentials only. Never load an installation's secrets.
        key = base64.b64encode(bytes(range(32))).decode()
        (self.config_dir / "secrets.yaml").write_text(
            'wifi_ssid: "TEST_ONLY"\nwifi_password: "test-wifi-password"\n'
            f'api_encryption_key: "{key}"\n'
            'ota_password: "test-ota-password"\n'
            'maintenance_password: "test-web-password"\n'
            'migration_key: "test-migration-key"\n'
        )

    def generate(self, **overrides):
        command = [sys.executable, "-m", "esphome"]
        for key, value in overrides.items():
            command += ["-s", key, str(value)]
        command += ["compile", "--only-generate", str(self.config_dir / "uppatvind-zigbee.yaml")]
        return subprocess.run(command, capture_output=True, text=True, timeout=120)

    def generated_source(self):
        return next((self.config_dir / ".esphome/build").glob("*/src/main.cpp")).read_text()

    def test_tested_defaults_reach_codegen(self):
        result = self.generate()
        self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
        source = self.generated_source()
        for setter, value in (("button_pin", 0), ("feedback_pin", 1),
                              ("boot_maintenance_seconds", 120),
                              ("maintenance_seconds", 600), ("feedback_interval_ms", 2000)):
            self.assertIn(f"control->set_{setter}({value});", source)

    def test_alternate_wiring_and_timings_reach_codegen(self):
        result = self.generate(button_gpio=2, feedback_gpio=3,
                               boot_maintenance_seconds=180,
                               maintenance_seconds=900, feedback_interval_ms=3000)
        self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
        source = self.generated_source()
        for setter, value in (("button_pin", 2), ("feedback_pin", 3),
                              ("boot_maintenance_seconds", 180),
                              ("maintenance_seconds", 900), ("feedback_interval_ms", 3000)):
            self.assertIn(f"control->set_{setter}({value});", source)

    def test_reject_conflicting_pins(self):
        result = self.generate(button_gpio=2, feedback_gpio=2)
        self.assertNotEqual(result.returncode, 0)
        self.assertIn("must use different GPIOs", result.stdout + result.stderr)

    def test_reject_out_of_bounds_timing(self):
        for key, value in (("boot_maintenance_seconds", 0),
                           ("maintenance_seconds", 86401),
                           ("feedback_interval_ms", 999)):
            with self.subTest(setting=key):
                self.assertNotEqual(self.generate(**{key: value}).returncode, 0)


if __name__ == "__main__":
    unittest.main()
