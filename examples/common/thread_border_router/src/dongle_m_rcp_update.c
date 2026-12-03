/* SPDX-License-Identifier: CC0-1.0 */

#include "dongle_m_rcp_update.h"

#include <inttypes.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "sdkconfig.h"

#if CONFIG_ESP_BR_BOARD_SONOFF_DONGLE_M

#include "cJSON.h"
#include "driver/uart.h"
#include "esp_log.h"
#include "esp_spiffs.h"
#include "mbedtls/sha256.h"

#include "dongle_m_led.h"
#include "dongle_m_embedded_rcp.h"
#include "dongle_m_rcp_bootloader.h"
#include "dongle_m_rcp_probe.h"
#include "freertos/FreeRTOS.h"

#define TAG "dongle_m_rcp_update"
#define DONGLE_M_RCP_STORAGE_PREFIX "/rcp_fw/dongle_rcp"
#define DONGLE_M_RCP_METADATA_PATH DONGLE_M_RCP_STORAGE_PREFIX "/metadata.json"
#define DONGLE_M_RCP_IMAGE_PATH DONGLE_M_RCP_STORAGE_PREFIX "/mg24.gbl"
#define DONGLE_M_RCP_METADATA_MAX 2048
#define DONGLE_M_RCP_HASH_BUFFER_SIZE 512
#define DONGLE_M_RCP_GBL_HEADER_TAG 0x03a617ebU
#define DONGLE_M_RCP_EXPECTED_VERSION "2.4.4"
#define DONGLE_M_RCP_EXPECTED_BAUD 115200

static bool s_storage_mounted;

typedef struct {
    size_t image_length;
    char image_sha256[65];
    char firmware_version[32];
    uint32_t expected_baud;
} dongle_m_rcp_metadata_t;

static bool sha256_is_valid(const char *value)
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

static bool sha256_matches_hex(const uint8_t hash[32], const char expected[65])
{
    uint8_t mismatch = 0;

    for (size_t index = 0; index < 32; index++) {
        char high = expected[index * 2];
        char low = expected[index * 2 + 1];
        uint8_t expected_byte;
        high = (high >= 'A' && high <= 'F') ? (char)(high + ('a' - 'A')) : high;
        low = (low >= 'A' && low <= 'F') ? (char)(low + ('a' - 'A')) : low;
        expected_byte = (uint8_t)((high <= '9' ? high - '0' : high - 'a' + 10) << 4);
        expected_byte |= (uint8_t)(low <= '9' ? low - '0' : low - 'a' + 10);
        mismatch |= hash[index] ^ expected_byte;
    }
    return mismatch == 0;
}

static __attribute__((noinline)) esp_err_t read_metadata(dongle_m_rcp_metadata_t *metadata)
{
    char *json = NULL;
    cJSON *root = NULL;
    const cJSON *schema;
    const cJSON *version;
    const cJSON *baud;
    const cJSON *image_path;
    const cJSON *image_length;
    const cJSON *image_sha256;
    FILE *file;
    size_t length;
    esp_err_t error = ESP_FAIL;

    file = fopen(DONGLE_M_RCP_METADATA_PATH, "rb");
    if (file == NULL) {
        ESP_LOGE(TAG, "Missing staged RCP metadata: %s", DONGLE_M_RCP_METADATA_PATH);
        return ESP_ERR_NOT_FOUND;
    }
    json = malloc(DONGLE_M_RCP_METADATA_MAX + 1);
    if (json == NULL) {
        fclose(file);
        ESP_LOGE(TAG, "RCP metadata buffer allocation failed");
        return ESP_ERR_NO_MEM;
    }
    length = fread(json, 1, DONGLE_M_RCP_METADATA_MAX, file);
    if (ferror(file) || (!feof(file) && length == DONGLE_M_RCP_METADATA_MAX)) {
        ESP_LOGE(TAG, "RCP metadata is too large or unreadable");
        goto cleanup;
    }
    json[length] = '\0';
    root = cJSON_ParseWithLength(json, length);
    if (root == NULL) {
        ESP_LOGE(TAG, "RCP metadata is not valid JSON");
        goto cleanup;
    }
    schema = cJSON_GetObjectItemCaseSensitive(root, "schema_version");
    version = cJSON_GetObjectItemCaseSensitive(root, "firmware_version");
    baud = cJSON_GetObjectItemCaseSensitive(root, "expected_uart_baud");
    image_path = cJSON_GetObjectItemCaseSensitive(root, "image_path");
    image_length = cJSON_GetObjectItemCaseSensitive(root, "image_length");
    image_sha256 = cJSON_GetObjectItemCaseSensitive(root, "image_sha256");
    if (!cJSON_IsNumber(schema) || schema->valuedouble != 1 || !cJSON_IsString(version) || !cJSON_IsNumber(baud) ||
        !cJSON_IsString(image_path) || !cJSON_IsNumber(image_length) || !cJSON_IsString(image_sha256) ||
        strcmp(image_path->valuestring, "/dongle_rcp/mg24.gbl") != 0 || image_length->valuedouble <= 0 ||
        image_length->valuedouble > 640 * 1024 || image_length->valuedouble != image_length->valueint ||
        baud->valuedouble != baud->valueint || !sha256_is_valid(image_sha256->valuestring)) {
        ESP_LOGE(TAG, "RCP metadata has missing or unsafe fields");
        goto cleanup;
    }
    if (strcmp(version->valuestring, DONGLE_M_RCP_EXPECTED_VERSION) != 0 ||
        baud->valuedouble != DONGLE_M_RCP_EXPECTED_BAUD) {
        ESP_LOGE(TAG, "RCP metadata version/baud is not the explicitly configured target");
        error = ESP_ERR_NOT_SUPPORTED;
        goto cleanup;
    }
    if (strlen(version->valuestring) >= sizeof(metadata->firmware_version)) {
        ESP_LOGE(TAG, "RCP metadata firmware version is too long");
        goto cleanup;
    }
    metadata->image_length = (size_t)image_length->valuedouble;
    metadata->expected_baud = (uint32_t)baud->valuedouble;
    strcpy(metadata->firmware_version, version->valuestring);
    strcpy(metadata->image_sha256, image_sha256->valuestring);
    error = ESP_OK;

cleanup:
    cJSON_Delete(root);
    free(json);
    fclose(file);
    return error;
}

static __attribute__((noinline)) esp_err_t validate_image(const dongle_m_rcp_metadata_t *metadata)
{
    FILE *file;
    uint8_t *buffer = NULL;
    uint8_t actual_hash[32];
    uint8_t header[4];
    mbedtls_sha256_context sha;
    size_t total = 0;
    int hash_error = 0;
    esp_err_t error = ESP_FAIL;

    file = fopen(DONGLE_M_RCP_IMAGE_PATH, "rb");
    if (file == NULL) {
        ESP_LOGE(TAG, "Missing staged MG24 GBL: %s", DONGLE_M_RCP_IMAGE_PATH);
        return ESP_ERR_NOT_FOUND;
    }
    buffer = malloc(DONGLE_M_RCP_HASH_BUFFER_SIZE);
    if (buffer == NULL) {
        fclose(file);
        ESP_LOGE(TAG, "RCP image hash buffer allocation failed");
        return ESP_ERR_NO_MEM;
    }
    if (fread(header, 1, sizeof(header), file) != sizeof(header) ||
        ((uint32_t)header[0] | ((uint32_t)header[1] << 8) | ((uint32_t)header[2] << 16) | ((uint32_t)header[3] << 24)) !=
            DONGLE_M_RCP_GBL_HEADER_TAG) {
        ESP_LOGE(TAG, "Staged MG24 image lacks the expected Gecko GBL header tag");
        goto cleanup_file;
    }
    rewind(file);
    mbedtls_sha256_init(&sha);
    hash_error = mbedtls_sha256_starts(&sha, 0);
    while (hash_error == 0) {
        size_t read = fread(buffer, 1, DONGLE_M_RCP_HASH_BUFFER_SIZE, file);
        if (read > 0) {
            total += read;
            hash_error = mbedtls_sha256_update(&sha, buffer, read);
        }
        if (read < DONGLE_M_RCP_HASH_BUFFER_SIZE) {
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
    if (hash_error != 0 || total != metadata->image_length || !sha256_matches_hex(actual_hash, metadata->image_sha256)) {
        ESP_LOGE(TAG, "Staged MG24 image length or SHA-256 does not match metadata");
        error = ESP_ERR_INVALID_CRC;
        goto cleanup_file;
    }
    ESP_LOGI(TAG, "Verified staged MG24 GBL: %u bytes, target %s at %" PRIu32 " baud", (unsigned)total,
             metadata->firmware_version, metadata->expected_baud);
    error = ESP_OK;

cleanup_file:
    free(buffer);
    fclose(file);
    return error;
}

static size_t file_reader(void *context, uint8_t *data, size_t length)
{
    return fread(data, 1, length, (FILE *)context);
}

static int uart_reader(void *context, uint8_t *byte, uint32_t timeout_ms)
{
    int read;
    (void)context;
    read = uart_read_bytes(CONFIG_ESP_BR_RCP_UART_PORT, byte, 1, pdMS_TO_TICKS(timeout_ms));
    return read < 0 ? -1 : read;
}

static bool uart_writer(void *context, const uint8_t *data, size_t length)
{
    (void)context;
    return uart_write_bytes(CONFIG_ESP_BR_RCP_UART_PORT, (const char *)data, length) == (int)length &&
           uart_wait_tx_done(CONFIG_ESP_BR_RCP_UART_PORT, pdMS_TO_TICKS(1000)) == ESP_OK;
}

esp_err_t dongle_m_rcp_update_from_embedded(void)
{
    const dongle_m_embedded_rcp_t *bundle = dongle_m_embedded_rcp_get();
    dongle_m_embedded_rcp_reader_t embedded_reader;
    dongle_m_xmodem_reader_t reader;
    dongle_m_xmodem_io_t io = {.context = NULL, .read_byte = uart_reader, .write = uart_writer};
    const uint8_t upload_option = '1';
    esp_err_t error;
    bool bootloader_entered = false;

    /* Validate before touching GPIO12, reset, or UART1.  The manager also
     * validates before consuming its durable attempt, so an image can never
     * be transferred merely because this backend was reached accidentally. */
    if (bundle == NULL || bundle->data == NULL || bundle->length == 0) return ESP_ERR_NOT_FOUND;
    error = dongle_m_embedded_rcp_validate();
    if (error != ESP_OK) return error;

    dongle_m_embedded_rcp_reader_init(&embedded_reader, bundle);
    reader.context = &embedded_reader;
    reader.read = dongle_m_embedded_rcp_reader_read;

    error = dongle_m_rcp_bootloader_enter();
    if (error != ESP_OK) return error;
    bootloader_entered = true;
    (void)uart_flush_input(CONFIG_ESP_BR_RCP_UART_PORT);
    if (uart_write_bytes(CONFIG_ESP_BR_RCP_UART_PORT, (const char *)&upload_option, 1) != 1 ||
        uart_wait_tx_done(CONFIG_ESP_BR_RCP_UART_PORT, pdMS_TO_TICKS(1000)) != ESP_OK) {
        error = ESP_FAIL;
    } else {
        dongle_m_led_start_rcp_update();
        error = dongle_m_xmodem_transfer(&io, &reader, bundle->length);
        dongle_m_led_stop_rcp_update();
    }

    /* Always return the MG24 to application mode and surrender UART1 before
     * the manager's post-install probe. */
    if (bootloader_entered) {
        esp_err_t exit_error = dongle_m_rcp_bootloader_exit();
        if (error == ESP_OK) error = exit_error;
    }
    if (error != ESP_OK) dongle_m_led_start_rcp_fault();
    return error;
}

esp_err_t dongle_m_rcp_storage_mount(void)
{
    if (s_storage_mounted) {
        return ESP_OK;
    }
    const esp_vfs_spiffs_conf_t storage = {
        .base_path = "/rcp_fw",
        .partition_label = "rcp_fw",
        .max_files = 4,
        .format_if_mount_failed = false,
    };
    esp_err_t error = esp_vfs_spiffs_register(&storage);
    if (error == ESP_OK) {
        s_storage_mounted = true;
    } else if (error == ESP_ERR_INVALID_STATE || error == ESP_ERR_NOT_FOUND) {
        /* A raw ESP32 host image deliberately leaves rcp_fw unformatted. It
         * is a valid no-package state; DMPKG1 flashing formats/populates this
         * partition before the controller starts. */
        ESP_LOGW(TAG, "No staged rcp_fw package is mounted (%s)", esp_err_to_name(error));
        return ESP_OK;
    }
    return error;
}

esp_err_t dongle_m_rcp_update_from_storage(void)
{
    dongle_m_rcp_metadata_t metadata;
    dongle_m_xmodem_io_t io = {.context = NULL, .read_byte = uart_reader, .write = uart_writer};
    dongle_m_xmodem_reader_t reader;
    FILE *image = NULL;
    uint8_t upload_option = '1';
    uint32_t detected_baud = 0;
    char ncp_version[96] = {0};
    esp_err_t error;
    error = dongle_m_rcp_storage_mount();
    if (error != ESP_OK) {
        ESP_LOGE(TAG, "Cannot mount staged RCP storage: %s", esp_err_to_name(error));
        return error;
    }
    error = read_metadata(&metadata);
    if (error == ESP_OK) {
        error = validate_image(&metadata);
    }
    if (error != ESP_OK) {
        goto cleanup_storage;
    }
    image = fopen(DONGLE_M_RCP_IMAGE_PATH, "rb");
    if (image == NULL) {
        error = ESP_ERR_NOT_FOUND;
        goto cleanup_storage;
    }
    reader.context = image;
    reader.read = file_reader;
    error = dongle_m_rcp_bootloader_enter();
    if (error == ESP_OK) {
        size_t pending = 0;
        esp_err_t flush_error = uart_get_buffered_data_len(CONFIG_ESP_BR_RCP_UART_PORT, &pending);
        ESP_LOGI(TAG, "Preparing XMODEM upload: UART%d buffered bytes before flush=%u (query=%s)",
                 CONFIG_ESP_BR_RCP_UART_PORT, (unsigned int)pending, esp_err_to_name(flush_error));
        (void)uart_flush_input(CONFIG_ESP_BR_RCP_UART_PORT);
        pending = 0;
        flush_error = uart_get_buffered_data_len(CONFIG_ESP_BR_RCP_UART_PORT, &pending);
        ESP_LOGI(TAG, "Preparing XMODEM upload: UART%d buffered bytes after flush=%u (query=%s)",
                 CONFIG_ESP_BR_RCP_UART_PORT, (unsigned int)pending, esp_err_to_name(flush_error));
        ESP_LOGI(TAG, "Selecting Gecko upload option: sending ASCII '1' (0x31)");
        int written = uart_write_bytes(CONFIG_ESP_BR_RCP_UART_PORT, (const char *)&upload_option, 1);
        esp_err_t tx_error = written == 1 ? uart_wait_tx_done(CONFIG_ESP_BR_RCP_UART_PORT, pdMS_TO_TICKS(1000)) : ESP_FAIL;
        ESP_LOGI(TAG, "Gecko upload option write: bytes=%d tx_wait=%s", written, esp_err_to_name(tx_error));
        if (written != 1 || tx_error != ESP_OK) {
            error = ESP_FAIL;
        }
    }
    if (error == ESP_OK) {
        dongle_m_led_start_rcp_update();
        error = dongle_m_xmodem_transfer(&io, &reader, metadata.image_length);
    }
    fclose(image);
    /* Exit also de-selects boot mode, resets into the new application, releases UART1 and restores GPIO12. */
    if (dongle_m_rcp_bootloader_exit() != ESP_OK && error == ESP_OK) {
        error = ESP_FAIL;
    }
    dongle_m_led_stop_rcp_update();
    if (error != ESP_OK) {
        ESP_LOGE(TAG, "MG24 XMODEM update failed: %s", esp_err_to_name(error));
        dongle_m_led_start_rcp_fault();
        goto cleanup_storage;
    }
    error = dongle_m_rcp_probe_version(&detected_baud, ncp_version, sizeof(ncp_version));
    if (error != ESP_OK || detected_baud != metadata.expected_baud || ncp_version[0] == '\0') {
        ESP_LOGE(TAG, "MG24 post-update Spinel verification failed (expected baud=%" PRIu32 ", detected baud=%" PRIu32 ", NCP: %s)",
                 metadata.expected_baud, detected_baud, ncp_version[0] != '\0' ? ncp_version : "<none>");
        dongle_m_led_start_rcp_fault();
        error = error == ESP_OK ? ESP_ERR_INVALID_RESPONSE : error;
        goto cleanup_storage;
    }
    ESP_LOGI(TAG, "MG24 update verified: Spinel responded at %" PRIu32 " baud (NCP: %s)", detected_baud, ncp_version);

cleanup_storage:
    return error;
}

#else

esp_err_t dongle_m_rcp_update_from_embedded(void)
{
    return ESP_ERR_NOT_SUPPORTED;
}

esp_err_t dongle_m_rcp_storage_mount(void)
{
    return ESP_ERR_NOT_SUPPORTED;
}

esp_err_t dongle_m_rcp_update_from_storage(void)
{
    return ESP_ERR_NOT_SUPPORTED;
}

#endif
