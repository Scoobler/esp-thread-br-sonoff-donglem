/* SPDX-License-Identifier: CC0-1.0 */

#pragma once

#include <stddef.h>
#include <stdint.h>

#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    const uint8_t *data;
    size_t length;
    const char *sha256;
    const char *spinel_version;
    uint32_t runtime_baud;
    uint32_t bootloader_baud;
} dongle_m_embedded_rcp_t;

typedef struct {
    const dongle_m_embedded_rcp_t *firmware;
    size_t offset;
} dongle_m_embedded_rcp_reader_t;

const dongle_m_embedded_rcp_t *dongle_m_embedded_rcp_get(void);
esp_err_t dongle_m_embedded_rcp_validate(void);
void dongle_m_embedded_rcp_reader_init(dongle_m_embedded_rcp_reader_t *reader,
                                       const dongle_m_embedded_rcp_t *firmware);
size_t dongle_m_embedded_rcp_reader_read(void *context, uint8_t *data, size_t length);

#ifdef __cplusplus
}
#endif
