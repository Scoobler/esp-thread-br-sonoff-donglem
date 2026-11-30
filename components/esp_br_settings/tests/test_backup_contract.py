"""Host-side contract tests for the portable v1 backup format.

These tests intentionally use only the Python standard library so they can run in
CI without an ESP-IDF or browser runtime. Device-side mutation remains covered by
the validation logic in esp_br_settings.c and the hardware acceptance matrix.
"""

import json
import pathlib
import re
import unittest


ROOT = pathlib.Path(__file__).parents[1]
SOURCE = ROOT / "src" / "esp_br_settings.c"
CRYPTO = ROOT / "web" / "backup_crypto.js"


def validate_backup(value):
    if not isinstance(value, dict) or value.get("format") not in {"dongle-m-backup", "esp-br-backup"}:
        raise ValueError("unsupported format")
    if value.get("version") != 1:
        raise ValueError("unsupported version")
    if value["format"] == "dongle-m-backup":
        sections = value.get("sections")
        if not isinstance(sections, dict):
            raise ValueError("sections required")
        if "active_thread_dataset" in sections and not isinstance(sections["active_thread_dataset"], dict):
            raise ValueError("dataset section")
    return value


def filtered_settings(settings):
    ignored = {}
    accepted = {}
    excluded = {"radio.tx_power", "radio.cca_threshold", "tx_power", "cca_threshold"}
    known = {"trel.enabled", "thread.max_children", "log.ot_level"}
    for key, value in settings.items():
        if key in excluded:
            ignored[key] = "excluded radio parameter ignored"
        elif key not in known:
            ignored[key] = "unknown or obsolete setting ignored"
        else:
            accepted[key] = value
    return accepted, ignored


class BackupContractTests(unittest.TestCase):
    def test_permanent_fixtures_are_parseable(self):
        fixtures = pathlib.Path(__file__).parent / "fixtures"
        for path in fixtures.glob("v1-*.json"):
            value = json.loads(path.read_text())
            if path.name.endswith("unsupported.json"):
                with self.assertRaises(ValueError):
                    validate_backup(value)
            else:
                validate_backup(value)

    def test_complete_v1_and_section_only_backups_are_distinct(self):
        complete = validate_backup({
            "format": "dongle-m-backup", "version": 1,
            "sections": {
                "device": {}, "advanced_thread": {"trel.enabled": True},
                "wifi": {"included": False, "sensitive": True},
                "active_thread_dataset": {"included": True, "tlvs": "010203"},
            },
        })
        settings_only = validate_backup({
            "format": "dongle-m-backup", "version": 1,
            "sections": {"device": {}, "advanced_thread": {"trel.enabled": True}},
        })
        self.assertIn("active_thread_dataset", complete["sections"])
        self.assertNotIn("active_thread_dataset", settings_only["sections"])

    def test_legacy_import_is_accepted(self):
        self.assertEqual(validate_backup({
            "format": "esp-br-backup", "version": 1,
            "dataset": {"active": "010203"}, "settings": {},
        })["format"], "esp-br-backup")

    def test_excluded_and_unknown_settings_are_ignored(self):
        accepted, ignored = filtered_settings({
            "trel.enabled": True,
            "radio.tx_power": 20,
            "radio.cca_threshold": -80,
            "old.setting": 1,
        })
        self.assertEqual(accepted, {"trel.enabled": True})
        self.assertEqual(set(ignored), {"radio.tx_power", "radio.cca_threshold", "old.setting"})

    def test_source_has_no_writable_radio_overrides(self):
        source = SOURCE.read_text()
        table = source[source.index("static const setting_def_t s_settings[]") : source.index("#define NUM_SETTINGS")]
        self.assertNotIn('"radio.tx_power"', table)
        self.assertNotIn('"radio.cca_threshold"', table)
        self.assertIn('"tx_power"', source[source.index("static cJSON *status_radio") :])
        self.assertIn('"cca_threshold"', source[source.index("static cJSON *status_radio") :])

    def test_crypto_contract_is_bounded_and_local(self):
        source = CRYPTO.read_text()
        self.assertIn("AES-256-GCM", source)
        self.assertIn("PBKDF2-HMAC-SHA256", source)
        self.assertIn("const ITERATIONS = 600000", source)
        self.assertIn("crypto.getRandomValues", source)
        self.assertNotIn("SubtleCrypto", source)
        self.assertNotIn("fetch(", source)
        self.assertIsNotNone(re.search(r"TAG_BYTES = 16", source))

    def test_sensitive_sections_are_explicit_and_separate(self):
        value = validate_backup(json.loads((pathlib.Path(__file__).parent / "fixtures" / "v1-wifi-only.json").read_text()))
        sections = value["sections"]
        self.assertTrue(sections["wifi"]["included"])
        self.assertTrue(sections["wifi"]["sensitive"])
        self.assertFalse(sections["active_thread_dataset"]["included"])
        self.assertEqual(sections["wifi"]["ssid"], "test-network")
        self.assertEqual(sections["wifi"]["password"], "test-password")

    def test_restore_validates_before_production_writes(self):
        source = SOURCE.read_text()
        validation = source.index('update_settings(ins, filtered, true, errors, changes, false)')
        device_validation = source.index('s_device_update(device_changes, changes, errors, false)')
        advanced_apply = source.index('update_settings(ins, filtered, true, errors, changes, true)')
        wifi_write = source.index('esp_ot_wifi_config_set_ssid(wifi_ssid)')
        dataset_write = source.index('restore_dataset(ins, &tlvs, &dataset_result)')
        self.assertLess(validation, advanced_apply)
        self.assertLess(device_validation, advanced_apply)
        self.assertLess(advanced_apply, wifi_write)
        self.assertLess(wifi_write, dataset_write)
        self.assertIn('persistence_failed_rollback_attempted', source)
        self.assertIn('failed_rollback_succeeded', source)

    def test_device_and_sensitive_console_contract_is_registered(self):
        source = SOURCE.read_text()
        dongle = (ROOT.parents[1] / 'examples' / 'common' / 'thread_border_router' / 'src' /
                  'dongle_m_settings.c').read_text()
        self.assertIn('esp_br_settings_register_device_settings', source)
        self.assertIn('esp_br_settings_console_wifi', source)
        self.assertIn('esp_br_settings_console_dataset', source)
        self.assertIn('device.netmode', dongle)
        self.assertIn('dongle wifi show', dongle)
        self.assertIn('dataset show|show-sensitive', dongle)

    def test_bundled_licenses_are_complete_mit_notices(self):
        web = ROOT / 'web' / 'crypto'
        for package in ('noble-ciphers', 'noble-hashes'):
            license_text = (web / package / 'LICENSE').read_text()
            self.assertIn('The MIT License (MIT)', license_text)
            self.assertIn('Permission is hereby granted', license_text)
            self.assertIn('THE SOFTWARE IS PROVIDED', license_text)


if __name__ == "__main__":
    unittest.main()
