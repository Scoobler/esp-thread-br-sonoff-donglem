#include "dongle_m_console_admission.h"

#include <stdio.h>
#include <string.h>

static bool valid_nonce(const char *nonce)
{
    if (nonce == NULL || strlen(nonce) != 32) return false;
    for (size_t i = 0; i < 32; ++i) {
        if (!((nonce[i] >= '0' && nonce[i] <= '9') || (nonce[i] >= 'a' && nonce[i] <= 'f'))) return false;
    }
    return true;
}

static bool expired(uint32_t now, uint32_t expires)
{
    return (int32_t)(now - expires) >= 0;
}

dongle_m_console_control_t dongle_m_console_parse_control_line(
    const char *line, char host_nonce[33], char challenge[33])
{
    static const char reserve_prefix[] = "\x1d" "DMCON/1 RESERVE ";
    static const char activate_prefix[] = "\x1d" "DMCON/1 ACTIVATE ";
    if (line == NULL || host_nonce == NULL || challenge == NULL) return DONGLE_M_CONSOLE_CONTROL_INVALID;
    size_t length = strlen(line);
    size_t reserve_length = sizeof(reserve_prefix) - 1;
    size_t activate_length = sizeof(activate_prefix) - 1;
    if (length == reserve_length + 32 + 2 && memcmp(line, reserve_prefix, reserve_length) == 0 &&
        line[length - 2] == '\r' && line[length - 1] == '\n') {
        memcpy(host_nonce, line + reserve_length, 32);
        host_nonce[32] = '\0';
        challenge[0] = '\0';
        return valid_nonce(host_nonce) ? DONGLE_M_CONSOLE_CONTROL_RESERVE : DONGLE_M_CONSOLE_CONTROL_INVALID;
    }
    if (length == activate_length + 32 + 1 + 32 + 2 && memcmp(line, activate_prefix, activate_length) == 0 &&
        line[length - 2] == '\r' && line[length - 1] == '\n' && line[activate_length + 32] == ' ') {
        memcpy(host_nonce, line + activate_length, 32);
        host_nonce[32] = '\0';
        memcpy(challenge, line + activate_length + 33, 32);
        challenge[32] = '\0';
        return valid_nonce(host_nonce) && valid_nonce(challenge) ? DONGLE_M_CONSOLE_CONTROL_ACTIVATE
                                                                 : DONGLE_M_CONSOLE_CONTROL_INVALID;
    }
    return DONGLE_M_CONSOLE_CONTROL_INVALID;
}

static void invalidate(dongle_m_console_reservation_t *reservation)
{
    memset(reservation, 0, sizeof(*reservation));
}

dongle_m_console_admission_result_t dongle_m_console_reserve(
    dongle_m_console_reservation_t *reservation, const char *host_nonce,
    const char *challenge, uint32_t now, uint32_t lease, bool busy)
{
    if (reservation == NULL || !valid_nonce(host_nonce) || !valid_nonce(challenge) || lease == 0) {
        if (reservation != NULL) invalidate(reservation);
        return DONGLE_M_CONSOLE_ADMISSION_INVALID;
    }
    invalidate(reservation);
    if (busy) return DONGLE_M_CONSOLE_ADMISSION_BUSY;
    memcpy(reservation->host_nonce, host_nonce, 33);
    memcpy(reservation->challenge, challenge, 33);
    reservation->expires = now + lease;
    reservation->active = true;
    return DONGLE_M_CONSOLE_ADMISSION_RESERVED;
}

dongle_m_console_admission_result_t dongle_m_console_activate(
    dongle_m_console_reservation_t *reservation, const char *host_nonce,
    const char *challenge, uint32_t now, bool busy)
{
    if (reservation == NULL || !valid_nonce(host_nonce) || !valid_nonce(challenge)) {
        if (reservation != NULL) invalidate(reservation);
        return DONGLE_M_CONSOLE_ADMISSION_INVALID;
    }
    if (busy) {
        invalidate(reservation);
        return DONGLE_M_CONSOLE_ADMISSION_BUSY;
    }
    if (!reservation->active || expired(now, reservation->expires) ||
        memcmp(reservation->host_nonce, host_nonce, 32) != 0 ||
        memcmp(reservation->challenge, challenge, 32) != 0) {
        invalidate(reservation);
        return DONGLE_M_CONSOLE_ADMISSION_STALE;
    }
    invalidate(reservation);
    return DONGLE_M_CONSOLE_ADMISSION_ACCEPTED;
}

size_t dongle_m_console_format_control_response(
    char *output, size_t output_size, const char *line)
{
    if (output == NULL || line == NULL || output_size == 0) return 0;
    for (const unsigned char *cursor = (const unsigned char *)line; *cursor != '\0'; ++cursor) {
        if (*cursor < 0x20 || *cursor > 0x7e) return 0;
    }
    int length = snprintf(output, output_size, "\r\n%s\r\n", line);
    if (length < 0 || (size_t)length >= output_size) {
        output[0] = '\0';
        return 0;
    }
    return (size_t)length;
}
