/* SPDX-License-Identifier: CC0-1.0 */

#include "dongle_m_rcp_update.h"

#include <stdbool.h>
#include <string.h>

#define XMODEM_SOH 0x01
#define XMODEM_EOT 0x04
#define XMODEM_ACK 0x06
#define XMODEM_NAK 0x15
#define XMODEM_CAN 0x18
#define XMODEM_CRC_REQUEST 'C'
#define XMODEM_SUB 0x1a
#define XMODEM_START_RETRIES 15
#define XMODEM_PACKET_RETRIES 10
#define XMODEM_START_TIMEOUT_MS 1000
#define XMODEM_PACKET_TIMEOUT_MS 1500
/* Gecko verifies the complete GBL before ACKing the final packet. */
#define XMODEM_FINAL_PACKET_TIMEOUT_MS 5000
#define XMODEM_EOT_TIMEOUT_MS 5000
#define XMODEM_COMPLETION_READS 20
#define XMODEM_COMPLETION_READ_TIMEOUT_MS 250
#define XMODEM_STATUS_BUFFER_SIZE 128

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
    (void)io->write(io->context, cancel, sizeof(cancel));
}

static esp_err_t wait_for_start(const dongle_m_xmodem_io_t *io)
{
    for (unsigned int attempt = 0; attempt < XMODEM_START_RETRIES; attempt++) {
        uint8_t response;
        int result = io->read_byte(io->context, &response, XMODEM_START_TIMEOUT_MS);
        if (result < 0) {
            return ESP_FAIL;
        }
        if (result == 0) {
            continue;
        }
        if (response == XMODEM_CRC_REQUEST) {
            return ESP_OK;
        }
        if (response == XMODEM_CAN) {
            return ESP_ERR_INVALID_RESPONSE;
        }
    }
    return ESP_ERR_TIMEOUT;
}

static esp_err_t send_with_ack(const dongle_m_xmodem_io_t *io, const uint8_t *data, size_t length, uint32_t timeout_ms)
{
    for (unsigned int attempt = 0; attempt < XMODEM_PACKET_RETRIES; attempt++) {
        uint8_t response;
        int result;

        if (!io->write(io->context, data, length)) {
            return ESP_FAIL;
        }
        result = io->read_byte(io->context, &response, timeout_ms);
        if (result < 0) {
            return ESP_FAIL;
        }
        if (result > 0 && response == XMODEM_ACK) {
            return ESP_OK;
        }
        if (result > 0 && response == XMODEM_CAN) {
            return ESP_ERR_INVALID_RESPONSE;
        }
        /* NAK, a timeout, or an unexpected response retransmits the same frame. */
    }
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

    for (unsigned int attempt = 0; attempt < XMODEM_COMPLETION_READS; attempt++) {
        uint8_t byte;
        int result = io->read_byte(io->context, &byte, XMODEM_COMPLETION_READ_TIMEOUT_MS);
        if (result < 0) {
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
            return ESP_OK;
        }
        if (status_contains(status, "serial upload aborted") || status_contains(status, "bl_err_") ||
            status_contains(status, "upload error") || status_contains(status, "upload failed")) {
            return ESP_ERR_INVALID_RESPONSE;
        }
    }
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
                              remaining == wanted ? XMODEM_FINAL_PACKET_TIMEOUT_MS : XMODEM_PACKET_TIMEOUT_MS);
        if (error != ESP_OK) {
            cancel_transfer(io);
            return error;
        }
        remaining -= wanted;
        sequence++;
    }
    static const uint8_t eot = XMODEM_EOT;
    error = send_with_ack(io, &eot, 1, XMODEM_EOT_TIMEOUT_MS);
    if (error == ESP_OK) {
        error = wait_for_completion(io);
    }
    if (error != ESP_OK) {
        cancel_transfer(io);
    }
    return error;
}
