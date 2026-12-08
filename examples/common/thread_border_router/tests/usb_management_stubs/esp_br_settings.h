#pragma once
#include <stdbool.h>
#include "esp_err.h"
#include "cJSON.h"
#define ESP_BR_SETTINGS_RESTORE_MAX_JSON_BYTES 32768u
esp_err_t esp_br_settings_management_set(const cJSON *, cJSON *, cJSON *);
esp_err_t esp_br_settings_management_wifi_get(cJSON *);
esp_err_t esp_br_settings_management_wifi_set(const cJSON *, cJSON *);
esp_err_t esp_br_settings_management_dataset_get(cJSON *);
esp_err_t esp_br_settings_management_dataset_set(const cJSON *, cJSON *);
esp_err_t esp_br_settings_management_backup(bool, bool, bool, bool, cJSON **);
esp_err_t esp_br_settings_management_backup_availability(cJSON *);
esp_err_t esp_br_settings_management_restore_readiness(cJSON *);
esp_err_t esp_br_settings_management_restore_json(const char *, size_t, cJSON **);
