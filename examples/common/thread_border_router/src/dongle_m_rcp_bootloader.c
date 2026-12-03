/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: CC0-1.0
 */

#include "dongle_m_rcp_bootloader.h"

#include <stdbool.h>
#include <stdint.h>
#include <string.h>

#include "driver/gpio.h"
#include "driver/uart.h"
#include "esp_log.h"
#include "sdkconfig.h"

#if CONFIG_ESP_BR_BOARD_SONOFF_DONGLE_M

#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

/* SONOFF's Dongle-M ESPHome configuration uses 100 ms control-pin guards:
 * boot select, reset assertion, then reset release. The GPIO12 strapping pin
 * is always returned to an input with a pull-down after a session. */
#define DONGLE_M_BOOTLOADER_BAUD 115200
#define DONGLE_M_CONTROL_GUARD_MS 100
#define DONGLE_M_READY_TIMEOUT_MS 2000
#define DONGLE_M_UART_RX_BUFFER_SIZE 256
#define DONGLE_M_UART_READ_INTERVAL_MS 20
#define DONGLE_M_UART_RESPONSE_MAX 256

static const char *TAG = "dongle_m_rcp_boot";
static bool s_session_active;
static bool s_uart_owned;

static void delay_ms(uint32_t milliseconds)
{
    vTaskDelay(pdMS_TO_TICKS(milliseconds));
}

static esp_err_t release_boot_select(void)
{
    esp_err_t first_error = ESP_OK;
    esp_err_t error;

    /* Do not use GPIO hold: a held high GPIO12 could affect an ESP32 reset. */
    error = gpio_hold_dis(CONFIG_PIN_TO_RCP_BOOT);
    if (error != ESP_OK) {
        first_error = error;
    }
    error = gpio_set_direction(CONFIG_PIN_TO_RCP_BOOT, GPIO_MODE_OUTPUT);
    if (error != ESP_OK && first_error == ESP_OK) {
        first_error = error;
    }
    error = gpio_set_level(CONFIG_PIN_TO_RCP_BOOT, 0);
    if (error != ESP_OK && first_error == ESP_OK) {
        first_error = error;
    }
    error = gpio_set_direction(CONFIG_PIN_TO_RCP_BOOT, GPIO_MODE_INPUT);
    if (error != ESP_OK && first_error == ESP_OK) {
        first_error = error;
    }
    error = gpio_set_pull_mode(CONFIG_PIN_TO_RCP_BOOT, GPIO_PULLDOWN_ONLY);
    if (error != ESP_OK && first_error == ESP_OK) {
        first_error = error;
    }
    return first_error;
}

static esp_err_t set_boot_select(bool selected)
{
    esp_err_t error = gpio_set_direction(CONFIG_PIN_TO_RCP_BOOT, GPIO_MODE_OUTPUT);
    if (error != ESP_OK) {
        return error;
    }
    return gpio_set_level(CONFIG_PIN_TO_RCP_BOOT, selected ? 1 : 0);
}

static esp_err_t set_reset_asserted(bool asserted)
{
    return gpio_set_level(CONFIG_PIN_TO_RCP_RESET, asserted ? 0 : 1);
}

static esp_err_t prepare_control_pins(void)
{
    esp_err_t error;

    /* First make the strapping pin benign, before configuring the reset line. */
    error = release_boot_select();
    if (error != ESP_OK) {
        return error;
    }
    error = gpio_set_pull_mode(CONFIG_PIN_TO_RCP_RESET, GPIO_FLOATING);
    if (error != ESP_OK) {
        return error;
    }
    error = gpio_set_direction(CONFIG_PIN_TO_RCP_RESET, GPIO_MODE_OUTPUT);
    if (error != ESP_OK) {
        return error;
    }
    return gpio_set_level(CONFIG_PIN_TO_RCP_RESET, 1); /* reset is active low */
}

static esp_err_t install_bootloader_uart(void)
{
    const uart_config_t config = {
        .baud_rate = DONGLE_M_BOOTLOADER_BAUD,
        .data_bits = UART_DATA_8_BITS,
        .parity = UART_PARITY_DISABLE,
        .stop_bits = UART_STOP_BITS_1,
        .flow_ctrl = UART_HW_FLOWCTRL_DISABLE,
        .rx_flow_ctrl_thresh = 0,
        .source_clk = UART_SCLK_DEFAULT,
    };
    esp_err_t error;

    if (uart_is_driver_installed(CONFIG_ESP_BR_RCP_UART_PORT)) {
        ESP_LOGE(TAG, "UART%d is already owned; refusing to disturb Spinel", CONFIG_ESP_BR_RCP_UART_PORT);
        return ESP_ERR_INVALID_STATE;
    }
    s_uart_owned = true;
    error = uart_param_config(CONFIG_ESP_BR_RCP_UART_PORT, &config);
    if (error != ESP_OK) {
        return error;
    }
    /* uart_set_pin() takes the host TX pin first. CONFIG_PIN_TO_RCP_TX is the
     * MG24 TX pin, which is connected to host RX on the Dongle-M. */
    error = uart_set_pin(CONFIG_ESP_BR_RCP_UART_PORT, CONFIG_PIN_TO_RCP_RX, CONFIG_PIN_TO_RCP_TX, UART_PIN_NO_CHANGE,
                         UART_PIN_NO_CHANGE);
    if (error != ESP_OK) {
        return error;
    }
    error = uart_driver_install(CONFIG_ESP_BR_RCP_UART_PORT, DONGLE_M_UART_RX_BUFFER_SIZE, 0, 0, NULL, 0);
    if (error == ESP_OK) {
        (void)uart_flush_input(CONFIG_ESP_BR_RCP_UART_PORT);
    }
    return error;
}

static esp_err_t release_bootloader_uart(void)
{
    esp_err_t first_error = ESP_OK;

    if (!s_uart_owned) {
        return ESP_OK;
    }
    if (uart_is_driver_installed(CONFIG_ESP_BR_RCP_UART_PORT)) {
        esp_err_t error = uart_driver_delete(CONFIG_ESP_BR_RCP_UART_PORT);
        if (error != ESP_OK) {
            ESP_LOGE(TAG, "UART%d cleanup failed: %s", CONFIG_ESP_BR_RCP_UART_PORT, esp_err_to_name(error));
            first_error = error;
        }
    }
    if (first_error == ESP_OK) {
        /* The next owner configures the UART matrix. Do not leave bootloader
         * TX driving GPIO17. */
        esp_err_t error = gpio_reset_pin(CONFIG_PIN_TO_RCP_TX);
        if (error != ESP_OK) {
            first_error = error;
        }
        error = gpio_reset_pin(CONFIG_PIN_TO_RCP_RX);
        if (error != ESP_OK && first_error == ESP_OK) {
            first_error = error;
        }
    }
    if (first_error == ESP_OK) {
        s_uart_owned = false;
    }
    return first_error;
}

static void log_bootloader_response(const uint8_t *response, size_t length)
{
    char printable[DONGLE_M_UART_RESPONSE_MAX + 1];
    size_t printable_length = length < DONGLE_M_UART_RESPONSE_MAX ? length : DONGLE_M_UART_RESPONSE_MAX;

    for (size_t index = 0; index < printable_length; index++) {
        uint8_t byte = response[index];
        printable[index] = (byte == '\r' || byte == '\n' || (byte >= 0x20 && byte <= 0x7e)) ? (char)byte : '.';
    }
    printable[printable_length] = '\0';
    if (printable_length > 0) {
        ESP_LOGI(TAG, "MG24 Gecko Bootloader response (%u bytes): %s", (unsigned int)length, printable);
    }
}

static esp_err_t wait_for_bootloader_prompt(void)
{
    uint8_t received[64];
    uint8_t response[DONGLE_M_UART_RESPONSE_MAX];
    size_t response_length = 0;
    const TickType_t timeout = pdMS_TO_TICKS(DONGLE_M_READY_TIMEOUT_MS);
    const TickType_t interval = pdMS_TO_TICKS(DONGLE_M_UART_READ_INTERVAL_MS);
    const TickType_t start = xTaskGetTickCount();
    dongle_m_rcp_bootloader_parser_t parser;

    dongle_m_rcp_bootloader_parser_init(&parser);
    while (xTaskGetTickCount() - start < timeout) {
        TickType_t elapsed = xTaskGetTickCount() - start;
        TickType_t remaining = timeout - elapsed;
        TickType_t wait = remaining < interval ? remaining : interval;
        int received_length = uart_read_bytes(CONFIG_ESP_BR_RCP_UART_PORT, received, sizeof(received), wait);
        if (received_length < 0) {
            ESP_LOGE(TAG, "UART%d read failed while waiting for Gecko Bootloader menu", CONFIG_ESP_BR_RCP_UART_PORT);
            return ESP_FAIL;
        }
        if (received_length > 0) {
            size_t copy_length = (size_t)received_length;
            if (copy_length > sizeof(response) - response_length) {
                copy_length = sizeof(response) - response_length;
            }
            if (copy_length > 0) {
                memcpy(response + response_length, received, copy_length);
                response_length += copy_length;
            }
            if (dongle_m_rcp_bootloader_parser_feed(&parser, received, (size_t)received_length)) {
                log_bootloader_response(response, response_length);
                ESP_LOGI(TAG, "Detected MG24 Gecko Bootloader prompt '%s'", DONGLE_M_RCP_BOOTLOADER_PROMPT);
                ESP_LOGI(TAG, "MG24 Gecko Bootloader menu is ready at %d baud (no upload selected)",
                         DONGLE_M_BOOTLOADER_BAUD);
                return ESP_OK;
            }
        }
    }

    log_bootloader_response(response, response_length);
    ESP_LOGW(TAG, "MG24 Gecko Bootloader did not present complete '%s' prompt within %u ms",
             DONGLE_M_RCP_BOOTLOADER_PROMPT, DONGLE_M_READY_TIMEOUT_MS);
    return ESP_ERR_TIMEOUT;
}

static esp_err_t reset_to_application(void)
{
    esp_err_t first_error = ESP_OK;
    esp_err_t error;

    /* De-select bootloader before reset, as specified by SONOFF's board YAML. */
    error = set_boot_select(false);
    if (error != ESP_OK) {
        first_error = error;
    }
    delay_ms(DONGLE_M_CONTROL_GUARD_MS);
    error = set_reset_asserted(true);
    if (error != ESP_OK) {
        if (first_error == ESP_OK) {
            first_error = error;
        }
    }
    delay_ms(DONGLE_M_CONTROL_GUARD_MS);
    error = set_reset_asserted(false);
    if (error != ESP_OK && first_error == ESP_OK) {
        first_error = error;
    }
    error = release_boot_select();
    if (error != ESP_OK && first_error == ESP_OK) {
        first_error = error;
    }
    return first_error;
}

esp_err_t dongle_m_rcp_bootloader_enter(void)
{
    esp_err_t error;

    if (s_session_active) {
        return ESP_ERR_INVALID_STATE;
    }
    if (uart_is_driver_installed(CONFIG_ESP_BR_RCP_UART_PORT)) {
        ESP_LOGE(TAG, "UART%d is already owned; refusing to disturb Spinel", CONFIG_ESP_BR_RCP_UART_PORT);
        return ESP_ERR_INVALID_STATE;
    }
    error = prepare_control_pins();
    if (error != ESP_OK) {
        ESP_LOGE(TAG, "Cannot prepare MG24 control GPIOs: %s", esp_err_to_name(error));
        return error;
    }
    /* Boot select must be stable before the active-low reset is asserted. */
    error = set_boot_select(false);
    if (error != ESP_OK) {
        goto cleanup;
    }
    delay_ms(DONGLE_M_CONTROL_GUARD_MS);
    error = set_boot_select(true);
    if (error != ESP_OK) {
        goto cleanup;
    }
    delay_ms(DONGLE_M_CONTROL_GUARD_MS);
    error = set_reset_asserted(true);
    if (error != ESP_OK) {
        goto cleanup;
    }
    delay_ms(DONGLE_M_CONTROL_GUARD_MS);
    error = set_reset_asserted(false);
    if (error != ESP_OK) {
        goto cleanup;
    }

    error = install_bootloader_uart();
    if (error != ESP_OK) {
        ESP_LOGE(TAG, "Cannot claim UART%d for MG24 Gecko Bootloader: %s", CONFIG_ESP_BR_RCP_UART_PORT,
                 esp_err_to_name(error));
        goto cleanup;
    }

    /* The standalone menu is intentionally entered with CR; option 1 and XMODEM
     * are owned by the next checkpoint and are never sent here. */
    const uint8_t carriage_return = '\r';
    ESP_LOGI(TAG, "Sending carriage return to MG24 Gecko Bootloader");
    if (uart_write_bytes(CONFIG_ESP_BR_RCP_UART_PORT, (const char *)&carriage_return, 1) != 1 ||
        uart_wait_tx_done(CONFIG_ESP_BR_RCP_UART_PORT, pdMS_TO_TICKS(100)) != ESP_OK) {
        ESP_LOGE(TAG, "Failed to send carriage return to MG24 Gecko Bootloader");
        error = ESP_FAIL;
        goto cleanup;
    }

    error = wait_for_bootloader_prompt();
    if (error == ESP_OK) {
        s_session_active = true;
        return ESP_OK;
    }

cleanup:
    /* No caller can recover a failed entry: restore the normal MG24 application. */
    if (reset_to_application() != ESP_OK) {
        ESP_LOGE(TAG, "Could not reset MG24 back to its application after bootloader error");
    }
    if (release_bootloader_uart() != ESP_OK) {
        ESP_LOGE(TAG, "MG24 bootloader UART%d cleanup was incomplete", CONFIG_ESP_BR_RCP_UART_PORT);
    }
    return error;
}

esp_err_t dongle_m_rcp_bootloader_exit(void)
{
    esp_err_t error;

    if (!s_session_active) {
        return ESP_ERR_INVALID_STATE;
    }
    error = reset_to_application();
    esp_err_t uart_error = release_bootloader_uart();
    s_session_active = false;
    if (error == ESP_OK && uart_error == ESP_OK) {
        ESP_LOGI(TAG, "MG24 reset to application; UART%d released", CONFIG_ESP_BR_RCP_UART_PORT);
    } else if (uart_error != ESP_OK) {
        ESP_LOGE(TAG, "MG24 bootloader exit left UART%d cleanup incomplete", CONFIG_ESP_BR_RCP_UART_PORT);
    }
    return error != ESP_OK ? error : uart_error;
}

#else

esp_err_t dongle_m_rcp_bootloader_enter(void)
{
    return ESP_ERR_NOT_SUPPORTED;
}

esp_err_t dongle_m_rcp_bootloader_exit(void)
{
    return ESP_ERR_NOT_SUPPORTED;
}

#endif
