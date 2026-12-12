import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parents[4]
APP = ROOT / "examples/basic_thread_border_router/main/esp_ot_br.c"
STARTUP = ROOT / "examples/basic_thread_border_router/main/dongle_m_rcp_startup.c"
LAUNCH = ROOT / "examples/common/thread_border_router/src/border_router_launch.c"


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

    def test_fixed_dataset_kconfig_uses_idf_autostart_and_preserves_board_startup(self):
        source = LAUNCH.read_text()
        dataset = source.index("otDatasetGetActiveTlvs(esp_openthread_get_instance(), &dataset)")
        fixed = source.index("#if CONFIG_OPENTHREAD_AUTO_START_DATASET_FIELDS || CONFIG_OPENTHREAD_AUTO_START_DATASET_TLVS", dataset)
        fixed_null = source.index("dataset_ptr = NULL;", fixed)
        random_fallback = source.index("otDatasetCreateNewNetwork", fixed_null)
        auto_start = source.index("esp_openthread_auto_start(dataset_ptr)", random_fallback)
        settings = source.index("esp_br_settings_apply_boot();", dataset)
        ready_led = source.index("dongle_m_led_set_thread_ready(true);", auto_start)
        unlock = source.index("esp_openthread_lock_release();", ready_led)
        monitor = source.index("dongle_m_network_start_runtime_monitor())", unlock)
        self.assertLess(dataset, fixed)
        self.assertLess(fixed, fixed_null)
        self.assertLess(fixed_null, random_fallback)
        self.assertLess(random_fallback, auto_start)
        self.assertLess(settings, auto_start)
        self.assertLess(auto_start, ready_led)
        self.assertLess(ready_led, unlock)
        self.assertLess(unlock, monitor)


if __name__ == "__main__":
    unittest.main()
