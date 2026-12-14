#pragma once

#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

/* Starts the Dongle-M UART0 line reader and ESP-IDF command dispatcher. */
esp_err_t dongle_m_console_start(void);

#ifdef __cplusplus
}
#endif
