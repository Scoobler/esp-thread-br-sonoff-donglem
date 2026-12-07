/*
 * SPDX-FileCopyrightText: 2026 Sonoff Dongle-M OTBR contributors
 *
 * SPDX-License-Identifier: Apache-2.0
 *
 * Active Thread dataset management. Kept separate so the production service
 * entry points can be exercised directly by the host regression harness.
 */

#include "esp_br_settings.h"
#include "esp_br_settings_dataset.h"

#include <string.h>
#include <stdio.h>

#include "cJSON.h"
#include "esp_openthread.h"
#include "esp_openthread_lock.h"
#include "freertos/FreeRTOS.h"
#include "openthread/ip6.h"
#include "openthread/thread.h"

#define MANAGEMENT_OT_LOCK_TIMEOUT_MS 1000

bool esp_br_settings_openthread_lock_acquire(otInstance **instance)
{
    if (!instance) {
        return false;
    }
    *instance = esp_openthread_get_instance();
    if (!*instance || !esp_openthread_lock_acquire(pdMS_TO_TICKS(MANAGEMENT_OT_LOCK_TIMEOUT_MS))) {
        *instance = NULL;
        return false;
    }
    return true;
}

static int dataset_hex_value(char c)
{
    if (c >= '0' && c <= '9') {
        return c - '0';
    }
    if (c >= 'a' && c <= 'f') {
        return c - 'a' + 10;
    }
    if (c >= 'A' && c <= 'F') {
        return c - 'A' + 10;
    }
    return -1;
}

bool esp_br_settings_parse_dataset_tlvs(const char *hex, otOperationalDatasetTlvs *tlvs)
{
    if (!hex || !tlvs) {
        return false;
    }
    size_t len = strlen(hex);
    if (len == 0 || len % 2 != 0 || len / 2 > OT_OPERATIONAL_DATASET_MAX_LENGTH) {
        return false;
    }
    for (size_t i = 0; i < len / 2; i++) {
        int hi = dataset_hex_value(hex[2 * i]);
        int lo = dataset_hex_value(hex[2 * i + 1]);
        if (hi < 0 || lo < 0) {
            return false;
        }
        tlvs->mTlvs[i] = (uint8_t)((hi << 4) | lo);
    }
    tlvs->mLength = (uint8_t)(len / 2);
    return true;
}

bool esp_br_settings_valid_dataset(const otOperationalDatasetTlvs *tlvs, otOperationalDataset *parsed)
{
    return tlvs && parsed && otDatasetParseTlvs(tlvs, parsed) == OT_ERROR_NONE &&
           parsed->mComponents.mIsNetworkKeyPresent && parsed->mComponents.mIsChannelPresent &&
           parsed->mComponents.mIsPanIdPresent && parsed->mComponents.mIsExtendedPanIdPresent &&
           parsed->mComponents.mIsActiveTimestampPresent;
}

static void dataset_add_hex(cJSON *obj, const char *name, const uint8_t *bytes, size_t len)
{
    char buf[2 * OT_OPERATIONAL_DATASET_MAX_LENGTH + 1];
    if (len * 2 + 1 > sizeof(buf)) {
        return;
    }
    for (size_t i = 0; i < len; i++) {
        snprintf(&buf[i * 2], 3, "%02x", bytes[i]);
    }
    buf[len * 2] = '\0';
    cJSON_AddStringToObject(obj, name, buf);
}

/* Caller holds the OpenThread lock. */
otError esp_br_settings_apply_dataset_locked(otInstance *instance, const otOperationalDatasetTlvs *tlvs,
                                              const char **result)
{
    otOperationalDatasetTlvs current;
    bool have_current = otDatasetGetActiveTlvs(instance, &current) == OT_ERROR_NONE;
    if (have_current && current.mLength == tlvs->mLength &&
        memcmp(current.mTlvs, tlvs->mTlvs, tlvs->mLength) == 0) {
        *result = "unchanged";
        return OT_ERROR_NONE;
    }

    bool was_running = otThreadGetDeviceRole(instance) != OT_DEVICE_ROLE_DISABLED;
    bool was_ip6_enabled = otIp6IsEnabled(instance);
    otError error = otThreadSetEnabled(instance, false);
    if (error == OT_ERROR_NONE) {
        error = otDatasetSetActiveTlvs(instance, tlvs);
    }
    if (error == OT_ERROR_NONE && was_running) {
        if (!otIp6IsEnabled(instance)) {
            error = otIp6SetEnabled(instance, true);
        }
        if (error == OT_ERROR_NONE) {
            error = otThreadSetEnabled(instance, true);
        }
    }
    if (error != OT_ERROR_NONE && have_current) {
        otError rollback = otThreadSetEnabled(instance, false);
        if (rollback == OT_ERROR_NONE) {
            rollback = otDatasetSetActiveTlvs(instance, &current);
        }
        if (rollback == OT_ERROR_NONE && was_ip6_enabled && !otIp6IsEnabled(instance)) {
            rollback = otIp6SetEnabled(instance, true);
        } else if (rollback == OT_ERROR_NONE && !was_ip6_enabled && otIp6IsEnabled(instance)) {
            rollback = otIp6SetEnabled(instance, false);
        }
        if (rollback == OT_ERROR_NONE && was_running) {
            rollback = otThreadSetEnabled(instance, true);
        }
        *result = rollback == OT_ERROR_NONE ? "failed_rollback_succeeded" : "failed_rollback_failed";
    } else {
        *result = error == OT_ERROR_NONE ? "applied" : otThreadErrorToString(error);
    }
    return error;
}

esp_err_t esp_br_settings_management_dataset_get(cJSON *result)
{
    if (!result) {
        return ESP_ERR_INVALID_ARG;
    }
    otInstance *instance = NULL;
    if (!esp_br_settings_openthread_lock_acquire(&instance)) {
        return ESP_ERR_INVALID_STATE;
    }
    otOperationalDatasetTlvs tlvs;
    otOperationalDataset dataset;
    otError error = otDatasetGetActiveTlvs(instance, &tlvs);
    bool valid = error == OT_ERROR_NONE && esp_br_settings_valid_dataset(&tlvs, &dataset);
    if (valid) {
        cJSON_AddBoolToObject(result, "present", true);
        cJSON_AddStringToObject(result, "network_name", dataset.mNetworkName.m8);
        cJSON_AddNumberToObject(result, "channel", dataset.mChannel);
        cJSON_AddNumberToObject(result, "pan_id", dataset.mPanId);
        dataset_add_hex(result, "extended_pan_id", dataset.mExtendedPanId.m8, OT_EXT_PAN_ID_SIZE);
        dataset_add_hex(result, "tlvs", tlvs.mTlvs, tlvs.mLength);
    }
    esp_openthread_lock_release();
    return valid ? ESP_OK : ESP_ERR_NOT_FOUND;
}

esp_err_t esp_br_settings_management_dataset_set(const cJSON *request, cJSON *result)
{
    if (!request || !result) {
        return ESP_ERR_INVALID_ARG;
    }
    const char *hex = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(request, "tlvs"));
    otOperationalDatasetTlvs tlvs;
    otOperationalDataset parsed;
    if (!hex || !esp_br_settings_parse_dataset_tlvs(hex, &tlvs) ||
        !esp_br_settings_valid_dataset(&tlvs, &parsed)) {
        return ESP_ERR_INVALID_ARG;
    }

    otInstance *instance = NULL;
    if (!esp_br_settings_openthread_lock_acquire(&instance)) {
        return ESP_ERR_INVALID_STATE;
    }
    const char *status = "failed";
    otError error = esp_br_settings_apply_dataset_locked(instance, &tlvs, &status);
    esp_openthread_lock_release();
    cJSON_AddStringToObject(result, "status", status);
    return error == OT_ERROR_NONE ? ESP_OK : ESP_FAIL;
}
