/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: CC0-1.0
 */

#include "dongle_m_rcp_probe.h"

#include <inttypes.h>
#include <stdbool.h>
#include <stddef.h>
#include <string.h>

#include "driver/uart.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "nvs.h"
#include "sdkconfig.h"

#include "dongle_m_rcp_bootloader.h"
#include "dongle_m_rcp_update.h"

#if CONFIG_ESP_BR_BOARD_SONOFF_DONGLE

/* This small, self-contained Spinel/HDLC reader deliberately avoids taking a
 * dependency on OpenThread's private Spinel headers. It sends only property
 * reads and never drives the MG24 reset or bootloader pins. */
#define DONGLE_M_HDLC_FLAG 0x7e
#define DONGLE_M_HDLC_ESCAPE 0x7d
#define DONGLE_M_HDLC_ESCAPE_XOR 0x20
#define DONGLE_M_HDLC_GOOD_FCS 0xf0b8
#define DONGLE_M_SPINEL_HEADER_FLAG 0x80
#define DONGLE_M_SPINEL_CMD_PROP_VALUE_GET 2
#define DONGLE_M_SPINEL_CMD_PROP_VALUE_IS 6
#define DONGLE_M_SPINEL_PROP_PROTOCOL_VERSION 1
#define DONGLE_M_SPINEL_PROP_NCP_VERSION 2
#define DONGLE_M_SPINEL_PROTOCOL_MAJOR 4
#define DONGLE_M_SPINEL_PROTOCOL_MINOR 3
#define DONGLE_M_UART_BUFFER_SIZE 256
#define DONGLE_M_MAX_SPINEL_FRAME_SIZE 128
#define DONGLE_M_RESPONSE_TIMEOUT_MS 500
#define DONGLE_M_RETRIES_PER_REQUEST 2
#define DONGLE_M_DETECTION_CYCLES 2
#define DONGLE_M_SLOW_STARTUP_DELAY_MS 2000

static const char *TAG = "dongle_m_rcp_probe";

#if CONFIG_ESP_BR_DONGLE_M_BOOTLOADER_DIAGNOSTIC || CONFIG_ESP_BR_DONGLE_M_RCP_UPDATE_DIAGNOSTIC
#if CONFIG_ESP_BR_DONGLE_M_RCP_UPDATE_DIAGNOSTIC
#define DONGLE_M_DIAGNOSTIC_NVS_NAMESPACE "dongle_m"
#define DONGLE_M_DIAGNOSTIC_NVS_KEY "rcp_diag_done"

static bool diagnostic_update_completed(void)
{
    nvs_handle_t handle;
    uint8_t completed = 0;

    if (nvs_open(DONGLE_M_DIAGNOSTIC_NVS_NAMESPACE, NVS_READONLY, &handle) != ESP_OK) {
        return false;
    }
    esp_err_t error = nvs_get_u8(handle, DONGLE_M_DIAGNOSTIC_NVS_KEY, &completed);
    nvs_close(handle);
    return error == ESP_OK && completed != 0;
}

static esp_err_t mark_diagnostic_update_completed(void)
{
    nvs_handle_t handle;
    esp_err_t error = nvs_open(DONGLE_M_DIAGNOSTIC_NVS_NAMESPACE, NVS_READWRITE, &handle);
    if (error != ESP_OK) {
        return error;
    }
    error = nvs_set_u8(handle, DONGLE_M_DIAGNOSTIC_NVS_KEY, 1);
    if (error == ESP_OK) {
        error = nvs_commit(handle);
    }
    nvs_close(handle);
    return error;
}
#endif

static void run_diagnostics(void)
{
#if CONFIG_ESP_BR_DONGLE_M_BOOTLOADER_DIAGNOSTIC
    ESP_LOGW(TAG, "Temporary MG24 bootloader diagnostic enabled");
    esp_err_t bootloader_error = dongle_m_rcp_bootloader_enter();
    if (bootloader_error == ESP_OK) {
        bootloader_error = dongle_m_rcp_bootloader_exit();
    }
    if (bootloader_error != ESP_OK) {
        ESP_LOGW(TAG, "MG24 bootloader diagnostic failed: %s; continuing with normal Spinel probe",
                 esp_err_to_name(bootloader_error));
    } else {
        ESP_LOGI(TAG, "MG24 bootloader diagnostic completed; UART%d is available for Spinel probe",
                 CONFIG_ESP_BR_RCP_UART_PORT);
    }
#endif
#if CONFIG_ESP_BR_DONGLE_M_RCP_UPDATE_DIAGNOSTIC
    if (diagnostic_update_completed()) {
        ESP_LOGI(TAG, "MG24 updater diagnostic already completed; skipping repeat installation");
    } else {
        ESP_LOGW(TAG, "Temporary MG24 updater diagnostic enabled; invoking the staged updater once");
        esp_err_t update_error = dongle_m_rcp_update_from_storage();
        if (update_error != ESP_OK) {
            ESP_LOGW(TAG, "MG24 updater diagnostic failed: %s; continuing with normal Spinel probe",
                     esp_err_to_name(update_error));
        } else {
            esp_err_t marker_error = mark_diagnostic_update_completed();
            if (marker_error != ESP_OK) {
                ESP_LOGE(TAG, "MG24 updater completed but could not persist one-shot marker: %s",
                         esp_err_to_name(marker_error));
            } else {
                ESP_LOGI(TAG, "MG24 updater diagnostic completed; future restarts will skip reinstallation");
            }
        }
    }
#endif
}
#endif

typedef struct {
    uint8_t bytes[DONGLE_M_MAX_SPINEL_FRAME_SIZE];
    size_t length;
    uint16_t fcs;
    bool in_frame;
    bool escaped;
} dongle_m_hdlc_decoder_t;

static uint16_t hdlc_update_fcs(uint16_t fcs, uint8_t byte)
{
    fcs ^= byte;
    for (unsigned int bit = 0; bit < 8; bit++) {
        fcs = (fcs & 1) ? (fcs >> 1) ^ 0x8408 : fcs >> 1;
    }
    return fcs;
}

static void hdlc_decoder_reset(dongle_m_hdlc_decoder_t *decoder)
{
    decoder->length = 0;
    decoder->fcs = 0xffff;
    decoder->in_frame = true;
    decoder->escaped = false;
}

static bool spinel_read_packed_uint(const uint8_t **data, size_t *length, uint32_t *value)
{
    uint32_t result = 0;
    unsigned int shift = 0;

    while (*length > 0 && shift < 35) {
        uint8_t byte = **data;
        (*data)++;
        (*length)--;
        if (shift == 28 && (byte & 0x70) != 0) {
            return false;
        }
        result |= (uint32_t)(byte & 0x7f) << shift;
        if ((byte & 0x80) == 0) {
            *value = result;
            return true;
        }
        shift += 7;
    }
    return false;
}

static bool spinel_response_matches(const uint8_t *frame, size_t length, uint8_t tid, uint32_t property,
                                    char *ncp_version, size_t ncp_version_size)
{
    uint32_t command;
    uint32_t response_property;
    const uint8_t *data = frame;

    if (length < 3 || data[0] != (DONGLE_M_SPINEL_HEADER_FLAG | tid)) {
        return false;
    }
    data++;
    length--;
    if (!spinel_read_packed_uint(&data, &length, &command) ||
        !spinel_read_packed_uint(&data, &length, &response_property) ||
        command != DONGLE_M_SPINEL_CMD_PROP_VALUE_IS || response_property != property) {
        return false;
    }

    if (property == DONGLE_M_SPINEL_PROP_PROTOCOL_VERSION) {
        uint32_t major;
        uint32_t minor;
        return spinel_read_packed_uint(&data, &length, &major) && spinel_read_packed_uint(&data, &length, &minor) &&
               major == DONGLE_M_SPINEL_PROTOCOL_MAJOR && minor == DONGLE_M_SPINEL_PROTOCOL_MINOR;
    }

    if (property == DONGLE_M_SPINEL_PROP_NCP_VERSION) {
        size_t version_length = strnlen((const char *)data, length);
        if (version_length == 0 || version_length == length || version_length >= ncp_version_size) {
            return false;
        }
        for (size_t index = 0; index < version_length; index++) {
            if (data[index] < 0x20 || data[index] > 0x7e) {
                return false;
            }
        }
        memcpy(ncp_version, data, version_length);
        ncp_version[version_length] = '\0';
        return true;
    }

    return false;
}

static size_t hdlc_encode(const uint8_t *payload, size_t payload_length, uint8_t *encoded, size_t encoded_size)
{
    uint16_t fcs = 0xffff;
    size_t encoded_length = 0;

    if (encoded_size < 2) {
        return 0;
    }
    encoded[encoded_length++] = DONGLE_M_HDLC_FLAG;
    for (size_t index = 0; index < payload_length + 2; index++) {
        uint8_t byte;
        if (index < payload_length) {
            byte = payload[index];
            fcs = hdlc_update_fcs(fcs, byte);
        } else {
            uint16_t final_fcs = fcs ^ 0xffff;
            byte = (index == payload_length) ? (uint8_t)final_fcs : (uint8_t)(final_fcs >> 8);
        }
        if (byte == DONGLE_M_HDLC_FLAG || byte == DONGLE_M_HDLC_ESCAPE || byte == 0x11 || byte == 0x13 || byte == 0xf8) {
            if (encoded_length + 2 >= encoded_size) {
                return 0;
            }
            encoded[encoded_length++] = DONGLE_M_HDLC_ESCAPE;
            encoded[encoded_length++] = byte ^ DONGLE_M_HDLC_ESCAPE_XOR;
        } else {
            if (encoded_length + 1 >= encoded_size) {
                return 0;
            }
            encoded[encoded_length++] = byte;
        }
    }
    encoded[encoded_length++] = DONGLE_M_HDLC_FLAG;
    return encoded_length;
}

static bool hdlc_decode_byte(dongle_m_hdlc_decoder_t *decoder, uint8_t byte, const uint8_t **frame, size_t *length)
{
    if (byte == DONGLE_M_HDLC_FLAG) {
        bool complete = decoder->in_frame && decoder->length >= 2 && decoder->fcs == DONGLE_M_HDLC_GOOD_FCS;
        if (complete) {
            *frame = decoder->bytes;
            *length = decoder->length - 2;
        }
        hdlc_decoder_reset(decoder);
        return complete;
    }
    if (!decoder->in_frame) {
        return false;
    }
    if (byte == DONGLE_M_HDLC_ESCAPE) {
        decoder->escaped = true;
        return false;
    }
    if (decoder->escaped) {
        byte ^= DONGLE_M_HDLC_ESCAPE_XOR;
        decoder->escaped = false;
    }
    if (decoder->length == sizeof(decoder->bytes)) {
        decoder->in_frame = false;
        return false;
    }
    decoder->bytes[decoder->length++] = byte;
    decoder->fcs = hdlc_update_fcs(decoder->fcs, byte);
    return false;
}

static bool query_property(uint32_t property, uint8_t tid, char *ncp_version, size_t ncp_version_size)
{
    uint8_t request[] = {DONGLE_M_SPINEL_HEADER_FLAG | tid, DONGLE_M_SPINEL_CMD_PROP_VALUE_GET, (uint8_t)property};
    uint8_t encoded[sizeof(request) * 2 + 4];
    size_t encoded_length = hdlc_encode(request, sizeof(request), encoded, sizeof(encoded));
    dongle_m_hdlc_decoder_t decoder = {0};
    TickType_t timeout_ticks = pdMS_TO_TICKS(DONGLE_M_RESPONSE_TIMEOUT_MS);
    TickType_t deadline;

    if (timeout_ticks == 0) {
        timeout_ticks = 1;
    }
    deadline = xTaskGetTickCount() + timeout_ticks;

    if (encoded_length == 0 || uart_write_bytes(CONFIG_ESP_BR_RCP_UART_PORT, (const char *)encoded, encoded_length) != encoded_length ||
        uart_wait_tx_done(CONFIG_ESP_BR_RCP_UART_PORT, pdMS_TO_TICKS(50)) != ESP_OK) {
        return false;
    }
    while ((int32_t)(deadline - xTaskGetTickCount()) > 0) {
        uint8_t received[32];
        int received_length = uart_read_bytes(CONFIG_ESP_BR_RCP_UART_PORT, received, sizeof(received), pdMS_TO_TICKS(20));
        if (received_length < 0) {
            return false;
        }
        for (int index = 0; index < received_length; index++) {
            const uint8_t *frame;
            size_t frame_length;
            if (hdlc_decode_byte(&decoder, received[index], &frame, &frame_length) &&
                spinel_response_matches(frame, frame_length, tid, property, ncp_version, ncp_version_size)) {
                return true;
            }
        }
    }
    return false;
}

static bool probe_at_baud(uint32_t baud_rate, char *ncp_version, size_t ncp_version_size)
{
    const uart_config_t uart_config = {
        .baud_rate = baud_rate,
        .data_bits = UART_DATA_8_BITS,
        .parity = UART_PARITY_DISABLE,
        .stop_bits = UART_STOP_BITS_1,
        .flow_ctrl = UART_HW_FLOWCTRL_DISABLE,
        .rx_flow_ctrl_thresh = 0,
        .source_clk = UART_SCLK_DEFAULT,
    };
    bool installed = false;
    bool found = false;
    uint8_t tid = 1;

    if (uart_param_config(CONFIG_ESP_BR_RCP_UART_PORT, &uart_config) != ESP_OK ||
        uart_set_pin(CONFIG_ESP_BR_RCP_UART_PORT, CONFIG_PIN_TO_RCP_RX, CONFIG_PIN_TO_RCP_TX, UART_PIN_NO_CHANGE,
                     UART_PIN_NO_CHANGE) != ESP_OK ||
        uart_driver_install(CONFIG_ESP_BR_RCP_UART_PORT, DONGLE_M_UART_BUFFER_SIZE, 0, 0, NULL, 0) != ESP_OK) {
        goto cleanup;
    }
    installed = true;
    (void)uart_flush_input(CONFIG_ESP_BR_RCP_UART_PORT);

    for (unsigned int protocol_attempt = 0; protocol_attempt < DONGLE_M_RETRIES_PER_REQUEST; protocol_attempt++) {
        (void)uart_flush_input(CONFIG_ESP_BR_RCP_UART_PORT);
        if (!query_property(DONGLE_M_SPINEL_PROP_PROTOCOL_VERSION, tid++, ncp_version, ncp_version_size)) {
            continue;
        }
        for (unsigned int version_attempt = 0; version_attempt < DONGLE_M_RETRIES_PER_REQUEST; version_attempt++) {
            (void)uart_flush_input(CONFIG_ESP_BR_RCP_UART_PORT);
            if (query_property(DONGLE_M_SPINEL_PROP_NCP_VERSION, tid++, ncp_version, ncp_version_size)) {
                found = true;
                goto cleanup;
            }
        }
    }

cleanup:
    if (installed) {
        esp_err_t cleanup_error = uart_driver_delete(CONFIG_ESP_BR_RCP_UART_PORT);
        if (cleanup_error != ESP_OK) {
            ESP_LOGE(TAG, "UART%d cleanup failed: %s", CONFIG_ESP_BR_RCP_UART_PORT, esp_err_to_name(cleanup_error));
        }
    }
    return found;
}

esp_err_t dongle_m_rcp_probe_version(uint32_t *baud_rate, char *ncp_version, size_t ncp_version_size)
{
    static const uint32_t fallback_bauds[] = {115200, 460800, 921600};
    uint32_t candidate_bauds[1 + sizeof(fallback_bauds) / sizeof(fallback_bauds[0])];
    size_t candidate_count = 0;

    if (baud_rate == NULL || ncp_version == NULL || ncp_version_size < 2) {
        return ESP_ERR_INVALID_ARG;
    }
    /* OpenThread owns this UART after startup.  Never reconfigure pins,
     * baud, buffers, or flush data from a diagnostic/status command. */
    if (uart_is_driver_installed(CONFIG_ESP_BR_RCP_UART_PORT)) {
        return ESP_ERR_INVALID_STATE;
    }
    candidate_bauds[candidate_count++] = CONFIG_ESP_BR_RCP_UART_BAUDRATE;
    for (size_t i = 0; i < sizeof(fallback_bauds) / sizeof(fallback_bauds[0]); i++) {
        if (fallback_bauds[i] != CONFIG_ESP_BR_RCP_UART_BAUDRATE) {
            candidate_bauds[candidate_count++] = fallback_bauds[i];
        }
    }
    for (unsigned int cycle = 0; cycle < DONGLE_M_DETECTION_CYCLES; cycle++) {
        for (size_t index = 0; index < candidate_count; index++) {
            memset(ncp_version, 0, ncp_version_size);
            ESP_LOGI(TAG, "RCP detection cycle %u/%u: probing Spinel at %" PRIu32 " baud", cycle + 1,
                     DONGLE_M_DETECTION_CYCLES, candidate_bauds[index]);
            if (probe_at_baud(candidate_bauds[index], ncp_version, ncp_version_size)) {
                *baud_rate = candidate_bauds[index];
                ESP_LOGI(TAG, "RCP Spinel verified at %" PRIu32 " baud (NCP: %s)", *baud_rate, ncp_version);
                return ESP_OK;
            }
            ESP_LOGW(TAG, "RCP detection cycle %u/%u: no valid Spinel response at %" PRIu32 " baud", cycle + 1,
                     DONGLE_M_DETECTION_CYCLES, candidate_bauds[index]);
        }
        if (cycle + 1 < DONGLE_M_DETECTION_CYCLES) {
            ESP_LOGW(TAG, "No compatible RCP response; waiting %u ms for slow RCP startup before retrying",
                     DONGLE_M_SLOW_STARTUP_DELAY_MS);
            vTaskDelay(pdMS_TO_TICKS(DONGLE_M_SLOW_STARTUP_DELAY_MS));
        }
    }
    ESP_LOGE(TAG, "No compatible Spinel RCP responded at configured/fallback baud rates after %u detection cycles",
             DONGLE_M_DETECTION_CYCLES);
    return ESP_ERR_NOT_FOUND;
}

esp_err_t dongle_m_rcp_probe(uint32_t *baud_rate)
{
    char ncp_version[96];

    if (baud_rate == NULL) {
        return ESP_ERR_INVALID_ARG;
    }
#if CONFIG_ESP_BR_DONGLE_M_BOOTLOADER_DIAGNOSTIC || CONFIG_ESP_BR_DONGLE_M_RCP_UPDATE_DIAGNOSTIC
    run_diagnostics();
#endif
    return dongle_m_rcp_probe_version(baud_rate, ncp_version, sizeof(ncp_version));
}

#else

esp_err_t dongle_m_rcp_probe(uint32_t *baud_rate)
{
    (void)baud_rate;
    return ESP_ERR_NOT_SUPPORTED;
}

esp_err_t dongle_m_rcp_probe_version(uint32_t *baud_rate, char *ncp_version, size_t ncp_version_size)
{
    (void)baud_rate;
    (void)ncp_version;
    (void)ncp_version_size;
    return ESP_ERR_NOT_SUPPORTED;
}

#endif
