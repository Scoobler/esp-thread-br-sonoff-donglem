"""Host-side contract tests for the portable v1 backup format.

These tests intentionally use only the Python standard library so they can run in
CI without an ESP-IDF or browser runtime. Device-side mutation remains covered by
the validation logic in esp_br_settings.c and the hardware acceptance matrix.
"""

import json
import pathlib
import re
import unittest
from urllib.parse import urljoin, urlparse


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

    def test_defaults_only_settings_section_is_still_included(self):
        value = validate_backup({
            "format": "dongle-m-backup", "version": 1,
            "sections": {"advanced_thread": {"included": True}},
        })
        self.assertIn("advanced_thread", value["sections"])
        self.assertEqual(value["sections"]["advanced_thread"], {"included": True})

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
        self.assertNotIn("device", sections)
        self.assertTrue(sections["wifi"]["included"])
        self.assertTrue(sections["wifi"]["sensitive"])
        self.assertFalse(sections["active_thread_dataset"]["included"])
        self.assertEqual(sections["wifi"]["ssid"], "test-network")
        self.assertEqual(sections["wifi"]["password"], "test-password")

    def test_restore_validates_before_production_writes(self):
        source = SOURCE.read_text()
        dataset_source = (SOURCE.parent / "esp_br_settings_dataset.c").read_text()
        restore_start = source.index('static esp_err_t restore_execute')
        validation = source.index('update_settings(NULL, filtered, true, errors, changes, false)', restore_start)
        device_validation = source.index('s_device_restore(device_changes, warnings, false)', restore_start)
        advanced_apply = source.index('update_settings(ins, filtered, true, errors, changes, true)', restore_start)
        wifi_write = source.index('esp_ot_wifi_config_set_ssid(wifi_ssid)', restore_start)
        dataset_write = source.index('esp_br_settings_apply_dataset_locked(ins, &tlvs, &dataset_result)', restore_start)
        self.assertLess(validation, advanced_apply)
        self.assertIn('persist_settings_for_restart(filtered, true, errors, changes', source[restore_start:])
        self.assertLess(device_validation, advanced_apply)
        self.assertLess(advanced_apply, wifi_write)
        self.assertLess(wifi_write, dataset_write)
        self.assertIn('persistence_failed_rollback_succeeded', source)
        self.assertIn('persistence_failed_rollback_failed', source)
        self.assertIn('failed_rollback_succeeded', dataset_source)

    def test_http_and_usb_share_management_settings_wifi_dataset_backup_and_restore_services(self):
        source = SOURCE.read_text()
        usb = (ROOT.parents[1] / 'examples' / 'common' / 'thread_border_router' / 'src' /
               'dongle_m_usb_management.c').read_text()
        self.assertIn('esp_br_settings_management_set(request, results, errors)', source)
        self.assertIn('esp_br_settings_management_wifi_set(request, result)', source)
        self.assertIn('esp_br_settings_management_dataset_get(result)', source)
        self.assertIn('esp_br_settings_management_dataset_set(request, result)', source)
        self.assertIn('esp_br_settings_management_backup(include_device', source)
        self.assertIn('restore_execute(req, NULL, NULL, NULL)', source)
        self.assertIn('esp_br_settings_management_restore_json((const char *)s_transfer.bytes', usb)
        wifi_handler = source[source.index('static esp_err_t wifi_post_handler') :
                              source.index('/*-----------------------------------------------------------------------------------------------\n Backup and restore')]
        dataset_handler = source[source.index('static esp_err_t dataset_post_handler') :
                                 source.index('/*-----------------------------------------------------------------------------------------------\n HTTP handlers')]
        self.assertIn('secure_delete_json(request)', wifi_handler)
        self.assertIn('secure_delete_json(request)', dataset_handler)
        self.assertIn('secure_delete_json(backup)', source[source.index('static esp_err_t backup_get_handler') :
                                                            source.index('static bool backup_section_included')])

    def test_usb_bulk_transfer_is_bounded_ordered_integrity_checked_and_private(self):
        usb = (ROOT.parents[1] / 'examples' / 'common' / 'thread_border_router' / 'src' /
               'dongle_m_usb_management.c').read_text()
        self.assertIn('#define USB_BACKUP_MAX_BYTES ESP_BR_SETTINGS_RESTORE_MAX_JSON_BYTES', usb)
        self.assertIn('#define USB_BACKUP_CHUNK_BYTES 512u', usb)
        self.assertIn('offset != s_transfer.offset', usb)
        self.assertIn('sequence != s_transfer.next_sequence', usb)
        self.assertIn('dongle_usb_crc32(chunk, length) != crc', usb)
        self.assertIn('USB_TRANSFER_IDLE_TIMEOUT_MS', usb)
        self.assertIn('memset(s_transfer.bytes, 0, s_transfer.length + 1)', usb)
        self.assertNotIn('ESP_LOG', usb[usb.index('static esp_err_t handle_request'):usb.index('static esp_err_t run_release')])

    def test_fault_hold_restore_persists_advanced_settings_for_next_start_and_gates_thread_operations(self):
        source = SOURCE.read_text()
        dataset_source = (SOURCE.parent / "esp_br_settings_dataset.c").read_text()
        update = source[source.index('static bool update_settings') : source.index('/*-----------------------------------------------------------------------------------------------\n Status')]
        restore = source[source.index('static esp_err_t restore_execute') : source.index('static esp_err_t restore_post_handler')]
        self.assertIn('if (!ins && cJSON_GetArraySize(changes) > 0)', update)
        self.assertIn('"restart_required"', update)
        self.assertIn('"OpenThread is unavailable"', restore)
        self.assertIn('esp_br_settings_openthread_lock_acquire(&ins)', restore)
        self.assertIn('MANAGEMENT_OT_LOCK_TIMEOUT_MS 1000', dataset_source)
        dataset_preflight = restore.index('if (valid && want_dataset)')
        first_snapshot = restore.index('old_settings = saved_advanced_settings(&snapshot_error)')
        self.assertIn('if (!ins || !esp_br_settings_openthread_lock_acquire(&ins))', restore[dataset_preflight:first_snapshot])
        self.assertIn('"outcome", "rejected_before_mutation"', restore[dataset_preflight:first_snapshot])
        self.assertIn('if (valid && want_settings) {', restore)
        self.assertIn('esp_br_settings_management_dataset_get', dataset_source)
        usb = (ROOT.parents[1] / 'examples' / 'common' / 'thread_border_router' / 'src' /
               'dongle_m_usb_management.c').read_text()
        self.assertIn('dataset_error && strcmp(dataset_error, "THREAD_UNAVAILABLE") == 0', usb)

    def test_fault_hold_settings_set_persists_advanced_overrides_without_open_thread_lock(self):
        source = SOURCE.read_text()
        start = source.index('esp_err_t esp_br_settings_management_set(')
        end = source.index('esp_err_t esp_br_settings_management_wifi_get', start)
        function = source[start:end]
        self.assertIn('if (ins)', function)
        self.assertIn('esp_br_settings_openthread_lock_acquire(&ins)', function)
        self.assertIn('"OpenThread is unavailable"', function)
        self.assertNotIn('esp_openthread_lock_acquire(portMAX_DELAY)', function)
        self.assertIn('update_settings(ins, advanced, false, errors, result, true)', function)

    def test_shared_dataset_backup_and_console_paths_use_bounded_lock_helper(self):
        source = SOURCE.read_text()
        dataset_source = (SOURCE.parent / "esp_br_settings_dataset.c").read_text()
        backup = source[source.index('esp_err_t esp_br_settings_management_backup') :
                        source.index('esp_err_t esp_br_settings_management_set')]
        console = source[source.index('esp_err_t esp_br_settings_console_dataset') :]
        self.assertIn('dataset && esp_br_settings_openthread_lock_acquire(&ins)', backup)
        self.assertNotIn('esp_openthread_lock_acquire(portMAX_DELAY)', backup)
        self.assertIn('esp_br_settings_openthread_lock_acquire(&ins)', console)
        self.assertNotIn('esp_openthread_lock_acquire(portMAX_DELAY)', console)
        self.assertIn('esp_br_settings_openthread_lock_acquire(&instance)', dataset_source)
        self.assertNotIn('esp_openthread_lock_acquire(portMAX_DELAY)', dataset_source)

    def test_restore_defaults_and_partial_failure_rollback_are_explicit(self):
        source = SOURCE.read_text()
        selector = source[source.index('static bool backup_section_included') :
                          source.index('static bool backup_section_flags_valid')]
        self.assertIn('included ? cJSON_IsBool(included) && cJSON_IsTrue(included) : default_included', selector)
        start = source.index('static esp_err_t restore_execute')
        end = source.index('static esp_err_t restore_post_handler', start)
        restore = source[start:end]
        self.assertIn('backup_section_included(settings, true)', restore)
        self.assertIn('backup_section_included(device, true)', restore)
        self.assertIn('backup_section_included(wifi, legacy)', restore)
        self.assertIn('backup_section_included(dataset, legacy)', restore)
        self.assertIn('if (!want_settings && !want_dataset && !want_wifi && !want_device)', restore)
        self.assertIn('cJSON_AddStringToObject(result, "outcome", "rejected_before_mutation")', restore)
        self.assertIn('cJSON_AddStringToObject(errors, "restore", "validation_failed")', restore)
        self.assertIn('if (!ok && !rejected_before_mutation) {\n        bool rollback_ok = dataset_rollback_confirmed;', restore)
        self.assertIn('rollback_failed', restore)
        self.assertIn('"failed_rolled_back" : "partial_or_unknown"', restore)

    def test_saved_device_values_and_section_defaults_are_explicit(self):
        source = SOURCE.read_text()
        dongle = (ROOT.parents[1] / 'examples' / 'common' / 'thread_border_router' / 'src' /
                  'dongle_m_settings.c').read_text()
        self.assertIn('stored_netmode()', dongle[dongle.index('esp_err_t dongle_m_settings_backup'):])
        self.assertIn('cJSON_AddBoolToObject(settings, "included", true)', source)
        self.assertIn('cJSON_AddBoolToObject(device, "included", true)', source)
        self.assertIn('unknown or obsolete device setting ignored', dongle)

    def test_backup_availability_uses_nvs_metadata_without_reading_sensitive_values(self):
        source = SOURCE.read_text()
        start = source.index('esp_err_t esp_br_settings_management_backup_availability')
        end = source.index('esp_err_t esp_br_settings_management_restore_readiness', start)
        availability = source[start:end]
        self.assertIn('nvs_get_str(wifi_handle, "ssid", NULL, &ssid_length)', availability)
        self.assertIn('nvs_get_str(wifi_handle, "password", NULL, &password_length)', availability)
        self.assertNotIn('esp_ot_wifi_config_get_password', availability)
        self.assertNotIn('otDatasetGetActiveTlvs', availability)
        self.assertIn('otDatasetIsCommissioned(ins)', availability)
        self.assertIn('"supported"', availability)
        self.assertIn('"available"', availability)

    def test_restore_readiness_separates_commissioned_dataset_from_write_ready(self):
        source = SOURCE.read_text()
        start = source.index('esp_err_t esp_br_settings_management_restore_readiness')
        end = source.index('esp_err_t esp_br_settings_management_set', start)
        readiness = source[start:end]
        self.assertIn('atomic_load_explicit(&s_settings_ot_ready, memory_order_acquire)', readiness)
        self.assertIn('!settings_ot_ready ? "not_initialized" : locked ? "ready" : "lock_unavailable"', readiness)
        self.assertIn('cJSON_AddBoolToObject(result, "dataset_write_ready", locked)', readiness)
        self.assertIn('cJSON_AddBoolToObject(result, "dataset_commissioned", commissioned)', readiness)
        self.assertIn('otThreadGetDeviceRole(ins)', readiness)

    def test_device_restore_fields_are_validated_before_restore_snapshots_or_writes(self):
        source = SOURCE.read_text()
        start = source.index('static esp_err_t restore_execute')
        end = source.index('static esp_err_t restore_post_handler', start)
        restore = source[start:end]
        validation = restore.index('s_device_restore(device_changes, warnings, false)')
        first_snapshot = restore.index('old_settings = saved_advanced_settings(&snapshot_error)')
        self.assertLess(validation, first_snapshot)

    def test_hostname_backend_rejects_values_over_the_persisted_buffer_limit_before_write(self):
        dongle = (ROOT.parents[1] / 'examples' / 'common' / 'thread_border_router' / 'src' /
                  'dongle_m_settings.c').read_text()
        validator = dongle[dongle.index('static bool hostname_valid(const char *hostname)\n{') :
                           dongle.index('static esp_err_t apply_mdns_hostname', dongle.index('static bool hostname_valid(const char *hostname)\n{'))]
        update = dongle[dongle.index('static esp_err_t update_device_settings(') :
                        dongle.index('static bool hostname_valid(const char *hostname)\n{')]
        self.assertIn('length > HOSTNAME_MAX_LEN', validator)
        self.assertIn('hostname_valid(item->valuestring)', update)
        self.assertLess(update.index('hostname_valid(item->valuestring)'), update.index('store_hostname('))

    def test_serial_parser_uses_authoritative_setting_type(self):
        source = SOURCE.read_text()
        start = source.index('esp_err_t esp_br_settings_console_set')
        end = source.index('esp_err_t esp_br_settings_console_reset', start)
        parser = source[start:end]
        self.assertIn('const setting_def_t *def = &s_settings[index]', parser)
        self.assertIn('strtol(value, &end, 10)', parser)
        self.assertNotIn('value[0] == \'-\'', parser)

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

    def test_dataset_ui_and_restore_are_section_only(self):
        html = (ROOT / 'web' / 'settings.html').read_text()
        self.assertIn("fetch('/br/dataset?include=tlvs'", html)
        self.assertIn('id="restoreDataset"', html)
        self.assertNotIn('data-restore-key', html)
        self.assertNotIn('restoreSettingList', html)
        self.assertIn('modalResolver', html)
        self.assertNotRegex(html, r'\b(?:alert|confirm|prompt)\s*\(')

    def test_network_interface_snapshot_uses_tcpip_context_and_nano_safe_names(self):
        source = SOURCE.read_text()
        start = source.index('static esp_err_t network_interfaces_to_json_tcpip')
        end = source.index('static esp_err_t counters_reset_handler', start)
        snapshot = source[start:end]
        self.assertIn('esp_netif_tcpip_exec(network_interfaces_to_json_tcpip, &snapshot)', snapshot)
        self.assertIn('"%c%c%u", netif->name[0], netif->name[1], (unsigned int)netif->num', snapshot)
        self.assertNotIn('PRIu8', snapshot)
        self.assertLess(snapshot.index('esp_netif_tcpip_exec'), snapshot.index('return send_json'))

    def test_browser_crypto_import_urls_map_to_extension_assets_before_spiffs(self):
        source = SOURCE.read_text()
        entry = CRYPTO.read_text()
        self.assertIn("from '../crypto/noble-ciphers/aes.js'", entry)
        self.assertIn("from '../crypto/noble-hashes/pbkdf2.js'", entry)
        self.assertIn("from '../crypto/noble-hashes/sha2.js'", entry)

        asset_block = source[source.index('static const web_asset_t s_web_assets[]'):
                             source.index('static esp_err_t web_asset_handler')]
        served = set(re.findall(r'\{"([^"]+)",', asset_block))
        pending = [("/br/backup-crypto.js", entry)]
        resolved = set()
        while pending:
            module_url, module_source = pending.pop()
            if module_url in resolved:
                continue
            resolved.add(module_url)
            self.assertIn(module_url, served)
            for specifier in re.findall(r'^import\s+(?:[^\'\";]+?\s+from\s+)?[\'\"]([^\'\"]+)[\'\"]', module_source, re.MULTILINE):
                dependency = urlparse(urljoin('http://dongle' + module_url, specifier)).path
                self.assertTrue(dependency.startswith('/crypto/'))
                pending.append((dependency, (ROOT / 'web' / dependency.lstrip('/')).read_text()))
        self.assertEqual(len(resolved), 10)
        handler_block = source[source.index('static const httpd_uri_t s_uri_handlers[]'):
                               source.index('static esp_err_t register_uri_handlers')]
        self.assertIn('{.uri = "/crypto/*", .method = HTTP_GET, .handler = web_asset_handler}', handler_block)
        web_server = (ROOT.parents[1] / 'components' / 'esp_ot_br_server' / 'src' / 'esp_br_web.c').read_text()
        self.assertLess(web_server.index('s_web_extensions[i].register_fn'),
                        web_server.index('httpd_register_uri_handler(s_server.handle, &default_uris_get)'))

    def test_export_ui_has_all_sections_defaulted_and_recoverable_state(self):
        html = (ROOT / 'web' / 'settings.html').read_text()
        for section in ('exportDevice', 'exportSettings', 'exportWifi', 'exportDataset'):
            self.assertRegex(html, rf'id="{section}" checked')
        self.assertIn('function finishBackupAttempt(message)', html)
        self.assertIn("finishBackupAttempt('');", html)
        self.assertIn("finishBackupAttempt('Backup created.');", html)
        self.assertIn('function toggleExportPasswords(button)', html)
        self.assertIn('confirmation.type = reveal ? \'text\' : \'password\';', html)

    def test_bundled_licenses_are_complete_mit_notices(self):
        web = ROOT / 'web' / 'crypto'
        for package in ('noble-ciphers', 'noble-hashes'):
            license_text = (web / package / 'LICENSE').read_text()
            self.assertIn('The MIT License (MIT)', license_text)
            self.assertIn('Permission is hereby granted', license_text)
            self.assertIn('THE SOFTWARE IS PROVIDED', license_text)


if __name__ == "__main__":
    unittest.main()
