import importlib.util
import tempfile
import unittest
from pathlib import Path


ROOT = Path(__file__).resolve().parents[3]
SPEC = importlib.util.spec_from_file_location(
    "validate_sdkconfig", ROOT / "tools/release/validate_dongle_m_sdkconfig.py"
)
VALIDATOR = importlib.util.module_from_spec(SPEC)
SPEC.loader.exec_module(VALIDATOR)


class DongleMSdkconfigValidationTests(unittest.TestCase):
    def setUp(self):
        self.temporary = tempfile.TemporaryDirectory()
        self.path = Path(self.temporary.name) / "sdkconfig"

    def tearDown(self):
        self.temporary.cleanup()

    def write_valid_config(self):
        lines = [f"{key}={value}" for key, value in VALIDATOR.REQUIRED_VALUES.items()]
        lines.extend(f"# {key} is not set" for key in VALIDATOR.REQUIRED_DISABLED)
        self.path.write_text("\n".join(lines) + "\n", encoding="utf-8")

    def test_accepts_all_required_effective_features(self):
        self.write_valid_config()
        self.assertEqual(VALIDATOR.validate_sdkconfig(self.path), [])

    def test_rejects_disabled_trel(self):
        self.write_valid_config()
        contents = self.path.read_text(encoding="utf-8")
        self.path.write_text(
            contents.replace("CONFIG_OPENTHREAD_RADIO_TREL=y", "# CONFIG_OPENTHREAD_RADIO_TREL is not set"),
            encoding="utf-8",
        )
        failures = VALIDATOR.validate_sdkconfig(self.path)
        self.assertIn("CONFIG_OPENTHREAD_RADIO_TREL: expected y, got n", failures)

    def test_rejects_enabled_upstream_web_start(self):
        self.write_valid_config()
        with self.path.open("a", encoding="utf-8") as stream:
            stream.write("CONFIG_OPENTHREAD_BR_START_WEB=y\n")
        failures = VALIDATOR.validate_sdkconfig(self.path)
        self.assertIn("CONFIG_OPENTHREAD_BR_START_WEB: expected disabled, got y", failures)

    def test_fault_injection_requires_explicit_private_mode(self):
        self.write_valid_config()
        self.path.write_text(self.path.read_text(encoding="utf-8") +
                             "CONFIG_ESP_BR_DONGLE_M_RCP_FAULT_INJECTION=y\n", encoding="utf-8")
        self.assertIn("CONFIG_ESP_BR_DONGLE_M_RCP_FAULT_INJECTION: expected disabled, got y",
                      VALIDATOR.validate_sdkconfig(self.path))
        self.assertEqual(VALIDATOR.validate_sdkconfig(self.path, fault_injection=True), [])

    def test_accepts_valid_dongle_mp10_config_and_rejects_psram(self):
        lines = [f"{key}={value}" for key, value in VALIDATOR.MP10_REQUIRED_VALUES.items()]
        lines.extend(f"# {key} is not set" for key in VALIDATOR.MP10_REQUIRED_DISABLED)
        self.path.write_text("\n".join(lines) + "\n", encoding="utf-8")
        self.assertEqual(VALIDATOR.validate_sdkconfig(self.path, board="dongle-mp10"), [])
        self.path.write_text(
            self.path.read_text(encoding="utf-8").replace("# CONFIG_SPIRAM is not set", "CONFIG_SPIRAM=y"),
            encoding="utf-8",
        )
        self.assertIn("CONFIG_SPIRAM: expected disabled, got y",
                      VALIDATOR.validate_sdkconfig(self.path, board="dongle-mp10"))


if __name__ == "__main__":
    unittest.main()
