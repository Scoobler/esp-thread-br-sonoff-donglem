#include "dongle_m_console.h"

#include <stdio.h>
#include <stdbool.h>
#include <stdint.h>
#include <string.h>

#include "driver/uart.h"
#include "driver/uart_vfs.h"
#include "esp_check.h"
#include "esp_console.h"
#include "esp_random.h"
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/task.h"
#include "sdkconfig.h"
#include "soc/soc_caps.h"

#include "dongle_m_usb_management.h"
#include "dongle_m_console_admission.h"

#if CONFIG_ESP_BR_BOARD_SONOFF_DONGLE_M

#define TAG "dongle_m_console"
#define CONSOLE_UART UART_NUM_0
#define CONSOLE_LINE_MAX 256
#define CONSOLE_PENDING_LINES 4
#define CONSOLE_READ_MS 20
#define RESERVATION_MS 1500
#define RESERVATION_LINE_MAX 112
#define RECOVERY_QUIET_MS 250
#define RECOVERY_MAX_MS 1000
#define RECOVERY_MAX_BYTES 4096

static QueueHandle_t s_commands;
static portMUX_TYPE s_state_mux = portMUX_INITIALIZER_UNLOCKED;
static bool s_busy;
static unsigned s_command_count;
static bool s_last_was_cr;
static uint8_t s_replay_input[128];
static size_t s_replay_length;
static size_t s_replay_offset;

static dongle_m_console_reservation_t s_reservation;

static void make_challenge(char output[33])
{
    static const char hex[] = "0123456789abcdef";
    for (size_t word = 0; word < 4; ++word) {
        uint32_t value = esp_random();
        for (size_t nibble = 0; nibble < 8; ++nibble) {
            output[word * 8 + nibble] = hex[(value >> (28 - nibble * 4)) & 0xf];
        }
    }
    output[32] = '\0';
}

static bool console_busy(void)
{
    taskENTER_CRITICAL(&s_state_mux);
    bool busy = s_busy;
    taskEXIT_CRITICAL(&s_state_mux);
    return busy;
}

static void set_console_busy(bool busy)
{
    taskENTER_CRITICAL(&s_state_mux);
    s_busy = busy;
    taskEXIT_CRITICAL(&s_state_mux);
}

static void write_text(const char *text)
{
    (void)uart_write_bytes(CONSOLE_UART, text, strlen(text));
}

/* Abnormal management return cannot complete the browser's CLOSE fence. Keep
 * the console editor out of the UART for a bounded quiet window and discard
 * any bytes delivered during it, so residual COBS/JSON input is not executed
 * as a command. Input delayed beyond this window is outside the guarantee. */
static void quarantine_abnormal_return(void)
{
    uint8_t discard[64];
    size_t total = 0;
    TickType_t start = xTaskGetTickCount();
    TickType_t quiet_deadline = start + pdMS_TO_TICKS(RECOVERY_QUIET_MS);
    while (total < RECOVERY_MAX_BYTES &&
           (int32_t)(xTaskGetTickCount() - (start + pdMS_TO_TICKS(RECOVERY_MAX_MS))) < 0 &&
           (int32_t)(xTaskGetTickCount() - quiet_deadline) < 0) {
        size_t room = RECOVERY_MAX_BYTES - total;
        int received = uart_read_bytes(CONSOLE_UART, discard, room < sizeof(discard) ? room : sizeof(discard),
                                       pdMS_TO_TICKS(10));
        if (received > 0) {
            total += (size_t)received;
            quiet_deadline = xTaskGetTickCount() + pdMS_TO_TICKS(RECOVERY_QUIET_MS);
        } else if (received < 0) {
            vTaskDelay(pdMS_TO_TICKS(10));
        }
    }
    if (total == RECOVERY_MAX_BYTES) (void)uart_flush_input(CONSOLE_UART);
}

static void write_control_response(const char *line)
{
    /* uart_write_bytes holds the driver TX mutex for this whole bounded write.
     * VFS console output writes a character at a time, so guard both sides of
     * the frame with CRLF to keep protocol records line-delimited even when a
     * command is printing concurrently. This never waits for command completion. */
    char framed[128];
    size_t length = dongle_m_console_format_control_response(framed, sizeof(framed), line);
    if (length != 0) (void)uart_write_bytes(CONSOLE_UART, framed, length);
}

static void send_busy(const char *nonce)
{
    char response[64];
    snprintf(response, sizeof(response), "DMCON/1 BUSY %s", nonce);
    write_control_response(response);
}

static bool is_management_command(const char *input)
{
    char copy[CONSOLE_LINE_MAX];
    char *argv[32];
    size_t length = strlen(input);
    if (length >= sizeof(copy)) return false;
    memcpy(copy, input, length + 1);
    size_t argc = esp_console_split_argv(copy, argv, sizeof(argv) / sizeof(argv[0]));
    return argc == 3 && strcmp(argv[0], "dongle") == 0 && strcmp(argv[1], "usb-management") == 0;
}

static void expire_reservation(void)
{
    if (s_reservation.active && (int32_t)(xTaskGetTickCount() - s_reservation.expires) >= 0) {
        memset(&s_reservation, 0, sizeof(s_reservation));
    }
}

static void handle_control_line(const char *line)
{
    char nonce[33];
    char challenge[33];
    dongle_m_console_control_t control = dongle_m_console_parse_control_line(line, nonce, challenge);
    if (control == DONGLE_M_CONSOLE_CONTROL_RESERVE) {
        char challenge_value[33];
        make_challenge(challenge_value);
        dongle_m_console_admission_result_t result = dongle_m_console_reserve(
            &s_reservation, nonce, challenge_value, xTaskGetTickCount(),
            pdMS_TO_TICKS(RESERVATION_MS), console_busy());
        if (result == DONGLE_M_CONSOLE_ADMISSION_BUSY) {
            send_busy(nonce);
            return;
        }
        if (result != DONGLE_M_CONSOLE_ADMISSION_RESERVED) return;
        char response[112];
        snprintf(response, sizeof(response), "DMCON/1 CHALLENGE %s %s", nonce, s_reservation.challenge);
        write_control_response(response);
        return;
    }
    if (control != DONGLE_M_CONSOLE_CONTROL_ACTIVATE) return;
    dongle_m_console_admission_result_t result = dongle_m_console_activate(
        &s_reservation, nonce, challenge, xTaskGetTickCount(), console_busy());
    if (result == DONGLE_M_CONSOLE_ADMISSION_BUSY) {
        send_busy(nonce);
        return;
    }
    if (result != DONGLE_M_CONSOLE_ADMISSION_ACCEPTED) return;
    set_console_busy(true);
    esp_err_t management_result = dongle_m_usb_management_command();
    s_replay_length = dongle_m_usb_management_take_console_input(s_replay_input, sizeof(s_replay_input));
    s_replay_offset = 0;
    if (management_result != ESP_OK) quarantine_abnormal_return();
    set_console_busy(false);
}

static void dispatch_task(void *arg)
{
    (void)arg;
    char line[CONSOLE_LINE_MAX];
    for (;;) {
        if (xQueueReceive(s_commands, line, portMAX_DELAY) != pdTRUE) continue;
        int command_result = 0;
        esp_err_t err = esp_console_run(line, &command_result);
        if (err == ESP_ERR_NOT_FOUND) write_text("Unrecognized command\r\n");
        else if (err != ESP_OK) write_text("Invalid command line\r\n");
        else if (command_result != 0) write_text("Command failed\r\n");

        taskENTER_CRITICAL(&s_state_mux);
        if (s_command_count != 0) --s_command_count;
        s_busy = s_command_count != 0;
        taskEXIT_CRITICAL(&s_state_mux);
    }
}

static void console_task(void *arg)
{
    (void)arg;
    char line[CONSOLE_LINE_MAX] = {0};
    size_t length = 0;
    bool overflow = false;
    bool control_line = false;
    bool prompt_needed = false;
    char control[RESERVATION_LINE_MAX] = {0};
    size_t control_length = 0;

    write_text("dongle> ");
    for (;;) {
        bool busy_now = console_busy();
        if (prompt_needed && !busy_now) {
            write_text("\r\ndongle> ");
            if (length != 0) (void)uart_write_bytes(CONSOLE_UART, line, length);
            prompt_needed = false;
        }
        uint8_t byte;
        int received;
        if (s_replay_offset < s_replay_length) {
            byte = s_replay_input[s_replay_offset++];
            received = 1;
            if (s_replay_offset == s_replay_length) s_replay_offset = s_replay_length = 0;
        } else {
            received = uart_read_bytes(CONSOLE_UART, &byte, 1, pdMS_TO_TICKS(CONSOLE_READ_MS));
        }
        if (received <= 0) {
            expire_reservation();
            if (received < 0) {
                (void)uart_flush_input(CONSOLE_UART);
                vTaskDelay(pdMS_TO_TICKS(10));
            }
            continue;
        }

        if (control_line) {
            if (control_length + 1 < sizeof(control)) control[control_length++] = (char)byte;
            else { control_line = false; control_length = 0; }
            if (byte == '\n' && control_line) {
                control[control_length] = '\0';
                handle_control_line(control);
                control_line = false;
                control_length = 0;
                s_last_was_cr = false;
                if (!console_busy()) write_text("dongle> ");
            }
            continue;
        }

        if (byte == 0x1d) {
            /* Explicit management activation is the only operation that clears
             * an unfinished human line. */
            while (length != 0) { write_text("\b \b"); --length; }
            line[0] = '\0';
            overflow = false;
            s_last_was_cr = false;
            write_text("\r\n");
            control_line = true;
            control[0] = (char)byte;
            control_length = 1;
            continue;
        }

        if (byte == '\r' || byte == '\n') {
            if (byte == '\n' && s_last_was_cr) { s_last_was_cr = false; continue; }
            s_last_was_cr = byte == '\r';
            write_text("\r\n");
            if (overflow) {
                write_text("Input line too long\r\n");
            } else if (length != 0) {
                line[length] = '\0';
                if (is_management_command(line)) {
                    if (console_busy()) write_text("BUSY\r\n");
                    else {
                        set_console_busy(true);
                        esp_err_t management_result = dongle_m_usb_management_command();
                        s_replay_length = dongle_m_usb_management_take_console_input(s_replay_input, sizeof(s_replay_input));
                        s_replay_offset = 0;
                        if (management_result != ESP_OK) quarantine_abnormal_return();
                        set_console_busy(false);
                    }
                } else {
                    taskENTER_CRITICAL(&s_state_mux);
                    ++s_command_count;
                    s_busy = true;
                    taskEXIT_CRITICAL(&s_state_mux);
                    bool queue_ok = xQueueSend(s_commands, line, 0) == pdTRUE;
                    if (!queue_ok) {
                        taskENTER_CRITICAL(&s_state_mux);
                        if (s_command_count != 0) --s_command_count;
                        s_busy = s_command_count != 0;
                        taskEXIT_CRITICAL(&s_state_mux);
                    }
                    if (!queue_ok) write_text("Command queue full; line rejected\r\n");
                    else prompt_needed = true;
                }
            }
            memset(line, 0, sizeof(line));
            length = 0;
            overflow = false;
            if (!prompt_needed && !console_busy()) write_text("dongle> ");
            continue;
        }
        s_last_was_cr = false;

        if (byte == 0x03) { /* Ctrl-C safely cancels only the current line. */
            length = 0;
            overflow = false;
            line[0] = '\0';
            if (console_busy()) write_text("^C\r\n");
            else write_text("^C\r\ndongle> ");
            continue;
        }
        if (byte == 0x15) { /* Ctrl-U clears the current line. */
            while (length != 0) { if (!console_busy()) write_text("\b \b"); --length; }
            overflow = false;
            line[0] = '\0';
            continue;
        }
        if (byte == 0x08 || byte == 0x7f) {
            if (length != 0) { --length; line[length] = '\0'; if (!console_busy()) write_text("\b \b"); }
            overflow = false;
            continue;
        }
        if (byte < 0x20 || byte > 0x7e) continue;
        if (length + 1 < sizeof(line)) {
            line[length++] = (char)byte;
            line[length] = '\0';
            if (!console_busy()) (void)uart_write_bytes(CONSOLE_UART, &byte, 1);
        } else {
            overflow = true;
        }
    }
}

esp_err_t dongle_m_console_start(void)
{
    esp_console_dev_uart_config_t device = ESP_CONSOLE_DEV_UART_CONFIG_DEFAULT();
    uart_sclk_t clock_source = UART_SCLK_DEFAULT;
#if SOC_UART_SUPPORT_REF_TICK
    clock_source = UART_SCLK_REF_TICK;
#elif SOC_UART_SUPPORT_XTAL_CLK
    clock_source = UART_SCLK_XTAL;
#endif
    const uart_config_t uart_config = {
        .baud_rate = device.baud_rate,
        .data_bits = UART_DATA_8_BITS,
        .parity = UART_PARITY_DISABLE,
        .stop_bits = UART_STOP_BITS_1,
        .source_clk = clock_source,
    };
    ESP_RETURN_ON_ERROR(uart_param_config(device.channel, &uart_config), TAG, "UART config failed");
    ESP_RETURN_ON_ERROR(uart_set_pin(device.channel, device.tx_gpio_num, device.rx_gpio_num, -1, -1), TAG,
                        "UART pins failed");
    ESP_RETURN_ON_ERROR(uart_driver_install(device.channel, 256, 0, 0, NULL, 0), TAG, "UART install failed");
    uart_vfs_dev_port_set_rx_line_endings(device.channel, ESP_LINE_ENDINGS_CR);
    uart_vfs_dev_port_set_tx_line_endings(device.channel, ESP_LINE_ENDINGS_CRLF);
    uart_vfs_dev_use_driver(device.channel);

    esp_console_config_t config = ESP_CONSOLE_CONFIG_DEFAULT();
    config.max_cmdline_length = CONSOLE_LINE_MAX;
    ESP_RETURN_ON_ERROR(esp_console_init(&config), TAG, "console init failed");
    ESP_RETURN_ON_ERROR(esp_console_register_help_command(), TAG, "help registration failed");

    s_commands = xQueueCreate(CONSOLE_PENDING_LINES, CONSOLE_LINE_MAX);
    if (s_commands == NULL) return ESP_ERR_NO_MEM;
    if (xTaskCreate(dispatch_task, "dongle_cmd", 6144, NULL, 3, NULL) != pdPASS) return ESP_ERR_NO_MEM;
    if (xTaskCreate(console_task, "dongle_console", 4096, NULL, 4, NULL) != pdPASS) return ESP_ERR_NO_MEM;
    return ESP_OK;
}

#else

esp_err_t dongle_m_console_start(void) { return ESP_ERR_NOT_SUPPORTED; }

#endif
