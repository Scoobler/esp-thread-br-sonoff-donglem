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

/** Returns the immutable Dongle-M bundle, or NULL on non-Dongle-M builds. */
const dongle_m_embedded_rcp_t *dongle_m_embedded_rcp_get(void);

/** Verifies the flash-backed bundle length, Gecko header, and SHA-256. */
esp_err_t dongle_m_embedded_rcp_validate(void);

/** Initializes a bounded reader suitable for the existing XMODEM reader API. */
void dongle_m_embedded_rcp_reader_init(dongle_m_embedded_rcp_reader_t *reader,
                                       const dongle_m_embedded_rcp_t *firmware);

/** Reads at most the remaining bundle bytes and never allocates image-sized RAM. */
size_t dongle_m_embedded_rcp_reader_read(void *context, uint8_t *data, size_t length);

#ifdef __cplusplus
}
#endif
