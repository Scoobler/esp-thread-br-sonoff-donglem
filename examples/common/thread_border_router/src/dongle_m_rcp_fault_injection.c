/* SPDX-License-Identifier: CC0-1.0 */

#include "dongle_m_rcp_fault_injection.h"

#if CONFIG_ESP_BR_DONGLE_M_RCP_FAULT_INJECTION

#include <stdbool.h>
#include <stdio.h>
#include <string.h>

#include "dongle_m_embedded_rcp.h"
#include "dongle_m_rcp_manager_nvs.h"
#include "dongle_m_rcp_update.h"
#include "dongle_m_led.h"
#include "esp_console.h"
#include "esp_log.h"
#include "esp_system.h"
#include "nvs.h"

#define TAG "dongle_m_rcp_fi"
#define FI_NAMESPACE "dongle_m_rcp_fi"
#define FI_KEY "state"
#define FI_SCHEMA 1U

typedef enum {
    FI_NONE = 0,
    FI_ATTEMPT_RESTART,
    FI_TRANSFER_FAIL,
    FI_TRANSFER_COMPLETE_RESTART,
    FI_VERIFY_FAIL,
    FI_EXHAUST,
} fi_scenario_t;

typedef struct {
    uint32_t schema;
    uint8_t scenario;
    uint8_t armed;
    uint8_t authorization_valid;
    uint8_t authorization_consumed;
    uint32_t injections;
    char authorization_sha256[65];
} fi_state_t;

static const char *const k_scenario_names[] = {
    "none", "attempt-restart", "transfer-fail", "transfer-complete-restart", "verify-fail", "exhaust",
};

static fi_state_t s_state;
static dongle_m_rcp_manager_ops_t s_inner;
static char s_active_sha256[65];

static bool valid_scenario(uint8_t scenario)
{
    return scenario < sizeof(k_scenario_names) / sizeof(k_scenario_names[0]);
}

static fi_scenario_t scenario_from_name(const char *name)
{
    for (fi_scenario_t scenario = FI_NONE; scenario <= FI_EXHAUST; scenario++) {
        if (strcmp(name, k_scenario_names[scenario]) == 0) return scenario;
    }
    return FI_NONE;
}

static esp_err_t load_state(void)
{
    nvs_handle_t handle;
    size_t length = sizeof(s_state);
    esp_err_t error = nvs_open(FI_NAMESPACE, NVS_READONLY, &handle);
    if (error == ESP_ERR_NVS_NOT_FOUND) {
        memset(&s_state, 0, sizeof(s_state));
        s_state.schema = FI_SCHEMA;
        return ESP_OK;
    }
    if (error != ESP_OK) return error;
    error = nvs_get_blob(handle, FI_KEY, &s_state, &length);
    nvs_close(handle);
    if (error == ESP_ERR_NVS_NOT_FOUND) {
        memset(&s_state, 0, sizeof(s_state));
        s_state.schema = FI_SCHEMA;
        return ESP_OK;
    }
    if (error != ESP_OK || length != sizeof(s_state) || s_state.schema != FI_SCHEMA ||
        !valid_scenario(s_state.scenario)) {
        memset(&s_state, 0, sizeof(s_state));
        s_state.schema = FI_SCHEMA;
        return ESP_ERR_INVALID_VERSION;
    }
    return ESP_OK;
}

static esp_err_t save_state(void)
{
    nvs_handle_t handle;
    esp_err_t error = nvs_open(FI_NAMESPACE, NVS_READWRITE, &handle);
    if (error != ESP_OK) return error;
    error = nvs_set_blob(handle, FI_KEY, &s_state, sizeof(s_state));
    if (error == ESP_OK) error = nvs_commit(handle);
    nvs_close(handle);
    return error;
}

static void print_state(void)
{
    printf("rcp-fi scenario=%s armed=%u injections=%u authorization=%s consumed=%u\n",
           k_scenario_names[s_state.scenario], s_state.armed, (unsigned)s_state.injections,
           s_state.authorization_valid ? s_state.authorization_sha256 : "none", s_state.authorization_consumed);
}

static int cmd_rcp_fi(int argc, char **argv)
{
    if (argc == 2 && strcmp(argv[1], "status") == 0) {
        print_state();
        return 0;
    }
    if (argc == 3 && (strcmp(argv[1], "set") == 0 || strcmp(argv[1], "arm") == 0)) {
        fi_scenario_t scenario = scenario_from_name(argv[2]);
        if (scenario == FI_NONE && strcmp(argv[2], "none") != 0) {
            print_state();
            return 1;
        }
        s_state.scenario = scenario;
        s_state.armed = strcmp(argv[1], "arm") == 0;
        s_state.authorization_valid = 0;
        s_state.authorization_consumed = 0;
        s_state.authorization_sha256[0] = '\0';
        esp_err_t error = save_state();
        if (error != ESP_OK) printf("rcp-fi state was not committed: %s\n", esp_err_to_name(error));
        return error == ESP_OK ? 0 : 1;
    }
    if (argc == 2 && strcmp(argv[1], "clear") == 0) {
        memset(&s_state, 0, sizeof(s_state));
        s_state.schema = FI_SCHEMA;
        esp_err_t error = save_state();
        if (error != ESP_OK) printf("rcp-fi state was not cleared: %s\n", esp_err_to_name(error));
        return error == ESP_OK ? 0 : 1;
    }
    if (argc == 2 && strcmp(argv[1], "recover") == 0) {
        char sha256[65] = {0};
        const dongle_m_embedded_rcp_t *bundle = dongle_m_embedded_rcp_get();
        if (bundle == NULL || dongle_m_embedded_rcp_validate() != ESP_OK) return 1;
        memcpy(sha256, bundle->sha256, sizeof(sha256));
        /* Only this command can create the durable permission for a real
         * installation. The request is written first; an authorization write
         * failure therefore leaves a pending transaction that remains blocked. */
        s_state.scenario = FI_NONE;
        s_state.armed = 0;
        s_state.authorization_valid = 0;
        s_state.authorization_consumed = 0;
        s_state.authorization_sha256[0] = '\0';
        esp_err_t error = save_state();
        if (error != ESP_OK) return 1;
        dongle_m_rcp_manager_ops_t request_ops = s_inner;
        error = dongle_m_rcp_manager_request_install(&request_ops);
        if (error != ESP_OK) return 1;
        memcpy(s_state.authorization_sha256, sha256, sizeof(s_state.authorization_sha256));
        s_state.authorization_valid = 1;
        s_state.authorization_consumed = 0;
        error = save_state();
        if (error != ESP_OK) {
            s_state.authorization_valid = 0;
            (void)save_state();
            return 1;
        }
        printf("rcp-fi recovery authorization committed; restarting\n");
        esp_restart();
        return 0;
    }
    printf("Usage: dongle-rcp-fi status|set|arm|clear|recover ...\n");
    return 1;
}

static esp_err_t fi_load(void *context, dongle_m_rcp_transaction_t *transaction)
{
    (void)context;
    return s_inner.load(s_inner.context, transaction);
}

static esp_err_t fi_save(void *context, const dongle_m_rcp_transaction_t *transaction)
{
    (void)context;
    return s_inner.save(s_inner.context, transaction);
}

static esp_err_t fi_validate(void *context, char sha256[65])
{
    (void)context;
    return s_inner.validate_bundle(s_inner.context, sha256);
}

static esp_err_t fi_probe(void *context, dongle_m_rcp_observation_t *observation)
{
    (void)context;
    if (s_state.scenario != FI_NONE) return ESP_ERR_NOT_FOUND;
    return s_inner.probe(s_inner.context, observation);
}

static bool real_install_authorized(void)
{
    return s_state.scenario == FI_NONE && s_state.authorization_valid && !s_state.authorization_consumed &&
           s_active_sha256[0] != '\0' && strcmp(s_state.authorization_sha256, s_active_sha256) == 0;
}

static esp_err_t fi_install(void *context)
{
    (void)context;
    switch (s_state.scenario) {
    case FI_TRANSFER_FAIL:
    case FI_EXHAUST:
        ESP_LOGW(TAG, "SIMULATED transfer failure; MG24 updater not called");
        s_state.injections++;
        (void)save_state();
        return ESP_ERR_TIMEOUT;
    case FI_ATTEMPT_RESTART:
        ESP_LOGW(TAG, "SIMULATED install blocked after restart; MG24 updater not called");
        s_state.injections++;
        (void)save_state();
        return ESP_ERR_INVALID_STATE;
    case FI_TRANSFER_COMPLETE_RESTART:
    case FI_VERIFY_FAIL:
        ESP_LOGW(TAG, "SIMULATED transfer success; MG24 updater not called");
        s_state.injections++;
        (void)save_state();
        return ESP_OK;
    case FI_NONE:
        break;
    }
    if (!real_install_authorized()) {
        ESP_LOGE(TAG, "REAL MG24 install denied: no transaction-specific rcp-fi recover authorization");
        return ESP_ERR_INVALID_STATE;
    }
    s_state.authorization_consumed = 1;
    if (save_state() != ESP_OK) {
        s_state.authorization_consumed = 0;
        ESP_LOGE(TAG, "REAL MG24 install denied: authorization consume was not durable");
        return ESP_FAIL;
    }
    ESP_LOGW(TAG, "AUTHORIZED REAL MG24 install after rcp-fi recover");
    return s_inner.install(s_inner.context);
}

static esp_err_t fi_checkpoint(void *context, const dongle_m_rcp_transaction_t *transaction,
                               dongle_m_rcp_transaction_phase_t phase)
{
    (void)context;
    if (phase == DONGLE_M_RCP_TRANSACTION_ATTEMPTED) {
        memcpy(s_active_sha256, transaction->bundle_sha256, sizeof(s_active_sha256));
        if (s_state.scenario == FI_ATTEMPT_RESTART && s_state.armed) {
            s_state.armed = 0;
            if (save_state() != ESP_OK) return ESP_FAIL;
            ESP_LOGW(TAG, "SIMULATED restart after durable attempt; MG24 untouched");
            esp_restart();
        }
    } else if (phase == DONGLE_M_RCP_TRANSACTION_TRANSFER_COMPLETE &&
               s_state.scenario == FI_TRANSFER_COMPLETE_RESTART && s_state.armed) {
        s_state.armed = 0;
        if (save_state() != ESP_OK) return ESP_FAIL;
        ESP_LOGW(TAG, "SIMULATED restart after durable transfer-complete; MG24 untouched");
        esp_restart();
    }
    return ESP_OK;
}

esp_err_t dongle_m_rcp_fault_injection_init(void)
{
    esp_err_t error = load_state();
    if (error != ESP_OK && error != ESP_ERR_INVALID_VERSION) return error;
    static const esp_console_cmd_t command = {
        .command = "dongle-rcp-fi", .help = "private RCP fault injection", .func = &cmd_rcp_fi,
    };
    return esp_console_cmd_register(&command);
}

void dongle_m_rcp_fault_injection_wrap(dongle_m_rcp_manager_ops_t *ops)
{
    s_inner = *ops;
    ops->context = NULL;
    ops->load = fi_load;
    ops->save = fi_save;
    ops->validate_bundle = fi_validate;
    ops->probe = fi_probe;
    ops->install = fi_install;
    ops->checkpoint = fi_checkpoint;
}

#endif
