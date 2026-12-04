#pragma once
#include <stddef.h>
#include <stdint.h>
#include <stdbool.h>
#define UART_NUM_0 0
int uart_write_bytes(int, const void *, size_t);
int uart_read_bytes(int, void *, size_t, unsigned);
bool uart_is_driver_installed(int);
int uart_wait_tx_done(int, unsigned);
