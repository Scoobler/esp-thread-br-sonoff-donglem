import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parents[4]
APP = ROOT / "examples/basic_thread_border_router/main/esp_ot_br.c"
STARTUP = ROOT / "examples/basic_thread_border_router/main/dongle_m_rcp_startup.c"


class DongleMStartupContractTests(unittest.TestCase):
    def test_app_uses_manager_before_cache_and_openthread_launch(self):
        source = APP.read_text()
        start = source.index("dongle_m_rcp_startup_run(&rcp_observation)")
        fault = source.index("dongle_m_led_start_rcp_fault()", start)
        cache = source.index("dongle_m_settings_cache_rcp(&rcp_observation)", start)
        launch = source.index("launch_openthread_border_router(&s_openthread_config", start)
        self.assertLess(start, fault)
        self.assertLess(start, cache)
        self.assertLess(cache, launch)

    def test_production_adapter_uses_verified_bundle_identity_and_baud(self):
        source = STARTUP.read_text()
        self.assertIn(".expected_version = bundle->spinel_version", source)
        self.assertIn(".expected_baud = bundle->runtime_baud", source)
        self.assertIn("dongle_m_rcp_manager_start(&manager, observation)", source)


if __name__ == "__main__":
    unittest.main()
