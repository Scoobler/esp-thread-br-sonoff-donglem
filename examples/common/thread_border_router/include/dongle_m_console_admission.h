#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

typedef struct {
    char host_nonce[33];
    char challenge[33];
    uint32_t expires;
    bool active;
} dongle_m_console_reservation_t;

typedef enum {
    DONGLE_M_CONSOLE_ADMISSION_INVALID,
    DONGLE_M_CONSOLE_ADMISSION_RESERVED,
    DONGLE_M_CONSOLE_ADMISSION_BUSY,
    DONGLE_M_CONSOLE_ADMISSION_STALE,
    DONGLE_M_CONSOLE_ADMISSION_ACCEPTED,
} dongle_m_console_admission_result_t;

typedef enum {
    DONGLE_M_CONSOLE_CONTROL_INVALID,
    DONGLE_M_CONSOLE_CONTROL_RESERVE,
    DONGLE_M_CONSOLE_CONTROL_ACTIVATE,
} dongle_m_console_control_t;

dongle_m_console_control_t dongle_m_console_parse_control_line(
    const char *line, char host_nonce[33], char challenge[33]);

dongle_m_console_admission_result_t dongle_m_console_reserve(
    dongle_m_console_reservation_t *reservation, const char *host_nonce,
    const char *challenge, uint32_t now, uint32_t lease, bool busy);

dongle_m_console_admission_result_t dongle_m_console_activate(
    dongle_m_console_reservation_t *reservation, const char *host_nonce,
    const char *challenge, uint32_t now, bool busy);

/* Format one control response as an independently delimited UART line. The
 * surrounding CRLF protects the frame from adjacent asynchronous console text.
 * Returns the number of bytes to transmit (excluding NUL), or zero on invalid
 * input or insufficient output space. */
size_t dongle_m_console_format_control_response(
    char *output, size_t output_size, const char *line);
