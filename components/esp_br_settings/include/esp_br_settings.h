/*
 * SPDX-FileCopyrightText: 2026 Sonoff Dongle-M OTBR contributors
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#pragma once

#include "esp_err.h"
#include <stdbool.h>

typedef struct cJSON cJSON;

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
typedef esp_err_t (*esp_br_settings_device_restore_fn)(const cJSON *section, cJSON *warnings);

/** Register the board-owned device settings used by the portable backup format. */
esp_err_t esp_br_settings_register_device_handlers(esp_br_settings_device_backup_fn backup,
                                                    esp_br_settings_device_restore_fn restore);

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

#ifdef __cplusplus
}
#endif
