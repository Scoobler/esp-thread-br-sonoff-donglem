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
#include "dongle_m_embedded_rcp.h"
#include "dongle_m_led.h"
#include "dongle_m_rcp_manager.h"
#include "dongle_m_rcp_manager_nvs.h"
#include "dongle_m_rcp_fault_injection.h"
#include "dongle_m_rcp_update.h"
#include "dongle_m_rcp_probe.h"
#include "dongle_m_usb_management.h"
#include "esp_br_board.h"
#include "esp_br_web.h"
#include "ot_examples_common.h"
#include "dongle_m_settings.h"

#define TAG "esp_ot_br"

extern const uint8_t server_cert_pem_start[] asm("_binary_ca_cert_pem_start");
extern const uint8_t server_cert_pem_end[] asm("_binary_ca_cert_pem_end");

/* ESP-IDF retains pointers into this object after esp_openthread_start(). */
static esp_openthread_config_t s_openthread_config;

static esp_err_t init_spiffs(void)
{
#if CONFIG_ESP_BR_DONGLE_M_RCP_RECOVERY && CONFIG_ESP_BR_DONGLE_M_RCP_RECOVERY_RUNTIME && CONFIG_AUTO_UPDATE_RCP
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

static void hold_rcp_fault(void)
{
    /* The REPL and status LED were initialized before probing.  Deliberately
     * never enter backbone/OpenThread setup or restart from this fault state. */
    ESP_LOGE(TAG, "RCP fault state active; USB console remains available for 'dongle rcp-status'");
    for (;;) vTaskDelay(pdMS_TO_TICKS(1000));
}

#if CONFIG_ESP_BR_BOARD_SONOFF_DONGLE_M
static const dongle_m_rcp_manager_nvs_t s_rcp_transaction_storage = {
    .namespace_name = "dongle_m_rcp", .record_key = "transaction_v2", .legacy_schema_key = "schema",
};

static esp_err_t validate_embedded_rcp(void *context, char sha256[65])
{
    (void)context;
    const dongle_m_embedded_rcp_t *bundle = dongle_m_embedded_rcp_get();
    if (bundle == NULL || bundle->sha256 == NULL) return ESP_ERR_NOT_FOUND;
    esp_err_t error = dongle_m_embedded_rcp_validate();
    if (error == ESP_OK) memcpy(sha256, bundle->sha256, sizeof(sha256[0]) * 65);
    return error;
}

static esp_err_t probe_embedded_rcp(void *context, dongle_m_rcp_observation_t *observation)
{
    (void)context;
    return dongle_m_rcp_probe_version(&observation->baud, observation->version, sizeof(observation->version));
}

static esp_err_t install_embedded_rcp(void *context)
{
    (void)context;
    return dongle_m_rcp_update_from_embedded();
}
#endif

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
#if CONFIG_ESP_BR_BOARD_SONOFF_DONGLE_M
    /* Essential diagnostics must survive an unavailable/exhausted RCP. */
    dongle_m_led_init();
    /* Give the USB management protocol an exclusive, bounded window before
     * the upstream REPL claims UART0. It never touches the MG24 UART. */
    ESP_ERROR_CHECK(dongle_m_usb_management_run());
#if CONFIG_OPENTHREAD_CLI
    ot_console_start();
#endif
    /* The manager re-validates before every destructive attempt; this catches
     * a bad linked bundle before network initialization as well. */
    ESP_ERROR_CHECK(dongle_m_embedded_rcp_validate());
#endif
    ESP_ERROR_CHECK(init_spiffs());
    ESP_ERROR_CHECK(esp_netif_init());
    ESP_ERROR_CHECK(esp_event_loop_create_default());

#if !CONFIG_OPENTHREAD_BR_AUTO_START && CONFIG_EXAMPLE_CONNECT_ETHERNET
// TODO: Add a mechanism for connecting ETH manually.
#error Currently we do not support a manual way to connect ETH, if you want to use ETH, please enable OPENTHREAD_BR_AUTO_START.
#endif

    ESP_ERROR_CHECK(mdns_init());
    ESP_ERROR_CHECK(mdns_hostname_set("esp-ot-br"));
#if CONFIG_ESP_BR_BOARD_SONOFF_DONGLE_M
    /* This registers the board command before RCP recovery.  It does not
     * select a backbone or start OpenThread. */
    dongle_m_settings_init();
#if CONFIG_ESP_BR_DONGLE_M_RCP_FAULT_INJECTION
    ESP_ERROR_CHECK(dongle_m_rcp_fault_injection_init());
#endif
#endif
#if CONFIG_OPENTHREAD_CLI_OTA
    esp_set_ota_server_cert((char *)server_cert_pem_start);
#endif

#if CONFIG_OPENTHREAD_BR_START_WEB && !CONFIG_ESP_BR_DONGLE_M_WEB_GATE
    esp_br_web_start("/spiffs");
#endif

#if CONFIG_ESP_BR_BOARD_SONOFF_DONGLE_M
    uint32_t detected_baud_rate;
    dongle_m_rcp_observation_t rcp_observation;
    const dongle_m_rcp_manager_ops_t rcp_manager = {
        .context = (void *)&s_rcp_transaction_storage,
        .load = dongle_m_rcp_manager_nvs_load,
        .save = dongle_m_rcp_manager_nvs_save,
        .validate_bundle = validate_embedded_rcp,
        .probe = probe_embedded_rcp,
        .install = install_embedded_rcp,
    };
    dongle_m_rcp_manager_ops_t active_rcp_manager = rcp_manager;
#if CONFIG_ESP_BR_DONGLE_M_RCP_FAULT_INJECTION
    dongle_m_rcp_fault_injection_wrap(&active_rcp_manager);
#endif
    esp_err_t probe_error = dongle_m_rcp_manager_start(&active_rcp_manager, &rcp_observation);
    if (probe_error != ESP_OK || !rcp_observation.operational) {
        dongle_m_led_start_rcp_fault();
        ESP_LOGE(TAG, "OpenThread will not start until a compatible MG24 RCP is connected");
        hold_rcp_fault();
        return;
    }
    detected_baud_rate = rcp_observation.baud;
    dongle_m_settings_cache_rcp(&rcp_observation);
    s_openthread_config.platform_config.radio_config.radio_uart_config.uart_config.baud_rate = detected_baud_rate;
#endif

    launch_openthread_border_router(&s_openthread_config, &rcp_update_config);
}
