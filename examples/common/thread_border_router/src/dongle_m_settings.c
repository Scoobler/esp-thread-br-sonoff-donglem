/* SPDX-License-Identifier: CC0-1.0 */

#include "dongle_m_settings.h"

#include "sdkconfig.h"

#if CONFIG_ESP_BR_BOARD_SONOFF_DONGLE

#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "esp_console.h"
#include "cJSON.h"
#include "esp_log.h"
#include "esp_system.h"
#include "driver/uart.h"
#include "mdns.h"
#include "nvs.h"
#include "dongle_m_embedded_rcp.h"
#include "dongle_m_rcp_manager.h"
#include "dongle_m_rcp_manager_nvs.h"
#include "dongle_m_rcp_probe.h"
#include "dongle_m_usb_management.h"
#if CONFIG_ESP_BR_DONGLE_M_RCP_FAULT_INJECTION
#include "dongle_m_rcp_fault_injection.h"
#endif
#if CONFIG_ESP_BR_SETTINGS
#include "esp_br_settings.h"
#endif

#define TAG "dongle_m_settings"
#define NVS_NAMESPACE "br"
#define NVS_NETMODE "net_mode"
#define NVS_HOSTNAME "hostname"
#define DEFAULT_HOSTNAME "esp-ot-br"
#define HOSTNAME_MAX_LEN 32

static const char *const k_netmode_names[] = {"auto", "ethernet", "wifi"};

static dongle_m_netmode_t s_netmode;
static char s_hostname[HOSTNAME_MAX_LEN + 1];
static bool s_custom_hostname;
static bool s_cached_rcp_valid;
static bool s_rcp_fault_hold;
static dongle_m_rcp_observation_t s_cached_rcp;

#if CONFIG_ESP_BR_BOARD_SONOFF_DONGLE_M
static const dongle_m_rcp_manager_nvs_t s_rcp_transaction_storage = {
    .namespace_name = "dongle_m_rcp",
    .record_key = "transaction_v2",
    .legacy_schema_key = "schema",
};
#endif

static dongle_m_netmode_t default_netmode(void)
{
#if CONFIG_ESP_BR_DONGLE_M_NETMODE_DEFAULT_ETHERNET
    return DONGLE_M_NETMODE_ETHERNET;
#elif CONFIG_ESP_BR_DONGLE_M_NETMODE_DEFAULT_WIFI
    return DONGLE_M_NETMODE_WIFI;
#else
    return DONGLE_M_NETMODE_AUTO;
#endif
}

static bool hostname_valid(const char *hostname);
#if CONFIG_ESP_BR_SETTINGS
esp_err_t dongle_m_settings_snapshot(cJSON *section);
#endif

static esp_err_t stored_netmode_read(dongle_m_netmode_t *mode, bool *configured)
{
    if (!mode || !configured) return ESP_ERR_INVALID_ARG;
#if !CONFIG_ESP_BR_BOARD_HAS_ETHERNET
    *mode = DONGLE_M_NETMODE_WIFI;
    *configured = false;
    return ESP_OK;
#else
    nvs_handle_t handle;
    esp_err_t err = nvs_open(NVS_NAMESPACE, NVS_READONLY, &handle);
    if (err == ESP_ERR_NVS_NOT_FOUND) {
        *mode = default_netmode();
        *configured = false;
        return ESP_OK;
    }
    if (err != ESP_OK) return err;
    uint8_t value = UINT8_MAX;
    err = nvs_get_u8(handle, NVS_NETMODE, &value);
    nvs_close(handle);
    if (err == ESP_ERR_NVS_NOT_FOUND) {
        *mode = default_netmode();
        *configured = false;
        return ESP_OK;
    }
    if (err != ESP_OK) return err;
    if (value > DONGLE_M_NETMODE_WIFI) return ESP_ERR_INVALID_STATE;
    *mode = (dongle_m_netmode_t)value;
    *configured = true;
    return ESP_OK;
#endif
}

static dongle_m_netmode_t stored_netmode(void)
{
    dongle_m_netmode_t mode = default_netmode();
    bool configured = false;
    (void)stored_netmode_read(&mode, &configured);
    return mode;
}

static esp_err_t stored_hostname_read(char *hostname, size_t length, bool *configured)
{
    if (!hostname || length == 0 || !configured) return ESP_ERR_INVALID_ARG;
    *configured = false;
    hostname[0] = '\0';
    nvs_handle_t handle;
    esp_err_t err = nvs_open(NVS_NAMESPACE, NVS_READONLY, &handle);
    if (err == ESP_ERR_NVS_NOT_FOUND) return ESP_OK;
    if (err != ESP_OK) return err;
    err = nvs_get_str(handle, NVS_HOSTNAME, hostname, &length);
    nvs_close(handle);
    if (err == ESP_ERR_NVS_NOT_FOUND) return ESP_OK;
    if (err != ESP_OK) return err;
    if (!hostname_valid(hostname)) return ESP_ERR_INVALID_STATE;
    *configured = true;
    return ESP_OK;
}

static bool stored_hostname(char *hostname, size_t length)
{
    bool configured = false;
    if (stored_hostname_read(hostname, length, &configured) != ESP_OK) {
        if (hostname && length) hostname[0] = '\0';
    }
    return configured;
}

static esp_err_t store_netmode(dongle_m_netmode_t mode)
{
    nvs_handle_t handle;
    esp_err_t err = nvs_open(NVS_NAMESPACE, NVS_READWRITE, &handle);
    if (err == ESP_OK) {
        err = nvs_set_u8(handle, NVS_NETMODE, (uint8_t)mode);
        err = err == ESP_OK ? nvs_commit(handle) : err;
        nvs_close(handle);
    }
    return err;
}

static esp_err_t reset_netmode(void)
{
    nvs_handle_t handle;
    esp_err_t err = nvs_open(NVS_NAMESPACE, NVS_READWRITE, &handle);
    if (err == ESP_OK) {
        err = nvs_erase_key(handle, NVS_NETMODE);
        err = err == ESP_ERR_NVS_NOT_FOUND ? ESP_OK : err;
        err = err == ESP_OK ? nvs_commit(handle) : err;
        nvs_close(handle);
    }
    return err;
}

static esp_err_t store_hostname(const char *hostname)
{
    /* NULL removes the stored hostname, so the Kconfig default applies again. */
    nvs_handle_t handle;
    esp_err_t err = nvs_open(NVS_NAMESPACE, NVS_READWRITE, &handle);
    if (err == ESP_OK) {
        err = hostname ? nvs_set_str(handle, NVS_HOSTNAME, hostname) : nvs_erase_key(handle, NVS_HOSTNAME);
        err = err == ESP_ERR_NVS_NOT_FOUND ? ESP_OK : err;
        err = err == ESP_OK ? nvs_commit(handle) : err;
        nvs_close(handle);
    }
    return err;
}

static esp_err_t apply_mdns_hostname(const char *hostname);

static void add_device_setting(cJSON *array, const char *key, const char *label, const char *description,
                               const char *type, cJSON *value, cJSON *configured, cJSON *default_value,
                               bool requires_restart, cJSON *options)
{
    cJSON *item = cJSON_CreateObject();
    cJSON_AddStringToObject(item, "key", key);
    cJSON_AddStringToObject(item, "group", "Device");
    cJSON_AddStringToObject(item, "label", label);
    cJSON_AddStringToObject(item, "description", description);
    cJSON_AddStringToObject(item, "type", type);
    cJSON_AddBoolToObject(item, "requires_restart", requires_restart);
    if (options) cJSON_AddItemToObject(item, "options", options);
    cJSON_AddItemToObject(item, "value", value);
    cJSON_AddItemToObject(item, "configured", configured);
    cJSON_AddItemToObject(item, "default", default_value);
    cJSON_AddNullToObject(item, "apply_error");
    cJSON_AddItemToArray(array, item);
}

static esp_err_t describe_device_settings(cJSON *array)
{
    char stored[HOSTNAME_MAX_LEN + 1] = {0};
    bool custom = stored_hostname(stored, sizeof(stored));
    dongle_m_netmode_t mode = stored_netmode();
    cJSON *options = cJSON_CreateArray();
    for (size_t i = 0; i < sizeof(k_netmode_names) / sizeof(k_netmode_names[0]); i++) {
        cJSON_AddItemToArray(options, cJSON_CreateString(k_netmode_names[i]));
    }
    add_device_setting(array, "device.netmode", "Backbone", "Backbone interface selected after reboot.", "enum",
                       cJSON_CreateString(k_netmode_names[s_netmode]), cJSON_CreateString(k_netmode_names[mode]),
                       cJSON_CreateString(k_netmode_names[default_netmode()]), true, options);
    cJSON *hostname_value = cJSON_CreateString(s_hostname);
    cJSON *hostname_configured = custom ? cJSON_CreateString(s_hostname) : cJSON_CreateNull();
    cJSON *hostname_default = cJSON_CreateString(CONFIG_ESP_BR_DONGLE_M_HOSTNAME);
    add_device_setting(array, "device.hostname", "Hostname", "Single-label mDNS and DHCP hostname.", "string",
                       hostname_value, hostname_configured, hostname_default, true, NULL);
    return ESP_OK;
}

#define NETMODE_HINT "use auto, ethernet or wifi"
#define HOSTNAME_HINT "use a single name (1-32 lowercase letters, digits or '-', no dots, not starting or ending " \
                      "with '-'); the domain is added by your DHCP/DNS server"

static esp_err_t update_device_settings(const cJSON *changes, cJSON *results, cJSON *errors, bool apply)
{
    if (!cJSON_IsObject(changes)) return ESP_ERR_INVALID_ARG;
    dongle_m_netmode_t old_mode = stored_netmode();
    dongle_m_netmode_t new_mode = old_mode;
    char old_hostname[HOSTNAME_MAX_LEN + 1] = {0};
    bool old_custom = stored_hostname(old_hostname, sizeof(old_hostname));
    char new_hostname[HOSTNAME_MAX_LEN + 1] = {0};
    if (old_custom) snprintf(new_hostname, sizeof(new_hostname), "%s", old_hostname);
    bool mode_changed = false, hostname_changed = false, valid = true;
    const cJSON *item;
    cJSON_ArrayForEach(item, changes) {
        if (strcmp(item->string, "netmode") == 0) {
            if (cJSON_IsNull(item)) { new_mode = default_netmode(); mode_changed = true; }
            else if (cJSON_IsString(item)) {
                bool found = false;
                for (dongle_m_netmode_t mode = DONGLE_M_NETMODE_AUTO; mode <= DONGLE_M_NETMODE_WIFI; mode++) {
                    if (strcmp(item->valuestring, k_netmode_names[mode]) == 0) { new_mode = mode; found = true; break; }
                }
                if (found) mode_changed = true;
                else { cJSON_AddStringToObject(errors, "device.netmode", NETMODE_HINT); valid = false; }
            } else { cJSON_AddStringToObject(errors, "device.netmode", NETMODE_HINT); valid = false; }
        } else if (strcmp(item->string, "hostname") == 0) {
            if (cJSON_IsNull(item)) { new_hostname[0] = '\0'; hostname_changed = true; }
            else if (cJSON_IsString(item) && hostname_valid(item->valuestring)) {
                snprintf(new_hostname, sizeof(new_hostname), "%s", item->valuestring); hostname_changed = true;
            } else { cJSON_AddStringToObject(errors, "device.hostname", HOSTNAME_HINT); valid = false; }
        } else {
            cJSON_AddStringToObject(errors, item->string, "unknown or obsolete device setting"); valid = false;
        }
    }
    if (!valid) return ESP_ERR_INVALID_ARG;
    if (!apply) return ESP_OK;
    esp_err_t err = ESP_OK;
    if (mode_changed) err = store_netmode(new_mode);
    if (err == ESP_OK && hostname_changed) err = store_hostname(new_hostname[0] ? new_hostname : NULL);
    if (err != ESP_OK) {
        if (mode_changed) store_netmode(old_mode);
        if (hostname_changed) store_hostname(old_custom ? old_hostname : NULL);
        cJSON_AddStringToObject(errors, "device", "persistence failed; rollback attempted");
        return err;
    }
    if (hostname_changed) {
        snprintf(s_hostname, sizeof(s_hostname), "%s", new_hostname[0] ? new_hostname : CONFIG_ESP_BR_DONGLE_M_HOSTNAME);
        s_custom_hostname = new_hostname[0] != '\0';
        apply_mdns_hostname(s_hostname);
    }
    if (mode_changed) cJSON_AddStringToObject(results, "device.netmode", "restart_required");
    if (hostname_changed) cJSON_AddStringToObject(results, "device.hostname", "restart_required");
    return ESP_OK;
}

static bool hostname_valid(const char *hostname)
{
    /* A single DNS label that also fits ESP-IDF's DHCP hostname limit. */
    size_t length = strlen(hostname);
    if (length == 0 || length > HOSTNAME_MAX_LEN || hostname[0] == '-' || hostname[length - 1] == '-') {
        return false;
    }
    for (size_t i = 0; i < length; i++) {
        char c = hostname[i];
        if (!((c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '-')) {
            return false;
        }
    }
    return true;
}

static esp_err_t apply_mdns_hostname(const char *hostname)
{
    char current[MDNS_NAME_BUF_LEN] = {0};
    if (mdns_hostname_get(current) == ESP_OK && strcmp(current, hostname) == 0) {
        return ESP_OK;
    }
    esp_err_t err = mdns_hostname_set(hostname);
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "Failed to set mDNS hostname %s: %s", hostname, esp_err_to_name(err));
    }
    return err;
}

static void print_settings(void)
{
    char hostname[HOSTNAME_MAX_LEN + 1] = {0};
    dongle_m_netmode_t stored = stored_netmode();
    bool custom = stored_hostname(hostname, sizeof(hostname));

    printf("netmode:  %s%s\n", k_netmode_names[stored],
           stored != s_netmode ? " (applies after reboot)" : "");
    printf("hostname: %s%s\n", custom ? hostname : CONFIG_ESP_BR_DONGLE_M_HOSTNAME, custom ? "" : " (default)");
}

static void print_usage(void)
{
    printf("Usage:\n"
           "  dongle get [key]\n"
           "  dongle set <key> <value>\n"
           "  dongle reset <key>\n"
           "  dongle show\n"
           "  dongle netmode auto|ethernet|wifi|--default\n"
           "  dongle hostname <name>|--default\n"
           "  dongle wifi show|set <ssid> <password>|clear\n"
           "  dongle dataset show|show-sensitive|set <tlvs-hex>\n"
           "  dongle rcp-status\n"
           "  dongle update-rcp\n"
           "  dongle rcp-clear\n"
           "  dongle reboot\n");
}

static esp_err_t probe_detected_rcp(dongle_m_rcp_observation_t *observation)
{
    *observation = s_cached_rcp;
    if (s_cached_rcp_valid) {
        return ESP_OK;
    }
    if (uart_is_driver_installed(CONFIG_ESP_BR_RCP_UART_PORT)) {
        return ESP_ERR_INVALID_STATE;
    }
    return dongle_m_rcp_probe_version(&observation->baud, observation->version, sizeof(observation->version));
}

static void print_detected_rcp_status(esp_err_t probe_error, const dongle_m_rcp_observation_t *observation)
{
    if (probe_error == ESP_OK) {
        printf("detected RCP: working, %s at %u baud (%s)\n", observation->version, (unsigned)observation->baud,
               s_cached_rcp_valid ? "cached verified identity" : "probed");
    } else if (probe_error == ESP_ERR_INVALID_STATE) {
        printf("detected RCP: unavailable (UART%d is owned by OpenThread; no probe attempted)\n",
               CONFIG_ESP_BR_RCP_UART_PORT);
    } else {
        printf("detected RCP: unavailable (%s)\n", esp_err_to_name(probe_error));
    }
}

#if CONFIG_ESP_BR_BOARD_SONOFF_DONGLE_M
static const char *rcp_phase_name(uint8_t phase)
{
    static const char *const names[] = {"none", "pending", "attempted", "transfer-complete",
                                        "verification-pending", "complete", "exhausted"};
    return phase < sizeof(names) / sizeof(names[0]) ? names[phase] : "invalid";
}

bool dongle_m_settings_rcp_update_active(void)
{
    return dongle_m_rcp_manager_is_active();
}

#if !CONFIG_ESP_BR_DONGLE_M_RCP_FAULT_INJECTION
static esp_err_t console_validate_embedded_bundle(void *context, char sha256[65])
{
    (void)context;
    const dongle_m_embedded_rcp_t *bundle = dongle_m_embedded_rcp_get();
    if (bundle == NULL || bundle->sha256 == NULL) return ESP_ERR_NOT_FOUND;
    esp_err_t error = dongle_m_embedded_rcp_validate();
    if (error == ESP_OK) memcpy(sha256, bundle->sha256, 65);
    return error;
}
#endif

esp_err_t dongle_m_settings_request_rcp_update(void)
{
#if CONFIG_ESP_BR_DONGLE_M_RCP_FAULT_INJECTION
    return ESP_ERR_NOT_SUPPORTED;
#else
    const dongle_m_rcp_manager_ops_t request_ops = {
        .context = (void *)&s_rcp_transaction_storage,
        .save = dongle_m_rcp_manager_nvs_save,
        .validate_bundle = console_validate_embedded_bundle,
    };
    return dongle_m_rcp_manager_request_install(&request_ops);
#endif
}

static int cmd_rcp_status(void)
{
    const dongle_m_embedded_rcp_t *bundle = dongle_m_embedded_rcp_get();
    dongle_m_rcp_transaction_t transaction;
    dongle_m_rcp_observation_t observation;
    esp_err_t bundle_error = bundle == NULL ? ESP_ERR_NOT_FOUND : dongle_m_embedded_rcp_validate();
    esp_err_t transaction_error = dongle_m_rcp_manager_nvs_load((void *)&s_rcp_transaction_storage, &transaction);
    esp_err_t probe_error = probe_detected_rcp(&observation);

    if (bundle != NULL) {
        printf("bundled RCP: %s, %u bytes, SHA-256 %s, runtime/bootloader baud %u/%u (%s)\n",
               bundle->spinel_version, (unsigned)bundle->length, bundle->sha256,
               (unsigned)bundle->runtime_baud, (unsigned)bundle->bootloader_baud,
               bundle_error == ESP_OK ? "integrity verified" : esp_err_to_name(bundle_error));
    } else {
        printf("bundled RCP: unavailable (%s)\n", esp_err_to_name(bundle_error));
    }
    print_detected_rcp_status(probe_error, &observation);
    if (transaction_error == ESP_OK) {
        printf("embedded transaction: %s, request=%s, attempts=%u, last-error=%u\n",
               rcp_phase_name(transaction.phase), transaction.request == DONGLE_M_RCP_REQUEST_EXPLICIT ? "explicit" : "automatic",
               transaction.attempts, (unsigned)transaction.last_error);
    } else if (transaction_error == ESP_ERR_NOT_FOUND) {
        printf("embedded transaction: none\n");
    } else {
        printf("embedded transaction: unavailable (%s)\n", esp_err_to_name(transaction_error));
    }
    return 0;
}

static int cmd_update_rcp(void)
{
#if CONFIG_ESP_BR_DONGLE_M_RCP_FAULT_INJECTION
    printf("Fault-injection build requires 'dongle-rcp-fi recover'; direct update is denied.\n");
    return 1;
#else
    esp_err_t error = dongle_m_settings_request_rcp_update();
    if (error != ESP_OK) {
        printf("Embedded RCP request was not recorded: %s\n", esp_err_to_name(error));
        return 1;
    }
    printf("Embedded RCP request is persisted; restarting into the controlled update path.\n");
    esp_restart();
    return 0;
#endif
}

static int cmd_rcp_clear(void)
{
    esp_err_t error = dongle_m_rcp_manager_nvs_clear((void *)&s_rcp_transaction_storage);
    if (error != ESP_OK) {
        printf("Embedded RCP request was not cleared: %s\n", esp_err_to_name(error));
        return 1;
    }
    printf("Embedded RCP transaction cleared; unrelated settings were preserved.\n");
    return 0;
}
#else
bool dongle_m_settings_rcp_update_active(void)
{
    return false;
}

esp_err_t dongle_m_settings_request_rcp_update(void)
{
    return ESP_ERR_NOT_SUPPORTED;
}

static int cmd_rcp_status(void)
{
    dongle_m_rcp_observation_t observation;
    esp_err_t probe_error = probe_detected_rcp(&observation);

    printf("bundled RCP: not supported on this board\n");
    print_detected_rcp_status(probe_error, &observation);
    return 0;
}

static int cmd_update_rcp(void)
{
    printf("Embedded RCP update is not supported on this board.\n");
    return 1;
}

static int cmd_rcp_clear(void)
{
    printf("Embedded RCP update is not supported on this board.\n");
    return 1;
}
#endif

static int cmd_generic_setting(const char *operation, const char *key, const char *value)
{
#if CONFIG_ESP_BR_SETTINGS
    esp_err_t err;
    if (strcmp(operation, "get") == 0) {
        err = esp_br_settings_console_show(key);
    } else if (strcmp(operation, "set") == 0) {
        err = esp_br_settings_console_set(key, value);
    } else {
        err = esp_br_settings_console_reset(key);
    }
    if (err != ESP_OK) {
        printf("%s failed: %s\n", operation, esp_err_to_name(err));
        return 1;
    }
    return 0;
#else
    (void)operation;
    (void)key;
    (void)value;
    printf("Generic border-router settings are not enabled in this build\n");
    return 1;
#endif
}

static int cmd_netmode(const char *value)
{
    if (strcmp(value, "--default") == 0) {
        esp_err_t err = reset_netmode();
        if (err != ESP_OK) {
            printf("Failed to reset the network mode: %s\n", esp_err_to_name(err));
            return 1;
        }
        printf("Network mode reset to the compiled default (%s); run 'dongle reboot' to apply\n",
               k_netmode_names[default_netmode()]);
        return 0;
    }
    for (dongle_m_netmode_t mode = DONGLE_M_NETMODE_AUTO; mode <= DONGLE_M_NETMODE_WIFI; mode++) {
        if (strcmp(value, k_netmode_names[mode]) == 0) {
            esp_err_t err = store_netmode(mode);
            if (err != ESP_OK) {
                printf("Failed to store the network mode: %s\n", esp_err_to_name(err));
                return 1;
            }
            printf("Network mode set to %s; run 'dongle reboot' to apply\n", k_netmode_names[mode]);
            return 0;
        }
    }
    print_usage();
    return 1;
}

static int cmd_hostname(const char *value)
{
    bool reset = strcmp(value, "--default") == 0;
    if (!reset && !hostname_valid(value)) {
        printf("Invalid hostname: use 1-%d lowercase letters, digits or '-', not starting or ending with '-'\n",
               HOSTNAME_MAX_LEN);
        return 1;
    }
    esp_err_t err = store_hostname(reset ? NULL : value);
    if (err != ESP_OK) {
        printf("Failed to store the hostname: %s\n", esp_err_to_name(err));
        return 1;
    }
    err = apply_mdns_hostname(reset ? CONFIG_ESP_BR_DONGLE_M_HOSTNAME : value);
    if (err != ESP_OK) {
        printf("Hostname stored, but mDNS application failed: %s; retry after 'dongle reboot'\n", esp_err_to_name(err));
        return 1;
    }
    printf("Hostname set to %s; the mDNS name changes now, the DHCP hostname after 'dongle reboot'\n",
           reset ? CONFIG_ESP_BR_DONGLE_M_HOSTNAME : value);
    return 0;
}

static int cmd_wifi(int argc, char **argv)
{
#if CONFIG_ESP_BR_SETTINGS
    esp_err_t err;
    if (argc == 3 && strcmp(argv[2], "show") == 0) err = esp_br_settings_console_wifi("show", NULL, NULL);
    else if (argc == 3 && strcmp(argv[2], "clear") == 0) err = esp_br_settings_console_wifi("clear", NULL, NULL);
    else if (argc == 5 && strcmp(argv[2], "set") == 0) err = esp_br_settings_console_wifi("set", argv[3], argv[4]);
    else { print_usage(); return 1; }
    return err == ESP_OK ? 0 : 1;
#else
    (void)argc; (void)argv; return 1;
#endif
}

static int cmd_dataset(int argc, char **argv)
{
#if CONFIG_ESP_BR_SETTINGS
    esp_err_t err;
    if (argc == 3 && (strcmp(argv[2], "show") == 0 || strcmp(argv[2], "show-sensitive") == 0))
        err = esp_br_settings_console_dataset(argv[2], NULL);
    else if (argc == 4 && strcmp(argv[2], "set") == 0) err = esp_br_settings_console_dataset("set", argv[3]);
    else { print_usage(); return 1; }
    return err == ESP_OK ? 0 : 1;
#else
    (void)argc; (void)argv; return 1;
#endif
}

static int cmd_dongle_impl(int argc, char **argv)
{
    if (argc == 1 || (argc == 2 && strcmp(argv[1], "show") == 0)) {
        print_settings();
        return 0;
    }
    if (argc == 3 && strcmp(argv[1], "netmode") == 0) {
        return cmd_netmode(argv[2]);
    }
    if (argc == 3 && strcmp(argv[1], "hostname") == 0) {
        return cmd_hostname(argv[2]);
    }
    if (dongle_m_settings_rcp_update_active() && argc == 2 &&
        (strcmp(argv[1], "reboot") == 0 || strcmp(argv[1], "update-rcp") == 0)) {
        printf("Radio programming or verification is active; restart/update was refused.\n");
        return 1;
    }
    if (strcmp(argv[1], "wifi") == 0) return cmd_wifi(argc, argv);
    if (strcmp(argv[1], "dataset") == 0) return cmd_dataset(argc, argv);
    if (argc == 2 && strcmp(argv[1], "rcp-status") == 0) return cmd_rcp_status();
    if (argc == 2 && strcmp(argv[1], "update-rcp") == 0) return cmd_update_rcp();
    if (argc == 2 && strcmp(argv[1], "rcp-clear") == 0) return cmd_rcp_clear();
    if (argc == 2 && strcmp(argv[1], "usb-management") == 0) {
        return dongle_m_usb_management_command() == ESP_OK ? 0 : 1;
    }
    if (strcmp(argv[1], "get") == 0 && (argc == 2 || argc == 3)) {
        return cmd_generic_setting("get", argc == 3 ? argv[2] : NULL, NULL);
    }
    if (argc == 4 && strcmp(argv[1], "set") == 0) {
        return cmd_generic_setting("set", argv[2], argv[3]);
    }
    if (argc == 3 && strcmp(argv[1], "reset") == 0) {
        return cmd_generic_setting("reset", argv[2], NULL);
    }
    if (argc == 2 && strcmp(argv[1], "reboot") == 0) {
        esp_restart();
    }
    print_usage();
    return 1;
}


static bool dongle_command_read_only(int argc, char **argv)
{
    if (argc == 1 || (argc == 2 && strcmp(argv[1], "show") == 0)) return true;
    if (argc == 2 && (strcmp(argv[1], "rcp-status") == 0 || strcmp(argv[1], "get") == 0)) return true;
    if (argc == 3 && strcmp(argv[1], "get") == 0) return true;
    if (argc == 3 && strcmp(argv[1], "wifi") == 0 && strcmp(argv[2], "show") == 0) return true;
    if (argc == 3 && strcmp(argv[1], "dataset") == 0 &&
        (strcmp(argv[2], "show") == 0 || strcmp(argv[2], "show-sensitive") == 0)) return true;
    return false;
}

static int cmd_dongle(int argc, char **argv)
{
    if (dongle_command_read_only(argc, argv)) return cmd_dongle_impl(argc, argv);
    if (!dongle_m_rcp_manager_mutation_begin()) {
        printf("Radio programming or verification is active; mutation was refused.\n");
        return 1;
    }
    int result = cmd_dongle_impl(argc, argv);
    dongle_m_rcp_manager_mutation_end();
    return result;
}

static int cmd_guarded_restart(int argc, char **argv)
{
    (void)argc;
    (void)argv;
    if (!dongle_m_rcp_manager_mutation_begin()) {
        printf("Radio programming or verification is active; restart was refused.\n");
        return 1;
    }
    dongle_m_rcp_manager_mutation_end();
    esp_restart();
    return 0;
}

void dongle_m_settings_init(void)
{
    s_netmode = stored_netmode();
    s_custom_hostname = stored_hostname(s_hostname, sizeof(s_hostname));
    if (!s_custom_hostname) {
        snprintf(s_hostname, sizeof(s_hostname), "%s", CONFIG_ESP_BR_DONGLE_M_HOSTNAME);
        s_custom_hostname = strcmp(s_hostname, DEFAULT_HOSTNAME) != 0;
    }
    /* esp_ot_br.c sets the upstream default before the board code runs. */
    apply_mdns_hostname(s_hostname);
    ESP_LOGI(TAG, "Network mode: %s, hostname: %s", k_netmode_names[s_netmode], s_hostname);

    /* Registered before backbone selection so the mode can be changed while Ethernet-only waits for a cable. */
    const esp_console_cmd_t command = {
        .command = "dongle",
        .help = "Show or change Dongle-M settings: "
                "dongle [show | get [key] | set <key> <value> | reset <key> | "
                "netmode auto|ethernet|wifi|--default | hostname <name>|--default | "
                "wifi show|set <ssid> <password>|clear | dataset show|show-sensitive|set <tlvs-hex> | "
                "rcp-status | update-rcp | rcp-clear | usb-management | reboot]",
        .func = &cmd_dongle,
    };
    esp_err_t err = esp_console_cmd_register(&command);
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "Failed to register the dongle console command: %s", esp_err_to_name(err));
    }
    const esp_console_cmd_t restart_command = {
        .command = "restart", .help = "Restart the ESP32", .func = &cmd_guarded_restart,
    };
    err = esp_console_cmd_register(&restart_command);
    if (err != ESP_OK) ESP_LOGW(TAG, "Failed to register the guarded restart command: %s", esp_err_to_name(err));
#if CONFIG_ESP_BR_SETTINGS
    err = esp_br_settings_register_device_handlers(dongle_m_settings_backup, dongle_m_settings_restore);
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "Failed to register device backup handlers: %s", esp_err_to_name(err));
    }
    err = esp_br_settings_register_device_snapshot(dongle_m_settings_snapshot);
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "Failed to register device restore snapshot: %s", esp_err_to_name(err));
    }
    err = esp_br_settings_register_device_settings(describe_device_settings, update_device_settings);
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "Failed to register unified device settings: %s", esp_err_to_name(err));
    }
#endif
}

dongle_m_netmode_t dongle_m_settings_netmode(void)
{
    return s_netmode;
}

void dongle_m_settings_apply_dhcp_hostname(esp_netif_t *netif)
{
    if (!netif || !s_custom_hostname) {
        return;
    }
    esp_err_t err = esp_netif_set_hostname(netif, s_hostname);
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "Failed to set DHCP hostname %s: %s", s_hostname, esp_err_to_name(err));
    }
}

esp_err_t dongle_m_settings_backup(cJSON *section)
{
#if CONFIG_ESP_BR_SETTINGS
    if (!section) {
        return ESP_ERR_INVALID_ARG;
    }
    dongle_m_netmode_t mode;
    bool mode_configured = false, custom_hostname = false;
    char saved_hostname[HOSTNAME_MAX_LEN + 1] = {0};
    esp_err_t err = stored_netmode_read(&mode, &mode_configured);
    if (err == ESP_OK) err = stored_hostname_read(saved_hostname, sizeof(saved_hostname), &custom_hostname);
    if (err != ESP_OK) return err;
    bool ok = cJSON_AddStringToObject(section, "netmode", k_netmode_names[mode]) != NULL &&
              cJSON_AddStringToObject(section, "hostname",
                                      custom_hostname ? saved_hostname : CONFIG_ESP_BR_DONGLE_M_HOSTNAME) != NULL;
    return ok ? ESP_OK : ESP_ERR_NO_MEM;
#else
    (void)section;
    return ESP_ERR_NOT_SUPPORTED;
#endif
}

esp_err_t dongle_m_settings_snapshot(cJSON *section)
{
#if CONFIG_ESP_BR_SETTINGS
    if (!section) return ESP_ERR_INVALID_ARG;
    dongle_m_netmode_t mode;
    bool mode_configured = false, custom_hostname = false;
    char saved_hostname[HOSTNAME_MAX_LEN + 1] = {0};
    esp_err_t err = stored_netmode_read(&mode, &mode_configured);
    if (err == ESP_OK) err = stored_hostname_read(saved_hostname, sizeof(saved_hostname), &custom_hostname);
    if (err != ESP_OK) return err;
    bool ok = (mode_configured ? cJSON_AddStringToObject(section, "netmode", k_netmode_names[mode])
                               : cJSON_AddNullToObject(section, "netmode")) != NULL &&
              (custom_hostname ? cJSON_AddStringToObject(section, "hostname", saved_hostname)
                               : cJSON_AddNullToObject(section, "hostname")) != NULL;
    return ok ? ESP_OK : ESP_ERR_NO_MEM;
#else
    (void)section;
    return ESP_ERR_NOT_SUPPORTED;
#endif
}

esp_err_t dongle_m_settings_restore(const cJSON *section, cJSON *warnings, bool apply)
{
#if CONFIG_ESP_BR_SETTINGS
    if (!cJSON_IsObject(section)) {
        return ESP_ERR_INVALID_ARG;
    }
    const cJSON *netmode = cJSON_GetObjectItemCaseSensitive(section, "netmode");
    const cJSON *hostname = cJSON_GetObjectItemCaseSensitive(section, "hostname");
    dongle_m_netmode_t new_mode = default_netmode();
    char new_hostname[HOSTNAME_MAX_LEN + 1] = {0};
    bool valid = true;
    if (netmode) {
        if (cJSON_IsString(netmode)) {
            bool found = false;
            for (dongle_m_netmode_t mode = DONGLE_M_NETMODE_AUTO; mode <= DONGLE_M_NETMODE_WIFI; mode++) {
                if (strcmp(netmode->valuestring, k_netmode_names[mode]) == 0) {
                    new_mode = mode;
                    found = true;
                    break;
                }
            }
            valid = found;
        } else if (!cJSON_IsNull(netmode)) {
            valid = false;
        }
    }
    if (hostname) {
        if (cJSON_IsString(hostname) && hostname_valid(hostname->valuestring)) {
            snprintf(new_hostname, sizeof(new_hostname), "%s", hostname->valuestring);
        } else if (!cJSON_IsNull(hostname)) {
            valid = false;
        }
    }
    for (const cJSON *item = section->child; item; item = item->next) {
        if (strcmp(item->string, "netmode") != 0 && strcmp(item->string, "hostname") != 0 &&
            strcmp(item->string, "included") != 0 && strcmp(item->string, "sensitive") != 0 &&
            strcmp(item->string, "available") != 0 && strcmp(item->string, "warning") != 0) {
            cJSON_AddStringToObject(warnings, item->string, "unknown or obsolete device setting ignored");
        }
    }
    if (!valid) {
        return ESP_ERR_INVALID_ARG;
    }
    if (!apply) {
        return ESP_OK;
    }
    dongle_m_netmode_t old_mode;
    char old_hostname[HOSTNAME_MAX_LEN + 1] = {0};
    bool old_mode_configured = false, old_custom_hostname = false;
    esp_err_t old_state_error = stored_netmode_read(&old_mode, &old_mode_configured);
    if (old_state_error == ESP_OK)
        old_state_error = stored_hostname_read(old_hostname, sizeof(old_hostname), &old_custom_hostname);
    if (old_state_error != ESP_OK) return old_state_error;
    /* A missing supported key means reset to the current firmware default. */
    esp_err_t err = netmode && !cJSON_IsNull(netmode) ? store_netmode(new_mode) : reset_netmode();
    if (err == ESP_OK) {
        err = hostname && !cJSON_IsNull(hostname) ? store_hostname(new_hostname) : store_hostname(NULL);
    }
    if (err != ESP_OK) {
        if (old_mode_configured) store_netmode(old_mode);
        else reset_netmode();
        store_hostname(old_custom_hostname ? old_hostname : NULL);
        return err;
    }
    snprintf(s_hostname, sizeof(s_hostname), "%s",
             hostname && !cJSON_IsNull(hostname) ? new_hostname : CONFIG_ESP_BR_DONGLE_M_HOSTNAME);
    s_custom_hostname = hostname && !cJSON_IsNull(hostname);
    if (hostname || !old_custom_hostname) {
        apply_mdns_hostname(s_hostname);
    }
    return ESP_OK;
#else
    (void)section;
    (void)warnings;
    return ESP_ERR_NOT_SUPPORTED;
#endif
}

void dongle_m_settings_cache_rcp(const dongle_m_rcp_observation_t *observation)
{
    s_rcp_fault_hold = false;
    if (observation == NULL || !observation->operational) {
        s_cached_rcp_valid = false;
        memset(&s_cached_rcp, 0, sizeof(s_cached_rcp));
        return;
    }
    s_cached_rcp = *observation;
    s_cached_rcp_valid = true;
}

void dongle_m_settings_note_rcp_fault_hold(void) { s_rcp_fault_hold = true; }
bool dongle_m_settings_in_rcp_fault_hold(void) { return s_rcp_fault_hold; }

bool dongle_m_settings_add_rcp_status(cJSON *result)
{
#if CONFIG_ESP_BR_BOARD_SONOFF_DONGLE_M
    dongle_m_rcp_transaction_t transaction = {0};
    esp_err_t transaction_error = dongle_m_rcp_manager_nvs_load((void *)&s_rcp_transaction_storage, &transaction);
    const dongle_m_embedded_rcp_t *bundle = dongle_m_embedded_rcp_get();
#else
    esp_err_t transaction_error = ESP_ERR_NOT_SUPPORTED;
    const dongle_m_embedded_rcp_t *bundle = NULL;
#endif
    if (!result || !cJSON_AddBoolToObject(result, "available", s_cached_rcp_valid) ||
        !cJSON_AddStringToObject(result, "identity_source", s_cached_rcp_valid ? "cached" : "unavailable") ||
        !cJSON_AddStringToObject(result, "probe", "not_run") ||
        !cJSON_AddStringToObject(result, "uart_owner", "openthread_or_not_started") ||
        !cJSON_AddBoolToObject(result, "programming_active", dongle_m_settings_rcp_update_active()) ||
        !cJSON_AddBoolToObject(result, "transaction_available", transaction_error == ESP_OK)) return false;
    if (s_cached_rcp_valid && (!cJSON_AddStringToObject(result, "version", s_cached_rcp.version) ||
                               !cJSON_AddNumberToObject(result, "baud", s_cached_rcp.baud))) return false;
    if (bundle && (!cJSON_AddStringToObject(result, "target_version", bundle->spinel_version) ||
                   !cJSON_AddNumberToObject(result, "target_baud", bundle->runtime_baud) ||
                   !cJSON_AddStringToObject(result, "target_id", bundle->sha256))) return false;
#if CONFIG_ESP_BR_BOARD_SONOFF_DONGLE_M
    if (transaction_error == ESP_OK &&
        (!cJSON_AddStringToObject(result, "transaction_phase", rcp_phase_name(transaction.phase)) ||
         !cJSON_AddStringToObject(result, "transaction_request",
              transaction.request == DONGLE_M_RCP_REQUEST_EXPLICIT ? "explicit" : "automatic") ||
         !cJSON_AddStringToObject(result, "transaction_id", transaction.bundle_sha256) ||
         !cJSON_AddNumberToObject(result, "transaction_attempts", transaction.attempts) ||
         !cJSON_AddNumberToObject(result, "transaction_last_error", transaction.last_error) ||
         !cJSON_AddNumberToObject(result, "transaction_observed_baud", transaction.observed_baud) ||
         !cJSON_AddStringToObject(result, "transaction_observed_version", transaction.observed_version))) return false;
#endif
    return true;
}

bool dongle_m_settings_add_usb_readonly(cJSON *result)
{
    if (!result) return false;
    cJSON *device = cJSON_AddObjectToObject(result, "device");
    if (!device || !cJSON_AddStringToObject(device, "netmode", k_netmode_names[stored_netmode()])) return false;
    char hostname[HOSTNAME_MAX_LEN + 1] = {0};
    bool custom = stored_hostname(hostname, sizeof(hostname));
    return cJSON_AddStringToObject(device, "hostname", custom ? hostname : CONFIG_ESP_BR_DONGLE_M_HOSTNAME) &&
        cJSON_AddStringToObject(result, "scope", "non_sensitive_device_settings") &&
        cJSON_AddBoolToObject(result, "credentials_included", false) &&
        cJSON_AddBoolToObject(result, "dataset_included", false);
}

#endif
