import pathlib
import unittest


ROOT = pathlib.Path(__file__).parents[4]
BR_MAIN = ROOT / "examples/basic_thread_border_router/main/esp_ot_br.c"
RECOVERY = ROOT / "examples/common/thread_border_router/src/dongle_m_rcp_recovery.c"
UPDATE = ROOT / "examples/common/thread_border_router/src/dongle_m_rcp_update.c"


class Stage4StorageTests(unittest.TestCase):
    def test_startup_does_not_require_rcp_storage_by_default(self):
        source = BR_MAIN.read_text()
        self.assertIn("CONFIG_ESP_BR_DONGLE_M_RCP_RECOVERY_RUNTIME", source)
        self.assertIn("CONFIG_ESP_BR_DONGLE_M_RCP_RECOVERY && CONFIG_ESP_BR_DONGLE_M_RCP_RECOVERY_RUNTIME", source)

    def test_inactive_runtime_probes_before_staged_state(self):
        source = RECOVERY.read_text()
        self.assertIn("#if !CONFIG_ESP_BR_DONGLE_M_RCP_RECOVERY_RUNTIME", source)
        self.assertLess(source.index("dongle_m_rcp_probe_version"), source.index("load_state(&state)"))
        self.assertLess(source.index("load_state(&state)"), source.index("dongle_m_rcp_update_from_storage()"))

    def test_historical_storage_mount_and_updater_remain_available(self):
        source = UPDATE.read_text()
        self.assertIn("esp_vfs_spiffs_register", source)
        self.assertIn("esp_err_t dongle_m_rcp_update_from_storage", source)


if __name__ == "__main__":
    unittest.main()
