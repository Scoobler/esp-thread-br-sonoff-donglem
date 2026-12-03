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

#define DONGLE_M_RCP_BOOTLOADER_PROMPT "BL >"
#define DONGLE_M_RCP_BOOTLOADER_PROMPT_LENGTH 4

/** Stateful parser for the standalone Gecko Bootloader menu prompt. */
typedef struct {
    uint8_t matched_length;
    bool prompt_seen;
} dongle_m_rcp_bootloader_parser_t;

static inline void dongle_m_rcp_bootloader_parser_init(dongle_m_rcp_bootloader_parser_t *parser)
{
    if (parser != NULL) {
        parser->matched_length = 0;
        parser->prompt_seen = false;
    }
}

/**
 * Feed one UART response fragment. Returns true once the complete `BL >`
 * prompt has been observed, including when it is split between fragments.
 */
static inline bool dongle_m_rcp_bootloader_parser_feed(dongle_m_rcp_bootloader_parser_t *parser,
                                                        const uint8_t *data, size_t length)
{
    static const uint8_t prompt[] = DONGLE_M_RCP_BOOTLOADER_PROMPT;

    if (parser == NULL || data == NULL) {
        return false;
    }
    if (parser->prompt_seen) {
        return true;
    }
    for (size_t index = 0; index < length; index++) {
        if (data[index] == prompt[parser->matched_length]) {
            parser->matched_length++;
            if (parser->matched_length == DONGLE_M_RCP_BOOTLOADER_PROMPT_LENGTH) {
                parser->prompt_seen = true;
                return true;
            }
        } else {
            parser->matched_length = data[index] == prompt[0] ? 1 : 0;
        }
    }
    return parser->prompt_seen;
}

/**
 * Put the Sonoff Dongle-M MG24 into its UART XMODEM Gecko Bootloader.
 *
 * This function takes exclusive ownership of UART1 only if it has no existing
 * driver, enters the bootloader, sends carriage return, and waits for the
 * complete standalone menu prompt (`BL >`).
 * On success, the caller owns an active bootloader session and must call
 * dongle_m_rcp_bootloader_exit(). This is deliberately not connected to the
 * normal Spinel startup path.
 */
esp_err_t dongle_m_rcp_bootloader_enter(void);

/**
 * Release UART1 and reset the MG24 into its normal application.
 *
 * GPIO12 is returned to an input with its pull-down enabled, so this module
 * never leaves the ESP32 strapping pin driven high.
 */
esp_err_t dongle_m_rcp_bootloader_exit(void);

#ifdef __cplusplus
} /* extern "C" */
#endif
