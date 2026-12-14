/* SPDX-License-Identifier: CC0-1.0 */

#include "dongle_m_rcp_update.h"

#include <inttypes.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "sdkconfig.h"

#if CONFIG_ESP_BR_BOARD_SONOFF_DONGLE_M

#include "cJSON.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "mbedtls/sha256.h"
#include "nvs.h"

#include "dongle_m_led.h"
#include "dongle_m_rcp_probe.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

#define TAG "dongle_m_rcp_recovery"
#define METADATA_PATH "/rcp_fw/dongle_rcp/metadata.json"
#define IMAGE_PATH "/rcp_fw/dongle_rcp/mg24.gbl"
#define METADATA_MAX 2048
#define HASH_BUFFER_SIZE 512
#define GBL_HEADER_TAG 0x03a617ebU
#define TARGET_VERSION "2.4.4"
#define TARGET_BAUD 115200
#define MAX_ATTEMPTS 3

#define NVS_NAMESPACE "dongle_m_rcp"
#define NVS_SCHEMA "schema"
#define NVS_PACKAGE_ID "pkg_id"
#define NVS_UPDATE_ID "upd_id"
#define NVS_TARGET_SHA "target_sha"
#define NVS_TARGET_VERSION "target_ver"
#define NVS_TARGET_BAUD "target_baud"
#define NVS_IN_PROGRESS "in_prog"
#define NVS_ATTEMPTS "attempts"
#define NVS_FAILURES "failures"
#define NVS_INSTALLED "installed"
#define NVS_AUTH_CONSUMED "auth_done"
#define NVS_VERIFIED_SHA "verified_sha"
#define NVS_VERIFIED_VERSION "verified_ver"
#define NVS_VERIFIED_BAUD "verified_baud"

typedef struct {
    size_t image_length;
    char image_sha256[65];
    char firmware_version[32];
    char package_id[96];
    char update_id[96];
    uint32_t expected_baud;
    bool force_update;
} recovery_metadata_t;

typedef struct {
    bool present;
    char package_id[96];
    char update_id[96];
    char target_sha256[65];
    char target_version[32];
    uint32_t target_baud;
    bool in_progress;
    uint8_t attempts;
    uint8_t failures;
    bool installed;
    bool authorization_consumed;
    char verified_sha256[65];
    char verified_version[96];
    uint32_t verified_baud;
} recovery_state_t;

static bool sha256_valid(const char *value)
{
    if (value == NULL || strlen(value) != 64) {
        return false;
    }
    for (size_t index = 0; index < 64; index++) {
        char c = value[index];
        if (!((c >= '0' && c <= '9') || (c >= 'a' && c <= 'f') || (c >= 'A' && c <= 'F'))) {
            return false;
        }
    }
    return true;
}

static bool sha256_matches(const uint8_t hash[32], const char expected[65])
{
    uint8_t mismatch = 0;
    for (size_t index = 0; index < 32; index++) {
        char high = expected[index * 2];
        char low = expected[index * 2 + 1];
        high = (high >= 'A' && high <= 'F') ? (char)(high + ('a' - 'A')) : high;
        low = (low >= 'A' && low <= 'F') ? (char)(low + ('a' - 'A')) : low;
        uint8_t expected_byte = (uint8_t)((high <= '9' ? high - '0' : high - 'a' + 10) << 4);
        expected_byte |= (uint8_t)(low <= '9' ? low - '0' : low - 'a' + 10);
        mismatch |= hash[index] ^ expected_byte;
    }
    return mismatch == 0;
}

static void sha256_to_hex(const uint8_t hash[32], char output[65])
{
    static const char digits[] = "0123456789abcdef";
    for (size_t index = 0; index < 32; index++) {
        output[index * 2] = digits[hash[index] >> 4];
        output[index * 2 + 1] = digits[hash[index] & 0x0f];
    }
    output[64] = '\0';
}

static bool metadata_text(const cJSON *value, size_t capacity)
{
    return cJSON_IsString(value) && value->valuestring != NULL && strlen(value->valuestring) < capacity;
}

static __attribute__((noinline)) esp_err_t read_metadata(recovery_metadata_t *metadata)
{
    char *json = NULL;
    FILE *file = fopen(METADATA_PATH, "rb");
    if (file == NULL) {
        ESP_LOGE(TAG, "Recovery metadata missing: %s", METADATA_PATH);
        return ESP_ERR_NOT_FOUND;
    }
    json = malloc(METADATA_MAX + 1);
    if (json == NULL) {
        fclose(file);
        ESP_LOGE(TAG, "Recovery metadata buffer allocation failed");
        return ESP_ERR_NO_MEM;
    }
    size_t length = fread(json, 1, METADATA_MAX, file);
    bool unreadable = ferror(file) || (!feof(file) && length == METADATA_MAX);
    fclose(file);
    if (unreadable) {
        free(json);
        ESP_LOGE(TAG, "Recovery metadata is too large or unreadable");
        return ESP_ERR_INVALID_SIZE;
    }
    json[length] = '\0';

    cJSON *root = cJSON_ParseWithLength(json, length);
    if (root == NULL) {
        ESP_LOGE(TAG, "Recovery metadata is not valid JSON");
        return ESP_ERR_INVALID_ARG;
    }
    const cJSON *schema = cJSON_GetObjectItemCaseSensitive(root, "schema_version");
    const cJSON *package_id = cJSON_GetObjectItemCaseSensitive(root, "package_id");
    const cJSON *update_id = cJSON_GetObjectItemCaseSensitive(root, "update_id");
    const cJSON *forced = cJSON_GetObjectItemCaseSensitive(root, "forced_update");
    const cJSON *version = cJSON_GetObjectItemCaseSensitive(root, "firmware_version");
    const cJSON *baud = cJSON_GetObjectItemCaseSensitive(root, "expected_uart_baud");
    const cJSON *image_path = cJSON_GetObjectItemCaseSensitive(root, "image_path");
    const cJSON *image_length = cJSON_GetObjectItemCaseSensitive(root, "image_length");
    const cJSON *image_sha = cJSON_GetObjectItemCaseSensitive(root, "image_sha256");
    bool valid = cJSON_IsNumber(schema) && schema->valuedouble == 1 &&
                 metadata_text(package_id, sizeof(metadata->package_id)) &&
                 metadata_text(update_id, sizeof(metadata->update_id)) && cJSON_IsBool(forced) &&
                 metadata_text(version, sizeof(metadata->firmware_version)) && cJSON_IsNumber(baud) &&
                 cJSON_IsString(image_path) && cJSON_IsNumber(image_length) && cJSON_IsString(image_sha) &&
                 strcmp(image_path->valuestring, "/dongle_rcp/mg24.gbl") == 0 &&
                 image_length->valuedouble > 0 && image_length->valuedouble <= 640 * 1024 &&
                 image_length->valuedouble == image_length->valueint && baud->valuedouble == baud->valueint &&
                 strcmp(version->valuestring, TARGET_VERSION) == 0 && baud->valuedouble == TARGET_BAUD &&
                 sha256_valid(image_sha->valuestring);
    if (valid) {
        metadata->image_length = (size_t)image_length->valuedouble;
        metadata->expected_baud = (uint32_t)baud->valuedouble;
        metadata->force_update = cJSON_IsTrue(forced);
        strcpy(metadata->package_id, package_id->valuestring);
        strcpy(metadata->update_id, update_id->valuestring);
        strcpy(metadata->firmware_version, version->valuestring);
        strcpy(metadata->image_sha256, image_sha->valuestring);
        ESP_LOGI(TAG, "Recovery package %s update %s: %s, %u bytes, SHA-256 %s",
                 metadata->package_id, metadata->update_id, metadata->force_update ? "+RCP authorized" : "standard recovery",
                 (unsigned)metadata->image_length, metadata->image_sha256);
    }
    cJSON_Delete(root);
    free(json);
    if (!valid) {
        ESP_LOGE(TAG, "Recovery metadata contract invalid (schema/package/update/authorization/version/baud/path/length/SHA)");
    }
    return valid ? ESP_OK : ESP_ERR_INVALID_ARG;
}

static __attribute__((noinline)) esp_err_t validate_staged_image(const recovery_metadata_t *metadata)
{
    FILE *file = fopen(IMAGE_PATH, "rb");
    if (file == NULL) {
        return ESP_ERR_NOT_FOUND;
    }
    uint8_t header[4];
    uint8_t *buffer = malloc(HASH_BUFFER_SIZE);
    uint8_t actual_hash[32];
    if (buffer == NULL) {
        fclose(file);
        ESP_LOGE(TAG, "Recovery GBL hash buffer allocation failed");
        return ESP_ERR_NO_MEM;
    }
    if (fread(header, 1, sizeof(header), file) != sizeof(header) ||
        ((uint32_t)header[0] | ((uint32_t)header[1] << 8) | ((uint32_t)header[2] << 16) |
         ((uint32_t)header[3] << 24)) != GBL_HEADER_TAG) {
        ESP_LOGE(TAG, "Recovery GBL header validation failed (expected 0x%08" PRIx32 ")", GBL_HEADER_TAG);
        free(buffer);
        fclose(file);
        return ESP_ERR_INVALID_RESPONSE;
    }
    /* The package metadata describes and hashes the complete GBL, including
     * the four-byte Gecko header just validated above. */
    rewind(file);
    mbedtls_sha256_context sha;
    mbedtls_sha256_init(&sha);
    int hash_error = mbedtls_sha256_starts(&sha, 0);
    size_t total = 0;
    while (hash_error == 0) {
        size_t read = fread(buffer, 1, HASH_BUFFER_SIZE, file);
        if (read > 0) {
            total += read;
            hash_error = mbedtls_sha256_update(&sha, buffer, read);
        }
        if (read < HASH_BUFFER_SIZE) {
            if (ferror(file)) {
                hash_error = -1;
            }
            break;
        }
    }
    if (hash_error == 0) {
        hash_error = mbedtls_sha256_finish(&sha, actual_hash);
    }
    mbedtls_sha256_free(&sha);
    fclose(file);
    free(buffer);
    if (hash_error != 0) {
        ESP_LOGE(TAG, "Recovery GBL SHA-256 calculation failed: %d", hash_error);
        return ESP_ERR_INVALID_CRC;
    }
    if (total != metadata->image_length) {
        ESP_LOGE(TAG, "Recovery GBL length mismatch: actual %u, metadata %u",
                 (unsigned)total, (unsigned)metadata->image_length);
        return ESP_ERR_INVALID_CRC;
    }
    char actual_sha256[65];
    sha256_to_hex(actual_hash, actual_sha256);
    if (!sha256_matches(actual_hash, metadata->image_sha256)) {
        ESP_LOGE(TAG, "Recovery GBL SHA-256 mismatch: actual %s, metadata %s",
                 actual_sha256, metadata->image_sha256);
        return ESP_ERR_INVALID_CRC;
    }
    ESP_LOGI(TAG, "Recovery GBL integrity verified: %u bytes, SHA-256 %s",
             (unsigned)total, actual_sha256);
    return ESP_OK;
}

static esp_err_t read_text(nvs_handle_t handle, const char *key, char *value, size_t capacity, bool required)
{
    size_t length = capacity;
    esp_err_t error = nvs_get_str(handle, key, value, &length);
    if (error == ESP_ERR_NVS_NOT_FOUND && !required) {
        value[0] = '\0';
        return ESP_OK;
    }
    return error == ESP_OK && length > 0 && length <= capacity ? ESP_OK :
           (error == ESP_OK ? ESP_ERR_INVALID_SIZE : error);
}

static esp_err_t load_state(recovery_state_t *state)
{
    memset(state, 0, sizeof(*state));
    nvs_handle_t handle;
    esp_err_t error = nvs_open(NVS_NAMESPACE, NVS_READONLY, &handle);
    if (error == ESP_ERR_NVS_NOT_FOUND) {
        return ESP_OK;
    }
    if (error != ESP_OK) {
        return error;
    }
    uint8_t schema;
    error = nvs_get_u8(handle, NVS_SCHEMA, &schema);
    if (error == ESP_ERR_NVS_NOT_FOUND) {
        nvs_close(handle);
        return ESP_OK;
    }
    if (error == ESP_OK && schema != 1) {
        error = ESP_ERR_INVALID_VERSION;
    }
    if (error == ESP_OK) error = read_text(handle, NVS_PACKAGE_ID, state->package_id, sizeof(state->package_id), true);
    if (error == ESP_OK) error = read_text(handle, NVS_UPDATE_ID, state->update_id, sizeof(state->update_id), true);
    if (error == ESP_OK) error = read_text(handle, NVS_TARGET_SHA, state->target_sha256, sizeof(state->target_sha256), true);
    if (error == ESP_OK) error = read_text(handle, NVS_TARGET_VERSION, state->target_version, sizeof(state->target_version), true);
    if (error == ESP_OK) error = nvs_get_u32(handle, NVS_TARGET_BAUD, &state->target_baud);
    uint8_t value;
    if (error == ESP_OK) error = nvs_get_u8(handle, NVS_IN_PROGRESS, &value), state->in_progress = value != 0;
    if (error == ESP_OK) error = nvs_get_u8(handle, NVS_ATTEMPTS, &state->attempts);
    if (error == ESP_OK) error = nvs_get_u8(handle, NVS_FAILURES, &state->failures);
    if (error == ESP_OK) error = nvs_get_u8(handle, NVS_INSTALLED, &value), state->installed = value != 0;
    if (error == ESP_OK) error = nvs_get_u8(handle, NVS_AUTH_CONSUMED, &value), state->authorization_consumed = value != 0;
    if (error == ESP_OK) error = read_text(handle, NVS_VERIFIED_SHA, state->verified_sha256, sizeof(state->verified_sha256), false);
    if (error == ESP_OK) error = read_text(handle, NVS_VERIFIED_VERSION, state->verified_version, sizeof(state->verified_version), false);
    if (error == ESP_OK) error = nvs_get_u32(handle, NVS_VERIFIED_BAUD, &state->verified_baud);
    nvs_close(handle);
    state->present = error == ESP_OK;
    return error;
}

static esp_err_t save_state(const recovery_state_t *state)
{
    nvs_handle_t handle;
    esp_err_t error = nvs_open(NVS_NAMESPACE, NVS_READWRITE, &handle);
    if (error != ESP_OK) {
        return error;
    }
    error = nvs_set_u8(handle, NVS_SCHEMA, 1);
    if (error == ESP_OK) error = nvs_set_str(handle, NVS_PACKAGE_ID, state->package_id);
    if (error == ESP_OK) error = nvs_set_str(handle, NVS_UPDATE_ID, state->update_id);
    if (error == ESP_OK) error = nvs_set_str(handle, NVS_TARGET_SHA, state->target_sha256);
    if (error == ESP_OK) error = nvs_set_str(handle, NVS_TARGET_VERSION, state->target_version);
    if (error == ESP_OK) error = nvs_set_u32(handle, NVS_TARGET_BAUD, state->target_baud);
    if (error == ESP_OK) error = nvs_set_u8(handle, NVS_IN_PROGRESS, state->in_progress);
    if (error == ESP_OK) error = nvs_set_u8(handle, NVS_ATTEMPTS, state->attempts);
    if (error == ESP_OK) error = nvs_set_u8(handle, NVS_FAILURES, state->failures);
    if (error == ESP_OK) error = nvs_set_u8(handle, NVS_INSTALLED, state->installed);
    if (error == ESP_OK) error = nvs_set_u8(handle, NVS_AUTH_CONSUMED, state->authorization_consumed);
    if (error == ESP_OK) error = nvs_set_str(handle, NVS_VERIFIED_SHA, state->verified_sha256);
    if (error == ESP_OK) error = nvs_set_str(handle, NVS_VERIFIED_VERSION, state->verified_version);
    if (error == ESP_OK) error = nvs_set_u32(handle, NVS_VERIFIED_BAUD, state->verified_baud);
    if (error == ESP_OK) error = nvs_commit(handle);
    nvs_close(handle);
    return error;
}

static void set_target(recovery_state_t *state, const recovery_metadata_t *metadata)
{
    if (state->present && strcmp(state->package_id, metadata->package_id) == 0 &&
        strcmp(state->update_id, metadata->update_id) == 0 && strcmp(state->target_sha256, metadata->image_sha256) == 0) {
        return;
    }
    memset(state, 0, sizeof(*state));
    state->present = true;
    strcpy(state->package_id, metadata->package_id);
    strcpy(state->update_id, metadata->update_id);
    strcpy(state->target_sha256, metadata->image_sha256);
    strcpy(state->target_version, metadata->firmware_version);
    state->target_baud = metadata->expected_baud;
    ESP_LOGI(TAG, "New target package %s; recovery retry state reset", metadata->package_id);
}

static bool semver(const char *text, unsigned int *major, unsigned int *minor, unsigned int *patch)
{
    for (const char *cursor = text; *cursor != '\0'; cursor++) {
        if (*cursor < '0' || *cursor > '9') continue;
        char *end;
        unsigned long a = strtoul(cursor, &end, 10);
        if (*end != '.') continue;
        unsigned long b = strtoul(end + 1, &end, 10);
        if (*end != '.') continue;
        unsigned long c = strtoul(end + 1, &end, 10);
        if (a <= UINT_MAX && b <= UINT_MAX && c <= UINT_MAX) {
            *major = (unsigned int)a;
            *minor = (unsigned int)b;
            *patch = (unsigned int)c;
            return true;
        }
    }
    return false;
}

static int version_compare(const char *left, const char *right)
{
    unsigned int a, b, c, x, y, z;
    if (!semver(left, &a, &b, &c) || !semver(right, &x, &y, &z)) return 0;
    if (a != x) return a < x ? -1 : 1;
    if (b != y) return b < y ? -1 : 1;
    if (c != z) return c < z ? -1 : 1;
    return 0;
}

static bool target_verified(const recovery_metadata_t *metadata, uint32_t baud, const char *version)
{
    return baud == metadata->expected_baud && version_compare(version, metadata->firmware_version) == 0;
}

static bool known_older(const recovery_metadata_t *metadata, const char *version)
{
    unsigned int major, minor, patch, target_major, target_minor, target_patch;
    if (strncmp(version, "SL-OPENTHREAD/", strlen("SL-OPENTHREAD/")) != 0 ||
        !semver(version, &major, &minor, &patch) || !semver(metadata->firmware_version, &target_major, &target_minor, &target_patch)) {
        return false;
    }
    return major == target_major && minor == target_minor && patch < target_patch;
}

static void record_observation(recovery_state_t *state, const recovery_metadata_t *metadata, uint32_t baud,
                               const char *version, bool target_image, bool reset_retries)
{
    state->in_progress = false;
    state->installed = true;
    state->authorization_consumed = true;
    state->verified_baud = baud;
    strncpy(state->verified_version, version, sizeof(state->verified_version) - 1);
    state->verified_version[sizeof(state->verified_version) - 1] = '\0';
    if (target_image) strcpy(state->verified_sha256, metadata->image_sha256);
    else state->verified_sha256[0] = '\0';
    if (reset_retries) {
        state->attempts = 0;
        state->failures = 0;
    }
}

static esp_err_t begin_attempt(recovery_state_t *state)
{
    if (state->attempts >= MAX_ATTEMPTS) return ESP_ERR_INVALID_STATE;
    state->attempts++;
    state->in_progress = true;
    state->installed = false;
    return save_state(state);
}

static void fail_attempt(recovery_state_t *state)
{
    state->in_progress = false;
    if (state->failures < UINT8_MAX) state->failures++;
    esp_err_t error = save_state(state);
    if (error != ESP_OK) ESP_LOGE(TAG, "Could not persist MG24 failure state: %s", esp_err_to_name(error));
}

static void log_recovery_runtime(const char *phase)
{
    UBaseType_t high_water_mark = uxTaskGetStackHighWaterMark(NULL);
    bool heap_ok = heap_caps_check_integrity_all(false);
    ESP_LOGI(TAG, "Recovery runtime %s: main-task stack high-water=%u bytes, heap integrity=%s",
             phase, (unsigned)(high_water_mark * sizeof(StackType_t)), heap_ok ? "ok" : "CORRUPT");
}

esp_err_t dongle_m_rcp_startup(uint32_t *baud_rate)
{
    if (baud_rate == NULL) return ESP_ERR_INVALID_ARG;
#if CONFIG_ESP_BR_DONGLE_M_RCP_RECOVERY_RESET
    ESP_LOGW(TAG, "Engineering recovery reset is enabled; clearing only the Dongle-M RCP namespace");
    esp_err_t reset_error = dongle_m_rcp_recovery_reset();
    if (reset_error != ESP_OK) return reset_error;
#endif
    char version[96] = {0};
    uint32_t detected_baud = 0;
    esp_err_t probe_error = dongle_m_rcp_probe_version(&detected_baud, version, sizeof(version));
    log_recovery_runtime("after initial Spinel detection");
#if !CONFIG_ESP_BR_DONGLE_M_RCP_RECOVERY_RUNTIME
    /* New candidates are upgraded from public v2.4.1 (or earlier), which has
     * no staged RCP partition or transaction state. Preserve the historical
     * recovery implementation below, but do not read staged metadata or enter
     * the MG24 bootloader in this candidate. */
    if (probe_error == ESP_OK) {
        *baud_rate = detected_baud;
        ESP_LOGI(TAG, "Retaining detected MG24 RCP at %" PRIu32 "; staged recovery is inactive", detected_baud);
        return ESP_OK;
    }
    dongle_m_led_start_rcp_fault();
    return probe_error;
#endif
    recovery_state_t state;
    esp_err_t state_error = load_state(&state);
    recovery_metadata_t metadata;
    esp_err_t metadata_error = read_metadata(&metadata);
    if (metadata_error == ESP_OK) metadata_error = validate_staged_image(&metadata);
    log_recovery_runtime("after staged package validation");
    if (probe_error == ESP_OK) {
        *baud_rate = detected_baud;
        if (metadata_error != ESP_OK || state_error != ESP_OK) {
            ESP_LOGW(TAG, "Retaining compatible MG24 %s at %" PRIu32 "; package/state is not usable (%s / %s)",
                     version, detected_baud, esp_err_to_name(metadata_error), esp_err_to_name(state_error));
            return ESP_OK;
        }
        set_target(&state, &metadata);
        bool exact_target = target_verified(&metadata, detected_baud, version);
        bool upgrade_requested = metadata.force_update && known_older(&metadata, version);
        if (metadata.force_update && upgrade_requested) {
            ESP_LOGI(TAG, "+RCP authorization: eligible older RCP %s may be upgraded to %s", version, TARGET_VERSION);
        } else if (metadata.force_update) {
            ESP_LOGI(TAG, "+RCP authorization consumed without flashing: RCP %s is newer, custom, or already target", version);
        } else {
            ESP_LOGI(TAG, "Standard package: retaining compatible RCP %s at %" PRIu32, version, detected_baud);
        }
        if (upgrade_requested && state.attempts < MAX_ATTEMPTS) {
            if (begin_attempt(&state) == ESP_OK) {
                esp_err_t update_error = dongle_m_rcp_update_from_storage();
                if (update_error == ESP_OK) {
                    char verified_version[96] = {0};
                    uint32_t verified_baud = 0;
                    if (dongle_m_rcp_probe_version(&verified_baud, verified_version, sizeof(verified_version)) == ESP_OK &&
                        target_verified(&metadata, verified_baud, verified_version)) {
                        record_observation(&state, &metadata, verified_baud, verified_version, true, true);
                        (void)save_state(&state);
                        *baud_rate = verified_baud;
                        return ESP_OK;
                    }
                    update_error = ESP_ERR_INVALID_RESPONSE;
                }
                fail_attempt(&state);
                ESP_LOGE(TAG, "Optional MG24 upgrade failed: %s", esp_err_to_name(update_error));
            } else {
                ESP_LOGE(TAG, "Optional MG24 upgrade not started because its attempt state could not be persisted");
            }
            /* A failed optional upgrade may have left the old RCP usable. Probe
             * again and keep it without resetting its exhausted retry count. */
            if (dongle_m_rcp_probe_version(&detected_baud, version, sizeof(version)) == ESP_OK) {
                record_observation(&state, &metadata, detected_baud, version, false, false);
                state.authorization_consumed = false;
                (void)save_state(&state);
                *baud_rate = detected_baud;
                return ESP_OK;
            }
            dongle_m_led_start_rcp_fault();
            return ESP_ERR_INVALID_RESPONSE;
        }
        if (upgrade_requested && state.attempts >= MAX_ATTEMPTS) {
            ESP_LOGE(TAG, "Optional MG24 upgrade retry budget exhausted; retaining the compatible RCP");
            record_observation(&state, &metadata, detected_baud, version, exact_target, false);
        } else {
            record_observation(&state, &metadata, detected_baud, version, exact_target, true);
        }
        esp_err_t save_error = save_state(&state);
        if (save_error != ESP_OK) ESP_LOGE(TAG, "Could not persist verified MG24 state: %s", esp_err_to_name(save_error));
        return ESP_OK;
    }

    if (metadata_error != ESP_OK) {
        ESP_LOGE(TAG, "No compatible MG24 and no valid staged recovery package: %s", esp_err_to_name(metadata_error));
        dongle_m_led_start_rcp_fault();
        return metadata_error;
    }
    if (state_error != ESP_OK) {
        ESP_LOGE(TAG, "No compatible MG24; refusing automatic recovery without readable persistent state: %s",
                 esp_err_to_name(state_error));
        dongle_m_led_start_rcp_fault();
        return state_error;
    }
    set_target(&state, &metadata);
    if (state.attempts >= MAX_ATTEMPTS) {
        ESP_LOGE(TAG, "MG24 recovery retry budget exhausted for package %s; use the explicit reset diagnostic", metadata.package_id);
        dongle_m_led_start_rcp_fault();
        return ESP_ERR_INVALID_STATE;
    }
    if (begin_attempt(&state) != ESP_OK) {
        ESP_LOGE(TAG, "Could not persist MG24 recovery attempt before destructive bootloader entry");
        dongle_m_led_start_rcp_fault();
        return ESP_FAIL;
    }
    esp_err_t update_error = dongle_m_rcp_update_from_storage();
    log_recovery_runtime("after recovery updater");
    if (update_error == ESP_OK &&
        dongle_m_rcp_probe_version(&detected_baud, version, sizeof(version)) == ESP_OK &&
        target_verified(&metadata, detected_baud, version)) {
        record_observation(&state, &metadata, detected_baud, version, true, true);
        esp_err_t save_error = save_state(&state);
        if (save_error != ESP_OK) ESP_LOGE(TAG, "MG24 recovery succeeded but completion state was not persisted: %s",
                                           esp_err_to_name(save_error));
        *baud_rate = detected_baud;
        return ESP_OK;
    }
    fail_attempt(&state);
    ESP_LOGE(TAG, "MG24 automatic recovery failed: %s (%u/%u attempts used)", esp_err_to_name(update_error),
             state.attempts, MAX_ATTEMPTS);
    dongle_m_led_start_rcp_fault();
    return update_error == ESP_OK ? ESP_ERR_INVALID_RESPONSE : update_error;
}

esp_err_t dongle_m_rcp_recovery_reset(void)
{
    nvs_handle_t handle;
    esp_err_t error = nvs_open(NVS_NAMESPACE, NVS_READWRITE, &handle);
    if (error == ESP_ERR_NVS_NOT_FOUND) return ESP_OK;
    if (error != ESP_OK) return error;
    error = nvs_erase_all(handle);
    if (error == ESP_OK) error = nvs_commit(handle);
    nvs_close(handle);
    return error;
}

#else

esp_err_t dongle_m_rcp_startup(uint32_t *baud_rate)
{
    (void)baud_rate;
    return ESP_ERR_NOT_SUPPORTED;
}

esp_err_t dongle_m_rcp_recovery_reset(void)
{
    return ESP_ERR_NOT_SUPPORTED;
}

#endif
