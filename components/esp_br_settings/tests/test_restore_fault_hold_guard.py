#!/usr/bin/env python3
"""Source contract for bounded OpenThread access during backup restore."""

from pathlib import Path
import unittest


SOURCE = Path(__file__).resolve().parents[1] / "src" / "esp_br_settings.c"


class RestoreFaultHoldGuardTest(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        source = SOURCE.read_text(encoding="utf-8")
        cls.function = source.split("static esp_err_t restore_execute(", 1)[1].split(
            "static esp_err_t restore_post_handler_impl(", 1
        )[0]

    def test_selected_dataset_probes_instance_and_lock_before_mutation(self):
        probe = self.function.index("if (valid && want_dataset)")
        unavailable_check = self.function.index("if (!ins || !esp_br_settings_openthread_lock_acquire(&ins))", probe)
        first_persistent_effect = self.function.index("old_settings = saved_advanced_settings(&snapshot_error)")
        self.assertLess(probe, unavailable_check)
        self.assertLess(unavailable_check, first_persistent_effect)
        self.assertIn('"dataset", "THREAD_UNAVAILABLE"', self.function[probe:first_persistent_effect])

    def test_restore_has_no_unbounded_openthread_lock_acquisition(self):
        self.assertNotIn("esp_openthread_lock_acquire(portMAX_DELAY)", self.function)
        self.assertIn("esp_br_settings_openthread_lock_acquire(&ins)", self.function)
        self.assertIn('"THREAD_UNAVAILABLE"', self.function)


if __name__ == "__main__":
    unittest.main()
