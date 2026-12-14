/* SPDX-License-Identifier: CC0-1.0 */

#include "dongle_m_rcp_manager_nvs.h"

#include <stdbool.h>

#include "sdkconfig.h"

#if CONFIG_ESP_BR_BOARD_SONOFF_DONGLE_M

#include "nvs.h"

static bool valid_context(const dongle_m_rcp_manager_nvs_t *storage)
{
    return storage != NULL && storage->namespace_name != NULL && storage->record_key != NULL &&
           storage->legacy_schema_key != NULL;
}

esp_err_t dongle_m_rcp_manager_nvs_load(void *context, dongle_m_rcp_transaction_t *transaction)
{
    const dongle_m_rcp_manager_nvs_t *storage = context;
    nvs_handle_t handle;
    size_t length = sizeof(*transaction);
    uint8_t legacy_schema;
    if (!valid_context(storage) || transaction == NULL) return ESP_ERR_INVALID_ARG;
    esp_err_t error = nvs_open(storage->namespace_name, NVS_READONLY, &handle);
    if (error == ESP_ERR_NVS_NOT_FOUND) return ESP_ERR_NOT_FOUND;
    if (error != ESP_OK) return error;
    error = nvs_get_blob(handle, storage->record_key, transaction, &length);
    if (error == ESP_ERR_NVS_NOT_FOUND) {
        /* v2/v3 staged-DMPKG state is unrelated to the embedded manager. It
         * must neither authorize an update nor block a fresh, bounded
         * automatic recovery for a public-release upgrade. */
        (void)nvs_get_u8(handle, storage->legacy_schema_key, &legacy_schema);
        error = ESP_ERR_NOT_FOUND;
    } else if (error == ESP_OK && length != sizeof(*transaction)) {
        error = ESP_ERR_INVALID_SIZE;
    }
    nvs_close(handle);
    return error;
}

esp_err_t dongle_m_rcp_manager_nvs_save(void *context, const dongle_m_rcp_transaction_t *transaction)
{
    const dongle_m_rcp_manager_nvs_t *storage = context;
    nvs_handle_t handle;
    bool opened = false;
    if (!valid_context(storage) || transaction == NULL) return ESP_ERR_INVALID_ARG;
    esp_err_t error = nvs_open(storage->namespace_name, NVS_READWRITE, &handle);
    opened = error == ESP_OK;
    if (error == ESP_OK) error = nvs_set_blob(handle, storage->record_key, transaction, sizeof(*transaction));
    /* No state transition is reported as durable until this commit returns. */
    if (error == ESP_OK) error = nvs_commit(handle);
    if (opened) nvs_close(handle);
    return error;
}

esp_err_t dongle_m_rcp_manager_nvs_clear(void *context)
{
    const dongle_m_rcp_manager_nvs_t *storage = context;
    nvs_handle_t handle;
    bool opened = false;
    if (!valid_context(storage)) return ESP_ERR_INVALID_ARG;
    esp_err_t error = nvs_open(storage->namespace_name, NVS_READWRITE, &handle);
    opened = error == ESP_OK;
    if (error == ESP_OK) error = nvs_erase_key(handle, storage->record_key);
    if (error == ESP_ERR_NVS_NOT_FOUND) error = ESP_OK;
    if (error == ESP_OK) error = nvs_commit(handle);
    if (opened) nvs_close(handle);
    return error;
}

#else

esp_err_t dongle_m_rcp_manager_nvs_load(void *context, dongle_m_rcp_transaction_t *transaction)
{
    (void)context; (void)transaction; return ESP_ERR_NOT_SUPPORTED;
}

esp_err_t dongle_m_rcp_manager_nvs_save(void *context, const dongle_m_rcp_transaction_t *transaction)
{
    (void)context; (void)transaction; return ESP_ERR_NOT_SUPPORTED;
}

esp_err_t dongle_m_rcp_manager_nvs_clear(void *context)
{
    (void)context; return ESP_ERR_NOT_SUPPORTED;
}

#endif
