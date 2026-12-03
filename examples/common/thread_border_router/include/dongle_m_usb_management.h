#pragma once

#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

/**
 * Claim the USB console UART before the upstream REPL starts and serve one
 * bounded, read-only management session. On return the caller owns the normal
 * console startup path again. This function never touches the MG24 UART.
 */
esp_err_t dongle_m_usb_management_run(void);

#ifdef __cplusplus
}
#endif
