/* SPDX-License-Identifier: CC0-1.0 */

#include "dongle_m_rcp_startup.h"

#include <string.h>

#include "sdkconfig.h"

#include "dongle_m_embedded_rcp.h"
#include "dongle_m_rcp_fault_injection.h"
#include "dongle_m_rcp_manager_nvs.h"
#include "dongle_m_rcp_probe.h"
#include "dongle_m_rcp_update.h"

static const dongle_m_rcp_manager_nvs_t s_rcp_transaction_storage = {
    .namespace_name = "dongle_m_rcp", .record_key = "transaction_v2", .legacy_schema_key = "schema",
};

static esp_err_t validate_embedded_rcp(void *context, char sha256[65])
{
    (void)context;
    const dongle_m_embedded_rcp_t *bundle = dongle_m_embedded_rcp_get();
    if (bundle == NULL || bundle->sha256 == NULL) return ESP_ERR_NOT_FOUND;
    esp_err_t error = dongle_m_embedded_rcp_validate();
    if (error == ESP_OK) memcpy(sha256, bundle->sha256, 65);
    return error;
}

static esp_err_t probe_embedded_rcp(void *context, dongle_m_rcp_observation_t *observation)
{
    (void)context;
    return dongle_m_rcp_probe_version(&observation->baud, observation->version, sizeof(observation->version));
}

static esp_err_t install_embedded_rcp(void *context)
{
    (void)context;
    return dongle_m_rcp_update_from_embedded();
}

esp_err_t dongle_m_rcp_startup_run(dongle_m_rcp_observation_t *observation)
{
    const dongle_m_embedded_rcp_t *bundle = dongle_m_embedded_rcp_get();
    if (bundle == NULL || bundle->spinel_version == NULL || bundle->runtime_baud == 0) {
        return ESP_ERR_INVALID_ARG;
    }
    dongle_m_rcp_manager_ops_t manager = {
        .context = (void *)&s_rcp_transaction_storage,
        .load = dongle_m_rcp_manager_nvs_load,
        .save = dongle_m_rcp_manager_nvs_save,
        .validate_bundle = validate_embedded_rcp,
        .probe = probe_embedded_rcp,
        .expected_version = bundle->spinel_version,
        .expected_baud = bundle->runtime_baud,
        .install = install_embedded_rcp,
    };
#if CONFIG_ESP_BR_DONGLE_M_RCP_FAULT_INJECTION
    dongle_m_rcp_fault_injection_wrap(&manager);
#endif
    return dongle_m_rcp_manager_start(&manager, observation);
}
