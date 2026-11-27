/*
 * SPDX-FileCopyrightText: 2022 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#include <stdio.h>
#include <stdint.h>
#include <string.h>

#include "sdkconfig.h"

#include "esp_check.h"
#include "esp_err.h"
#include "esp_event.h"
#include "esp_log.h"
#include "esp_netif.h"
#include "esp_openthread.h"
#include "esp_openthread_border_router.h"
#include "esp_openthread_netif_glue.h"
#include "esp_openthread_types.h"
#include "esp_ot_config.h"
#include "esp_ot_ota_commands.h"
#include "esp_ot_wifi_cmd.h"
#include "esp_spiffs.h"
#include "esp_vfs_eventfd.h"
#include "mdns.h"
#include "nvs_flash.h"
#include "driver/uart.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

#include "border_router_launch.h"
#include "dongle_m_led.h"
#include "dongle_m_rcp_bootloader.h"
#include "dongle_m_rcp_probe.h"
#include "esp_br_board.h"
#include "esp_br_web.h"

#define TAG "esp_ot_br"

extern const uint8_t server_cert_pem_start[] asm("_binary_ca_cert_pem_start");
extern const uint8_t server_cert_pem_end[] asm("_binary_ca_cert_pem_end");

/* ESP-IDF retains pointers into this object after esp_openthread_start(). */
static esp_openthread_config_t s_openthread_config;

static esp_err_t init_spiffs(void)
{
#if CONFIG_AUTO_UPDATE_RCP
    esp_vfs_spiffs_conf_t rcp_fw_conf = {.base_path = "/" CONFIG_RCP_PARTITION_NAME,
                                         .partition_label = CONFIG_RCP_PARTITION_NAME,
                                         .max_files = 10,
                                         .format_if_mount_failed = false};
    ESP_RETURN_ON_ERROR(esp_vfs_spiffs_register(&rcp_fw_conf), TAG, "Failed to mount rcp firmware storage");
#endif
#if CONFIG_OPENTHREAD_BR_START_WEB && !CONFIG_ESP_BR_DONGLE_M_WEB_GATE
    esp_vfs_spiffs_conf_t web_server_conf = {
        .base_path = "/spiffs", .partition_label = "web_storage", .max_files = 10, .format_if_mount_failed = false};
    ESP_RETURN_ON_ERROR(esp_vfs_spiffs_register(&web_server_conf), TAG, "Failed to mount web storage");
#endif
    return ESP_OK;
}

void app_main(void)
{
    esp_br_board_log_profile();

    // Used eventfds:
    // * netif
    // * task queue
    // * border router
    size_t max_eventfd = 3;

#if CONFIG_OPENTHREAD_RADIO_SPINEL_SPI
    // * SpiSpinelInterface (The Spi Spinel Interface needs an eventfd.)
    max_eventfd++;
#endif
#if CONFIG_OPENTHREAD_RADIO_TREL
    // * TREL reception (The Thread Radio Encapsulation Link needs an eventfd for reception.)
    max_eventfd++;
#endif
    esp_vfs_eventfd_config_t eventfd_config = {
        .max_fds = max_eventfd,
    };

    s_openthread_config = (esp_openthread_config_t){
        .netif_config = ESP_NETIF_DEFAULT_OPENTHREAD(),
        .platform_config =
            {
                .radio_config = ESP_OPENTHREAD_DEFAULT_RADIO_CONFIG(),
                .host_config = ESP_OPENTHREAD_DEFAULT_HOST_CONFIG(),
                .port_config = ESP_OPENTHREAD_DEFAULT_PORT_CONFIG(),
            },
    };
    esp_rcp_update_config_t rcp_update_config = ESP_OPENTHREAD_RCP_UPDATE_CONFIG();
    ESP_ERROR_CHECK(esp_vfs_eventfd_register(&eventfd_config));

    ESP_ERROR_CHECK(nvs_flash_init());
    ESP_ERROR_CHECK(init_spiffs());
    ESP_ERROR_CHECK(esp_netif_init());
    ESP_ERROR_CHECK(esp_event_loop_create_default());

#if !CONFIG_OPENTHREAD_BR_AUTO_START && CONFIG_EXAMPLE_CONNECT_ETHERNET
// TODO: Add a mechanism for connecting ETH manually.
#error Currently we do not support a manual way to connect ETH, if you want to use ETH, please enable OPENTHREAD_BR_AUTO_START.
#endif

    ESP_ERROR_CHECK(mdns_init());
    ESP_ERROR_CHECK(mdns_hostname_set("esp-ot-br"));
#if CONFIG_OPENTHREAD_CLI_OTA
    esp_set_ota_server_cert((char *)server_cert_pem_start);
#endif

#if CONFIG_OPENTHREAD_BR_START_WEB && !CONFIG_ESP_BR_DONGLE_M_WEB_GATE
    esp_br_web_start("/spiffs");
#endif

#if CONFIG_ESP_BR_BOARD_SONOFF_DONGLE_M
#if CONFIG_ESP_BR_DONGLE_M_BOOTLOADER_DIAGNOSTIC
    ESP_LOGW(TAG, "Temporary MG24 bootloader diagnostic enabled; no firmware upload will be attempted");
    esp_err_t bootloader_error = dongle_m_rcp_bootloader_enter();
    if (bootloader_error == ESP_OK) {
        bootloader_error = dongle_m_rcp_bootloader_exit();
    }
    if (bootloader_error != ESP_OK) {
        ESP_LOGW(TAG, "MG24 bootloader diagnostic failed: %s; continuing with normal Spinel probe",
                 esp_err_to_name(bootloader_error));
    } else {
        ESP_LOGI(TAG, "MG24 bootloader diagnostic completed; UART%d is available for Spinel probe",
                 CONFIG_ESP_BR_RCP_UART_PORT);
    }
#endif
    uint32_t detected_baud_rate;
    esp_err_t probe_error = dongle_m_rcp_probe(&detected_baud_rate);
    if (probe_error != ESP_OK) {
        ESP_LOGE(TAG, "OpenThread will not start until a compatible MG24 RCP is connected");
        dongle_m_led_start_rcp_fault();
        vTaskDelay(portMAX_DELAY);
        return;
    }
    s_openthread_config.platform_config.radio_config.radio_uart_config.uart_config.baud_rate = detected_baud_rate;
#endif

    launch_openthread_border_router(&s_openthread_config, &rcp_update_config);
}
