#pragma once

#include <stddef.h>
#include <stdint.h>
#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

/**
 * Serve one bounded management session from the registered `dongle
 * usb-management` console command. The stock ESP-IDF REPL remains the UART0
 * owner except while this synchronous command is running. This never touches
 * the MG24 UART.
 */
esp_err_t dongle_m_usb_management_command(void);

/* Return console bytes that shared a UART read with a valid RELEASE line. */
size_t dongle_m_usb_management_take_console_input(uint8_t *destination, size_t capacity);

#ifdef __cplusplus
}
#endif
