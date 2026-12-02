/* SPDX-License-Identifier: CC0-1.0 */

#include "dongle_m_embedded_rcp.h"

#include <stdbool.h>
#include <string.h>

#include "sdkconfig.h"

#if CONFIG_ESP_BR_BOARD_SONOFF_DONGLE_M

#include "mbedtls/sha256.h"

#define DONGLE_M_RCP_EXPECTED_SIZE 120264U
#define DONGLE_M_RCP_EXPECTED_SHA256 "d134ae0b0d3082598cb89434212ec40043c37ab338e8ac5fefa48cfe672a2a5f"
#define DONGLE_M_RCP_EXPECTED_SPINEL_VERSION "SL-OPENTHREAD/2.4.4.0_GitHub-7074a43e4"
#define DONGLE_M_RCP_RUNTIME_BAUD 115200U
#define DONGLE_M_RCP_BOOTLOADER_BAUD 115200U
#define DONGLE_M_RCP_GBL_HEADER 0x03a617ebU

extern const uint8_t dongle_m_rcp_gbl_start[] asm("_binary_dongle_m_rcp_gbl_start");
extern const uint8_t dongle_m_rcp_gbl_end[] asm("_binary_dongle_m_rcp_gbl_end");

static const dongle_m_embedded_rcp_t s_firmware = {
    .data = dongle_m_rcp_gbl_start,
    .length = DONGLE_M_RCP_EXPECTED_SIZE,
    .sha256 = DONGLE_M_RCP_EXPECTED_SHA256,
    .spinel_version = DONGLE_M_RCP_EXPECTED_SPINEL_VERSION,
    .runtime_baud = DONGLE_M_RCP_RUNTIME_BAUD,
    .bootloader_baud = DONGLE_M_RCP_BOOTLOADER_BAUD,
};

static bool sha256_matches(const uint8_t actual[32])
{
    static const char digits[] = "0123456789abcdef";
    uint8_t mismatch = 0;

    for (size_t index = 0; index < 32; index++) {
        mismatch |= (uint8_t)(digits[actual[index] >> 4] ^ s_firmware.sha256[index * 2]);
        mismatch |= (uint8_t)(digits[actual[index] & 0x0f] ^ s_firmware.sha256[index * 2 + 1]);
    }
    return mismatch == 0;
}

const dongle_m_embedded_rcp_t *dongle_m_embedded_rcp_get(void)
{
    return &s_firmware;
}

esp_err_t dongle_m_embedded_rcp_validate(void)
{
    const size_t linked_length = (size_t)(dongle_m_rcp_gbl_end - dongle_m_rcp_gbl_start);
    const uint8_t *image = s_firmware.data;
    uint32_t header;
    uint8_t digest[32];
    mbedtls_sha256_context sha;
    int result;

    if (linked_length != s_firmware.length || linked_length < 4) {
        return ESP_ERR_INVALID_SIZE;
    }
    header = (uint32_t)image[0] | ((uint32_t)image[1] << 8) | ((uint32_t)image[2] << 16) | ((uint32_t)image[3] << 24);
    if (header != DONGLE_M_RCP_GBL_HEADER) {
        return ESP_ERR_INVALID_RESPONSE;
    }

    mbedtls_sha256_init(&sha);
    result = mbedtls_sha256_starts(&sha, 0);
    if (result == 0) {
        result = mbedtls_sha256_update(&sha, image, linked_length);
    }
    if (result == 0) {
        result = mbedtls_sha256_finish(&sha, digest);
    }
    mbedtls_sha256_free(&sha);
    return result == 0 && sha256_matches(digest) ? ESP_OK : ESP_ERR_INVALID_CRC;
}

void dongle_m_embedded_rcp_reader_init(dongle_m_embedded_rcp_reader_t *reader,
                                       const dongle_m_embedded_rcp_t *firmware)
{
    if (reader != NULL) {
        reader->firmware = firmware;
        reader->offset = 0;
    }
}

size_t dongle_m_embedded_rcp_reader_read(void *context, uint8_t *data, size_t length)
{
    dongle_m_embedded_rcp_reader_t *reader = context;
    if (reader == NULL || reader->firmware == NULL || data == NULL || reader->offset >= reader->firmware->length) {
        return 0;
    }
    size_t remaining = reader->firmware->length - reader->offset;
    size_t count = length < remaining ? length : remaining;
    memcpy(data, reader->firmware->data + reader->offset, count);
    reader->offset += count;
    return count;
}

#else

const dongle_m_embedded_rcp_t *dongle_m_embedded_rcp_get(void)
{
    return NULL;
}

esp_err_t dongle_m_embedded_rcp_validate(void)
{
    return ESP_ERR_NOT_SUPPORTED;
}

void dongle_m_embedded_rcp_reader_init(dongle_m_embedded_rcp_reader_t *reader,
                                       const dongle_m_embedded_rcp_t *firmware)
{
    if (reader != NULL) {
        reader->firmware = firmware;
        reader->offset = 0;
    }
}

size_t dongle_m_embedded_rcp_reader_read(void *context, uint8_t *data, size_t length)
{
    (void)context;
    (void)data;
    (void)length;
    return 0;
}

#endif
