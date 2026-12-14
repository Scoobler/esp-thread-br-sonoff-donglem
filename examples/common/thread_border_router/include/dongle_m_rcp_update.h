/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: CC0-1.0
 */

#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

#define DONGLE_M_XMODEM_BLOCK_SIZE 128
#define DONGLE_M_XMODEM_PACKET_SIZE (3 + DONGLE_M_XMODEM_BLOCK_SIZE + 2)

/** Interfaces deliberately kept independent of UART and SPIFFS for testability. */
typedef struct {
    void *context;
    /* Return 1 with a byte, 0 on timeout, or a negative value on I/O error. */
    int (*read_byte)(void *context, uint8_t *byte, uint32_t timeout_ms);
    /* Return true only when all bytes were accepted by the transport. */
    bool (*write)(void *context, const uint8_t *data, size_t length);
} dongle_m_xmodem_io_t;

typedef struct {
    void *context;
    /* Read exactly the requested number of image bytes, except at EOF. */
    size_t (*read)(void *context, uint8_t *data, size_t length);
} dongle_m_xmodem_reader_t;

/** CRC-16/XMODEM (poly 0x1021, initial value zero). */
uint16_t dongle_m_xmodem_crc16(const uint8_t *data, size_t length);

/** Build one 128-byte XMODEM-CRC packet. The data must already be SUB-padded. */
size_t dongle_m_xmodem_build_packet(uint8_t sequence, const uint8_t data[DONGLE_M_XMODEM_BLOCK_SIZE],
                                    uint8_t packet[DONGLE_M_XMODEM_PACKET_SIZE]);

/**
 * Wait for the receiver's CRC request and transfer an exact, bounded image.
 * This only implements XMODEM; ownership of boot GPIOs/UART remains with the
 * caller. It sends CAN CAN on a local transfer failure.
 */
esp_err_t dongle_m_xmodem_transfer(const dongle_m_xmodem_io_t *io, const dongle_m_xmodem_reader_t *reader,
                                   size_t image_length);

/**
 * MG24 update backend. It validates the complete image staged in
 * /rcp_fw/dongle_rcp before entering the bootloader, then verifies Spinel at
 * the metadata's expected baud after the RCP is restarted. Production policy
 * calls this only after its persistent recovery/upgrade state is committed.
 */
esp_err_t dongle_m_rcp_update_from_storage(void);

/**
 * Stream the immutable, verified RCP bundled in the Dongle-M application to
 * the MG24 bootloader.  The caller owns policy and post-transfer Spinel
 * verification; this backend owns the short-lived UART/bootloader session.
 */
esp_err_t dongle_m_rcp_update_from_embedded(void);

/** Mount the locally staged MG24 package storage used by Dongle-M recovery. */
esp_err_t dongle_m_rcp_storage_mount(void);

/**
 * Apply the production Dongle-M RCP policy. A compatible RCP is retained
 * unless the staged package authorizes an eligible upgrade; an unavailable or
 * incompatible RCP is recovered from the staged package with bounded retries.
 */
esp_err_t dongle_m_rcp_startup(uint32_t *baud_rate);

/** Clear only the Dongle-M RCP recovery state in NVS. */
esp_err_t dongle_m_rcp_recovery_reset(void);

#ifdef __cplusplus
} /* extern "C" */
#endif
