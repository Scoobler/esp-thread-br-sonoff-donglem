#include <assert.h>
#include <stdio.h>
#include <string.h>

#include "dongle_m_console_admission.h"

static const char host[] = "0123456789abcdef0123456789abcdef";
static const char challenge[] = "fedcba9876543210fedcba9876543210";

static void test_control_grammar(void)
{
    char parsed_host[33], parsed_challenge[33];
    const char reserve[] = "\x1d" "DMCON/1 RESERVE 0123456789abcdef0123456789abcdef\r\n";
    const char activate[] = "\x1d" "DMCON/1 ACTIVATE 0123456789abcdef0123456789abcdef fedcba9876543210fedcba9876543210\r\n";
    assert(dongle_m_console_parse_control_line(reserve, parsed_host, parsed_challenge) == DONGLE_M_CONSOLE_CONTROL_RESERVE);
    assert(strcmp(parsed_host, host) == 0 && parsed_challenge[0] == '\0');
    assert(dongle_m_console_parse_control_line(activate, parsed_host, parsed_challenge) == DONGLE_M_CONSOLE_CONTROL_ACTIVATE);
    assert(strcmp(parsed_host, host) == 0 && strcmp(parsed_challenge, challenge) == 0);
    assert(dongle_m_console_parse_control_line("DMCON/1 RESERVE 0123456789abcdef0123456789abcdef\r\n", parsed_host, parsed_challenge) == DONGLE_M_CONSOLE_CONTROL_INVALID);
    assert(dongle_m_console_parse_control_line("\x1d" "DMCON/1 RESERVE 0123456789abcdef0123456789abcdeZ\r\n", parsed_host, parsed_challenge) == DONGLE_M_CONSOLE_CONTROL_INVALID);
    assert(dongle_m_console_parse_control_line("\x1d" "DMCON/1 RESERVE 0123456789abcdef0123456789abcdef\n", parsed_host, parsed_challenge) == DONGLE_M_CONSOLE_CONTROL_INVALID);
}

static void test_fresh_correlated_one_use(void)
{
    dongle_m_console_reservation_t reservation = {0};
    assert(dongle_m_console_reserve(&reservation, host, challenge, 100, 50, false) == DONGLE_M_CONSOLE_ADMISSION_RESERVED);
    assert(dongle_m_console_activate(&reservation, host, challenge, 149, false) == DONGLE_M_CONSOLE_ADMISSION_ACCEPTED);
    assert(!reservation.active);
    assert(dongle_m_console_activate(&reservation, host, challenge, 149, false) == DONGLE_M_CONSOLE_ADMISSION_STALE);
}

static void test_stale_mismatch_and_expiry(void)
{
    dongle_m_console_reservation_t reservation = {0};
    assert(dongle_m_console_reserve(&reservation, host, challenge, 100, 50, false) == DONGLE_M_CONSOLE_ADMISSION_RESERVED);
    assert(dongle_m_console_activate(&reservation, "aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa", challenge, 101, false) == DONGLE_M_CONSOLE_ADMISSION_STALE);
    assert(dongle_m_console_reserve(&reservation, host, challenge, 100, 50, false) == DONGLE_M_CONSOLE_ADMISSION_RESERVED);
    assert(dongle_m_console_activate(&reservation, host, challenge, 150, false) == DONGLE_M_CONSOLE_ADMISSION_STALE);
}

static void test_busy_invalid_and_wraparound(void)
{
    dongle_m_console_reservation_t reservation = {0};
    assert(dongle_m_console_reserve(&reservation, host, challenge, 1, 50, false) == DONGLE_M_CONSOLE_ADMISSION_RESERVED);
    assert(dongle_m_console_reserve(&reservation, host, challenge, 1, 50, true) == DONGLE_M_CONSOLE_ADMISSION_BUSY);
    assert(!reservation.active);
    assert(dongle_m_console_activate(&reservation, host, challenge, 2, false) == DONGLE_M_CONSOLE_ADMISSION_STALE);
    assert(dongle_m_console_reserve(&reservation, host, challenge, 1, 50, false) == DONGLE_M_CONSOLE_ADMISSION_RESERVED);
    assert(dongle_m_console_activate(&reservation, host, challenge, 2, true) == DONGLE_M_CONSOLE_ADMISSION_BUSY);
    assert(!reservation.active);
    assert(dongle_m_console_reserve(&reservation, "0123456789abcdef0123456789abcdeZ", challenge, 1, 50, false) == DONGLE_M_CONSOLE_ADMISSION_INVALID);
    assert(dongle_m_console_reserve(&reservation, host, challenge, UINT32_MAX - 10, 20, false) == DONGLE_M_CONSOLE_ADMISSION_RESERVED);
    assert(dongle_m_console_activate(&reservation, host, challenge, 5, false) == DONGLE_M_CONSOLE_ADMISSION_ACCEPTED);
}

int main(void)
{
    test_fresh_correlated_one_use();
    test_stale_mismatch_and_expiry();
    test_busy_invalid_and_wraparound();
    test_control_grammar();
    puts("dongle_m_console_admission_test: 4 groups passed");
    return 0;
}
