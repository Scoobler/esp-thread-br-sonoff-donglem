/*
 * SPDX-FileCopyrightText: 2026 Sonoff Dongle-M OTBR contributors
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#pragma once

#include "esp_err.h"
#include <stdbool.h>
#include <stddef.h>

typedef struct cJSON cJSON;

#define ESP_BR_SETTINGS_RESTORE_MAX_JSON_BYTES 32768u

#ifdef __cplusplus
extern "C" {
#endif

/**
 * @brief Load persisted border router settings from NVS and register the settings,
 *        status and backup/restore endpoints with the border router web server.
 *
 * Must be called after nvs_flash_init() and before the web server starts.
 */
esp_err_t esp_br_settings_init(void);

typedef esp_err_t (*esp_br_settings_device_backup_fn)(cJSON *section);
typedef esp_err_t (*esp_br_settings_device_snapshot_fn)(cJSON *section);
typedef esp_err_t (*esp_br_settings_device_restore_fn)(const cJSON *section, cJSON *warnings, bool apply);
typedef esp_err_t (*esp_br_settings_device_describe_fn)(cJSON *settings);
typedef esp_err_t (*esp_br_settings_device_update_fn)(const cJSON *changes, cJSON *results,
                                                     cJSON *errors, bool apply);

/** Register the board-owned device settings used by the portable backup format. */
esp_err_t esp_br_settings_register_device_handlers(esp_br_settings_device_backup_fn backup,
                                                    esp_br_settings_device_restore_fn restore);
esp_err_t esp_br_settings_register_device_snapshot(esp_br_settings_device_snapshot_fn snapshot);

/** Register board-owned settings for the unified settings catalogue and update path. */
esp_err_t esp_br_settings_register_device_settings(esp_br_settings_device_describe_fn describe,
                                                    esp_br_settings_device_update_fn update);

/**
 * @brief Record the stack defaults and apply persisted settings.
 *
 * Call after esp_openthread_border_router_init() and before Thread is started, so that settings
 * which can only change while Thread is stopped (for example the maximum number of children) and
 * settings that the border router initialisation would otherwise overwrite are applied.
 * Acquires the OpenThread lock (the lock is recursive, so callers may already hold it).
 */
void esp_br_settings_apply_boot(void);

/** Print the non-sensitive settings catalogue or one setting to the serial console. */
esp_err_t esp_br_settings_console_show(const char *key);

/** Validate, persist and apply one non-sensitive setting from a console string. */
esp_err_t esp_br_settings_console_set(const char *key, const char *value);

/** Reset one non-sensitive setting to its firmware default. */
esp_err_t esp_br_settings_console_reset(const char *key);

/** Print or update explicit sensitive configuration over the serial console. */
esp_err_t esp_br_settings_console_wifi(const char *operation, const char *ssid, const char *password);
esp_err_t esp_br_settings_console_dataset(const char *operation, const char *tlvs_hex);

/** Shared management services used by the network API and the private USB RPC surface. */
esp_err_t esp_br_settings_management_set(const cJSON *changes, cJSON *result, cJSON *errors);
esp_err_t esp_br_settings_management_wifi_get(cJSON *result);
esp_err_t esp_br_settings_management_wifi_set(const cJSON *request, cJSON *result);
esp_err_t esp_br_settings_management_dataset_get(cJSON *result);
esp_err_t esp_br_settings_management_dataset_set(const cJSON *request, cJSON *result);
esp_err_t esp_br_settings_management_backup(bool device, bool settings, bool wifi, bool dataset, cJSON **backup);
esp_err_t esp_br_settings_management_backup_availability(cJSON *result);
esp_err_t esp_br_settings_management_restore_readiness(cJSON *result);
esp_err_t esp_br_settings_management_restore(const cJSON *request, cJSON **response);
esp_err_t esp_br_settings_management_restore_json(const char *json, size_t length, cJSON **response);

#ifdef __cplusplus
}
#endif
