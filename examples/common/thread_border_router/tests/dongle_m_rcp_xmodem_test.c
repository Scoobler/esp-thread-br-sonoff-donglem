/* Focused host test for the pure XMODEM-CRC state machine. */

#include <assert.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

#include "dongle_m_rcp_update.h"

#define C 0x43
#define ACK 0x06
#define NAK 0x15
#define CAN 0x18

typedef struct {
    const int *responses; /* -1 means timeout. */
    size_t response_count;
    size_t response_index;
    uint8_t writes[40000];
    size_t write_offsets[300];
    size_t write_lengths[300];
    size_t write_count;
    size_t write_length;
} fake_uart_t;

typedef struct {
    const uint8_t *data;
    size_t length;
    size_t offset;
    bool truncate;
} fake_file_t;

static const char complete_status[] = "Serial upload complete\r\n";

static int fake_read_byte(void *context, uint8_t *byte, uint32_t timeout_ms)
{
    fake_uart_t *uart = context;
    (void)timeout_ms;
    if (uart->response_index >= uart->response_count || uart->responses[uart->response_index] < 0) {
        uart->response_index++;
        return 0;
    }
    *byte = (uint8_t)uart->responses[uart->response_index++];
    return 1;
}

static bool fake_write(void *context, const uint8_t *data, size_t length)
{
    fake_uart_t *uart = context;
    assert(uart->write_count < sizeof(uart->write_offsets) / sizeof(uart->write_offsets[0]));
    assert(uart->write_length + length <= sizeof(uart->writes));
    uart->write_offsets[uart->write_count] = uart->write_length;
    uart->write_lengths[uart->write_count++] = length;
    memcpy(uart->writes + uart->write_length, data, length);
    uart->write_length += length;
    return true;
}

static size_t fake_file_read(void *context, uint8_t *data, size_t length)
{
    fake_file_t *file = context;
    size_t available = file->length - file->offset;
    if (file->truncate && available == length) {
        available--;
    }
    if (available > length) {
        available = length;
    }
    memcpy(data, file->data + file->offset, available);
    file->offset += available;
    return available;
}

static esp_err_t transfer(fake_uart_t *uart, fake_file_t *file)
{
    dongle_m_xmodem_io_t io = {.context = uart, .read_byte = fake_read_byte, .write = fake_write};
    dongle_m_xmodem_reader_t reader = {.context = file, .read = fake_file_read};
    return dongle_m_xmodem_transfer(&io, &reader, file->length);
}

static void test_crc_and_packet(void)
{
    uint8_t data[DONGLE_M_XMODEM_BLOCK_SIZE] = {0};
    uint8_t packet[DONGLE_M_XMODEM_PACKET_SIZE];

    memcpy(data, "123456789", 9);
    assert(dongle_m_xmodem_crc16(data, 9) == 0x31c3);
    assert(dongle_m_xmodem_build_packet(0xff, data, packet) == sizeof(packet));
    assert(packet[0] == 1 && packet[1] == 0xff && packet[2] == 0);
    assert(packet[sizeof(packet) - 2] == (uint8_t)(dongle_m_xmodem_crc16(data, sizeof(data)) >> 8));
}

static void test_nak_retries_and_partial_padding(void)
{
    int responses[4 + sizeof(complete_status) - 1];
    static const uint8_t input[] = {1, 2, 3};
    responses[0] = C; responses[1] = NAK; responses[2] = ACK; responses[3] = ACK;
    for (size_t index = 0; index < sizeof(complete_status) - 1; index++) responses[4 + index] = complete_status[index];
    fake_uart_t uart = {.responses = responses, .response_count = sizeof(responses) / sizeof(responses[0])};
    fake_file_t file = {.data = input, .length = sizeof(input)};

    assert(transfer(&uart, &file) == ESP_OK);
    assert(uart.write_count == 3); /* retransmitted packet, then EOT */
    assert(uart.write_lengths[0] == DONGLE_M_XMODEM_PACKET_SIZE);
    assert(memcmp(uart.writes + uart.write_offsets[0], uart.writes + uart.write_offsets[1], DONGLE_M_XMODEM_PACKET_SIZE) == 0);
    assert(uart.writes[uart.write_offsets[0] + 3] == 1);
    assert(uart.writes[uart.write_offsets[0] + 6] == 0x1a);
    assert(uart.write_lengths[2] == 1 && uart.writes[uart.write_offsets[2]] == 4);
}

static void test_sequence_wraps_after_255(void)
{
    static uint8_t input[256 * DONGLE_M_XMODEM_BLOCK_SIZE];
    static int responses[258 + sizeof(complete_status) - 1];
    fake_uart_t uart;
    fake_file_t file = {.data = input, .length = sizeof(input)};

    responses[0] = C;
    for (size_t index = 1; index < 258; index++) {
        responses[index] = ACK;
    }
    for (size_t index = 0; index < sizeof(complete_status) - 1; index++) responses[258 + index] = complete_status[index];
    memset(&uart, 0, sizeof(uart));
    uart.responses = responses;
    uart.response_count = sizeof(responses) / sizeof(responses[0]);
    assert(transfer(&uart, &file) == ESP_OK);
    assert(uart.writes[uart.write_offsets[0] + 1] == 1);
    assert(uart.writes[uart.write_offsets[254] + 1] == 255);
    assert(uart.writes[uart.write_offsets[255] + 1] == 0);
}

static void test_delayed_start_cancel_and_truncated_input(void)
{
    static const uint8_t input[] = {1, 2, 3, 4};
    int delayed[5 + sizeof(complete_status) - 1];
    static const int cancelled[] = {C, CAN};
    static const int missing[60] = {
        -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1,
        -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1,
        -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1,
        -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1,
    };
    delayed[0] = -1; delayed[1] = -1; delayed[2] = C; delayed[3] = ACK; delayed[4] = ACK;
    for (size_t index = 0; index < sizeof(complete_status) - 1; index++) delayed[5 + index] = complete_status[index];
    fake_uart_t uart = {.responses = delayed, .response_count = sizeof(delayed) / sizeof(delayed[0])};
    fake_file_t file = {.data = input, .length = sizeof(input)};

    assert(transfer(&uart, &file) == ESP_OK);
    uart = (fake_uart_t){.responses = cancelled, .response_count = sizeof(cancelled) / sizeof(cancelled[0])};
    file = (fake_file_t){.data = input, .length = sizeof(input)};
    assert(transfer(&uart, &file) == ESP_ERR_INVALID_RESPONSE);
    assert(uart.write_count == 2 && uart.writes[uart.write_offsets[1]] == CAN);
    uart = (fake_uart_t){.responses = missing, .response_count = sizeof(missing) / sizeof(missing[0])};
    file = (fake_file_t){.data = input, .length = sizeof(input)};
    assert(transfer(&uart, &file) == ESP_ERR_TIMEOUT);
    assert(uart.write_count == 1 && uart.write_lengths[0] == 2);
    uart = (fake_uart_t){.responses = delayed, .response_count = sizeof(delayed) / sizeof(delayed[0])};
    file = (fake_file_t){.data = input, .length = sizeof(input), .truncate = true};
    assert(transfer(&uart, &file) == ESP_ERR_INVALID_SIZE);
}

static void test_start_window_accepts_late_crc_request(void)
{
    enum { delayed_reads = 32 };
    static const uint8_t input[] = {1};
    int responses[delayed_reads + 3 + sizeof(complete_status) - 1];
    fake_uart_t uart;
    fake_file_t file = {.data = input, .length = sizeof(input)};

    for (size_t index = 0; index < delayed_reads; index++) {
        responses[index] = -1;
    }
    responses[delayed_reads] = C;
    responses[delayed_reads + 1] = ACK;
    responses[delayed_reads + 2] = ACK;
    for (size_t index = 0; index < sizeof(complete_status) - 1; index++) {
        responses[delayed_reads + 3 + index] = complete_status[index];
    }
    uart = (fake_uart_t){.responses = responses, .response_count = sizeof(responses) / sizeof(responses[0])};
    assert(transfer(&uart, &file) == ESP_OK);
    assert(uart.write_count == 3 && uart.write_lengths[0] == DONGLE_M_XMODEM_PACKET_SIZE);
}

static void test_retry_exhaustion_is_bounded(void)
{
    static const uint8_t input[] = {1};
    static const int responses[] = {C, NAK, NAK, NAK, NAK, NAK, NAK, NAK, NAK, NAK, NAK};
    fake_uart_t uart = {.responses = responses, .response_count = sizeof(responses) / sizeof(responses[0])};
    fake_file_t file = {.data = input, .length = sizeof(input)};

    assert(transfer(&uart, &file) == ESP_ERR_TIMEOUT);
    assert(uart.write_count == 11); /* ten packet attempts, then CAN CAN */
    assert(uart.write_lengths[10] == 2 && uart.writes[uart.write_offsets[10]] == CAN);
}

static void test_bootloader_completion_failure_and_provisional_timeout(void)
{
    static const char aborted[] = "Serial upload aborted: BL_ERR_CRC\r\n";
    int failed[3 + sizeof(aborted) - 1];
    static const int no_status[] = {C, ACK, ACK};
    static const uint8_t input[] = {1};
    fake_uart_t uart;
    fake_file_t file = {.data = input, .length = sizeof(input)};

    failed[0] = C; failed[1] = ACK; failed[2] = ACK;
    for (size_t index = 0; index < sizeof(aborted) - 1; index++) failed[3 + index] = aborted[index];
    uart = (fake_uart_t){.responses = failed, .response_count = sizeof(failed) / sizeof(failed[0])};
    assert(transfer(&uart, &file) == ESP_ERR_INVALID_RESPONSE);
    assert(uart.write_count == 3 && uart.writes[uart.write_offsets[2]] == CAN);

    uart = (fake_uart_t){.responses = no_status, .response_count = sizeof(no_status) / sizeof(no_status[0])};
    file.offset = 0;
    assert(transfer(&uart, &file) == ESP_OK);
    assert(uart.write_count == 3 && uart.writes[uart.write_offsets[2]] == 4);
}

static void test_delayed_completion_text_after_eot_ack(void)
{
    enum { delayed_reads = 24 };
    static const uint8_t input[] = {1};
    int responses[3 + delayed_reads + sizeof(complete_status) - 1];
    fake_uart_t uart;
    fake_file_t file = {.data = input, .length = sizeof(input)};

    responses[0] = C;
    responses[1] = ACK;
    responses[2] = ACK;
    for (size_t index = 0; index < delayed_reads; index++) {
        responses[3 + index] = -1;
    }
    for (size_t index = 0; index < sizeof(complete_status) - 1; index++) {
        responses[3 + delayed_reads + index] = complete_status[index];
    }
    uart = (fake_uart_t){.responses = responses, .response_count = sizeof(responses) / sizeof(responses[0])};
    assert(transfer(&uart, &file) == ESP_OK);
    assert(uart.write_count == 3 && uart.writes[uart.write_offsets[2]] == 4);
}

int main(void)
{
    test_crc_and_packet();
    test_nak_retries_and_partial_padding();
    test_sequence_wraps_after_255();
    test_delayed_start_cancel_and_truncated_input();
    test_start_window_accepts_late_crc_request();
    test_retry_exhaustion_is_bounded();
    test_bootloader_completion_failure_and_provisional_timeout();
    test_delayed_completion_text_after_eot_ack();
    return 0;
}
