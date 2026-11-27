/* SPDX-License-Identifier: CC0-1.0 */

#include "dongle_m_rcp_update.h"

#include <stdbool.h>
#include <string.h>

#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

#define XMODEM_SOH 0x01
#define XMODEM_EOT 0x04
#define XMODEM_ACK 0x06
#define XMODEM_NAK 0x15
#define XMODEM_CAN 0x18
#define XMODEM_CRC_REQUEST 'C'
#define XMODEM_SUB 0x1a
#define XMODEM_START_WINDOW_MS 60000
#define XMODEM_START_READ_TIMEOUT_MS 1000
#define XMODEM_PACKET_RETRIES 10
#define XMODEM_PACKET_TIMEOUT_MS 1500
/* Gecko verifies the complete GBL before ACKing the final packet. */
#define XMODEM_FINAL_PACKET_TIMEOUT_MS 5000
#define XMODEM_EOT_TIMEOUT_MS 5000
#define XMODEM_COMPLETION_WINDOW_MS 10000
#define XMODEM_COMPLETION_READ_TIMEOUT_MS 250
#define XMODEM_STATUS_BUFFER_SIZE 128

static const char *TAG = "dongle_m_xmodem";

uint16_t dongle_m_xmodem_crc16(const uint8_t *data, size_t length)
{
    uint16_t crc = 0;

    if (data == NULL) {
        return 0;
    }
    while (length-- > 0) {
        crc ^= (uint16_t)*data++ << 8;
        for (unsigned int bit = 0; bit < 8; bit++) {
            crc = (crc & 0x8000) ? (uint16_t)((crc << 1) ^ 0x1021) : (uint16_t)(crc << 1);
        }
    }
    return crc;
}

size_t dongle_m_xmodem_build_packet(uint8_t sequence, const uint8_t data[DONGLE_M_XMODEM_BLOCK_SIZE],
                                    uint8_t packet[DONGLE_M_XMODEM_PACKET_SIZE])
{
    uint16_t crc;

    if (data == NULL || packet == NULL) {
        return 0;
    }
    packet[0] = XMODEM_SOH;
    packet[1] = sequence;
    packet[2] = (uint8_t)~sequence;
    memcpy(packet + 3, data, DONGLE_M_XMODEM_BLOCK_SIZE);
    crc = dongle_m_xmodem_crc16(data, DONGLE_M_XMODEM_BLOCK_SIZE);
    packet[3 + DONGLE_M_XMODEM_BLOCK_SIZE] = (uint8_t)(crc >> 8);
    packet[4 + DONGLE_M_XMODEM_BLOCK_SIZE] = (uint8_t)crc;
    return DONGLE_M_XMODEM_PACKET_SIZE;
}

static void cancel_transfer(const dongle_m_xmodem_io_t *io)
{
    static const uint8_t cancel[] = {XMODEM_CAN, XMODEM_CAN};
    ESP_LOGW(TAG, "XMODEM cancellation: sending CAN CAN");
    (void)io->write(io->context, cancel, sizeof(cancel));
}

static esp_err_t wait_for_start(const dongle_m_xmodem_io_t *io)
{
    ESP_LOGI(TAG, "XMODEM start: waiting up to %u ms for CRC request 'C'", XMODEM_START_WINDOW_MS);
    for (unsigned int attempt = 0; attempt < XMODEM_START_WINDOW_MS / XMODEM_START_READ_TIMEOUT_MS; attempt++) {
        uint8_t response;
        int result = io->read_byte(io->context, &response, XMODEM_START_READ_TIMEOUT_MS);
        if (result < 0) {
            ESP_LOGE(TAG, "XMODEM start: UART read error on 1-second wait %u", attempt + 1);
            return ESP_FAIL;
        }
        if (result == 0) {
            continue;
        }
        ESP_LOGI(TAG, "XMODEM start: received response byte 0x%02x ('%c') on wait %u", response,
                 response >= 0x20 && response <= 0x7e ? response : '.', attempt + 1);
        if (response == XMODEM_CRC_REQUEST) {
            ESP_LOGI(TAG, "XMODEM start: received CRC request; first packet may be sent");
            return ESP_OK;
        }
        if (response == XMODEM_CAN) {
            ESP_LOGE(TAG, "XMODEM start: bootloader cancelled before first packet");
            return ESP_ERR_INVALID_RESPONSE;
        }
    }
    ESP_LOGE(TAG, "XMODEM start timeout: no CRC request received in %u ms; no packet transmitted",
             XMODEM_START_WINDOW_MS);
    return ESP_ERR_TIMEOUT;
}

static esp_err_t send_with_ack(const dongle_m_xmodem_io_t *io, const uint8_t *data, size_t length, uint32_t timeout_ms,
                               const char *phase, bool trace)
{
    for (unsigned int attempt = 0; attempt < XMODEM_PACKET_RETRIES; attempt++) {
        uint8_t response;
        int result;

        if (!io->write(io->context, data, length)) {
            ESP_LOGE(TAG, "XMODEM %s: UART write failed on attempt %u", phase, attempt + 1);
            return ESP_FAIL;
        }
        if (trace) {
            ESP_LOGI(TAG, "XMODEM %s: transmitted %u bytes, awaiting response (attempt %u)", phase,
                     (unsigned int)length, attempt + 1);
        }
        result = io->read_byte(io->context, &response, timeout_ms);
        if (result < 0) {
            ESP_LOGE(TAG, "XMODEM %s: UART read error after attempt %u", phase, attempt + 1);
            return ESP_FAIL;
        }
        if (trace && result == 0) {
            ESP_LOGW(TAG, "XMODEM %s: response timeout after %u ms on attempt %u", phase, timeout_ms, attempt + 1);
        } else if (trace && result > 0) {
            ESP_LOGI(TAG, "XMODEM %s: response byte 0x%02x ('%c')", phase, response,
                     response >= 0x20 && response <= 0x7e ? response : '.');
        }
        if (result > 0 && response == XMODEM_ACK) {
            return ESP_OK;
        }
        if (result > 0 && response == XMODEM_CAN) {
            ESP_LOGE(TAG, "XMODEM %s: bootloader cancelled transfer", phase);
            return ESP_ERR_INVALID_RESPONSE;
        }
        /* NAK, a timeout, or an unexpected response retransmits the same frame. */
    }
    ESP_LOGE(TAG, "XMODEM %s timeout: exhausted %u attempts", phase, XMODEM_PACKET_RETRIES);
    return ESP_ERR_TIMEOUT;
}

static bool status_contains(const char *status, const char *needle)
{
    size_t needle_length = strlen(needle);
    size_t status_length = strlen(status);

    if (needle_length == 0 || needle_length > status_length) {
        return false;
    }
    for (size_t offset = 0; offset + needle_length <= status_length; offset++) {
        size_t index;
        for (index = 0; index < needle_length; index++) {
            char left = status[offset + index];
            char right = needle[index];
            if (left >= 'A' && left <= 'Z') {
                left = (char)(left + ('a' - 'A'));
            }
            if (right >= 'A' && right <= 'Z') {
                right = (char)(right + ('a' - 'A'));
            }
            if (left != right) {
                break;
            }
        }
        if (index == needle_length) {
            return true;
        }
    }
    return false;
}

static esp_err_t wait_for_completion(const dongle_m_xmodem_io_t *io)
{
    char status[XMODEM_STATUS_BUFFER_SIZE] = {0};
    size_t status_length = 0;
    const TickType_t deadline = xTaskGetTickCount() + pdMS_TO_TICKS(XMODEM_COMPLETION_WINDOW_MS);

    ESP_LOGI(TAG, "XMODEM completion: observing bootloader status for %u ms", XMODEM_COMPLETION_WINDOW_MS);

    while ((int32_t)(deadline - xTaskGetTickCount()) > 0) {
        uint8_t byte;
        TickType_t remaining_ticks = deadline - xTaskGetTickCount();
        uint32_t read_timeout_ms = (uint32_t)pdTICKS_TO_MS(remaining_ticks);
        if (read_timeout_ms > XMODEM_COMPLETION_READ_TIMEOUT_MS) {
            read_timeout_ms = XMODEM_COMPLETION_READ_TIMEOUT_MS;
        }
        if (read_timeout_ms == 0) {
            read_timeout_ms = 1;
        }
        int result = io->read_byte(io->context, &byte, read_timeout_ms);
        if (result < 0) {
            ESP_LOGE(TAG, "XMODEM completion: UART read error");
            return ESP_FAIL;
        }
        if (result == 0) {
            continue;
        }
        if (status_length + 1 >= sizeof(status)) {
            memmove(status, status + 1, sizeof(status) - 2);
            status_length = sizeof(status) - 2;
        }
        status[status_length++] = (char)(byte >= 0x20 && byte <= 0x7e ? byte : ' ');
        status[status_length] = '\0';
        if (status_contains(status, "serial upload complete")) {
            ESP_LOGI(TAG, "XMODEM completion: bootloader reported serial upload complete");
            return ESP_OK;
        }
        if (status_contains(status, "serial upload aborted") || status_contains(status, "bl_err_") ||
            status_contains(status, "upload error") || status_contains(status, "upload failed")) {
            ESP_LOGE(TAG, "XMODEM completion: bootloader reported failure: %s", status);
            return ESP_ERR_INVALID_RESPONSE;
        }
    }
    ESP_LOGE(TAG, "XMODEM completion timeout: no completion status received");
    return ESP_ERR_TIMEOUT;
}

esp_err_t dongle_m_xmodem_transfer(const dongle_m_xmodem_io_t *io, const dongle_m_xmodem_reader_t *reader,
                                   size_t image_length)
{
    uint8_t block[DONGLE_M_XMODEM_BLOCK_SIZE];
    uint8_t packet[DONGLE_M_XMODEM_PACKET_SIZE];
    size_t remaining = image_length;
    uint8_t sequence = 1;
    esp_err_t error;

    if (io == NULL || reader == NULL || io->read_byte == NULL || io->write == NULL || reader->read == NULL ||
        image_length == 0) {
        return ESP_ERR_INVALID_ARG;
    }
    error = wait_for_start(io);
    if (error != ESP_OK) {
        cancel_transfer(io);
        return error;
    }
    ESP_LOGI(TAG, "XMODEM transfer: CRC request accepted; beginning packet stream");
    while (remaining > 0) {
        size_t wanted = remaining < sizeof(block) ? remaining : sizeof(block);
        size_t read = reader->read(reader->context, block, wanted);
        if (read != wanted) {
            cancel_transfer(io);
            return ESP_ERR_INVALID_SIZE;
        }
        if (wanted < sizeof(block)) {
            memset(block + wanted, XMODEM_SUB, sizeof(block) - wanted);
        }
        dongle_m_xmodem_build_packet(sequence, block, packet);
        error = send_with_ack(io, packet, sizeof(packet),
                              remaining == wanted ? XMODEM_FINAL_PACKET_TIMEOUT_MS : XMODEM_PACKET_TIMEOUT_MS,
                              remaining == wanted ? "final packet" : "packet", sequence == 1);
        if (error != ESP_OK) {
            cancel_transfer(io);
            return error;
        }
        remaining -= wanted;
        sequence++;
    }
    static const uint8_t eot = XMODEM_EOT;
    error = send_with_ack(io, &eot, 1, XMODEM_EOT_TIMEOUT_MS, "EOT", true);
    if (error == ESP_OK) {
        error = wait_for_completion(io);
        if (error == ESP_ERR_TIMEOUT) {
            /* EOT ACK proves the bootloader accepted the XMODEM stream. Some
             * Gecko builds reset or omit the human-readable completion text;
             * let application-level Spinel verification decide in that case. */
            ESP_LOGW(TAG, "XMODEM completion provisional: EOT was ACKed but no completion text arrived; continuing to application verification");
            error = ESP_OK;
        }
    }
    if (error != ESP_OK) {
        cancel_transfer(io);
    }
    return error;
}
