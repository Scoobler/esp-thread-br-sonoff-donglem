/* SPDX-License-Identifier: CC0-1.0 */

#include "dongle_eth_link.h"
#include "sdkconfig.h"

#if CONFIG_ESP_BR_BOARD_ETH_CH390

#include <string.h>

#include "driver/gpio.h"
#include "driver/spi_master.h"
#include "esp_check.h"
#include "esp_eth.h"
#include "esp_eth_mac_ch390.h"
#include "esp_eth_phy_ch390.h"
#include "esp_event.h"
#include "esp_log.h"
#include "esp_mac.h"
#include "esp_netif.h"

#define TAG "link_eth_ch390"

static void on_eth_connected(void *arg, esp_event_base_t base, int32_t id, void *data)
{
    (void)base;
    (void)data;
    if (id == ETHERNET_EVENT_CONNECTED) {
        esp_err_t err = esp_netif_create_ip6_linklocal((esp_netif_t *)arg);
        if (err != ESP_OK) {
            ESP_LOGW(TAG, "Failed to create IPv6 link-local on Ethernet netif: %s", esp_err_to_name(err));
        }
    }
}

esp_err_t dongle_eth_link_connect(void)
{
    esp_err_t ret = ESP_OK;
    bool spi_bus_initialized = false;
    bool eth_event_registered = false;
    bool eth_start_attempted = false;
    esp_eth_mac_t *mac = NULL;
    esp_eth_phy_t *phy = NULL;
    esp_eth_handle_t eth_handle = NULL;
    esp_netif_t *eth_netif = NULL;
    esp_eth_netif_glue_handle_t eth_glue = NULL;
    esp_event_handler_instance_t eth_event_instance = NULL;

    esp_err_t err = gpio_install_isr_service(0);
    if (err != ESP_OK && err != ESP_ERR_INVALID_STATE) {
        ESP_RETURN_ON_ERROR(err, TAG, "Failed to install GPIO ISR service");
    }

    spi_bus_config_t buscfg = {
        .miso_io_num = CONFIG_ESP_BR_BOARD_CH390_SPI_MISO_GPIO,
        .mosi_io_num = CONFIG_ESP_BR_BOARD_CH390_SPI_MOSI_GPIO,
        .sclk_io_num = CONFIG_ESP_BR_BOARD_CH390_SPI_SCLK_GPIO,
        .quadwp_io_num = -1,
        .quadhd_io_num = -1,
    };
    err = spi_bus_initialize((spi_host_device_t)CONFIG_ESP_BR_BOARD_CH390_SPI_HOST, &buscfg, SPI_DMA_CH_AUTO);
    if (err == ESP_OK) {
        spi_bus_initialized = true;
    } else if (err != ESP_ERR_INVALID_STATE) {
        ESP_RETURN_ON_ERROR(err, TAG, "Failed to initialize CH390 SPI bus");
    }

    spi_device_interface_config_t spi_devcfg = {
        .mode = 0,
        .clock_speed_hz = CONFIG_ESP_BR_BOARD_CH390_SPI_CLOCK_MHZ * 1000 * 1000,
        .queue_size = 16,
        .spics_io_num = CONFIG_ESP_BR_BOARD_CH390_SPI_CS_GPIO,
    };

    eth_ch390_config_t ch390_config =
        ETH_CH390_DEFAULT_CONFIG((spi_host_device_t)CONFIG_ESP_BR_BOARD_CH390_SPI_HOST, &spi_devcfg);
    ch390_config.int_gpio_num = CONFIG_ESP_BR_BOARD_CH390_SPI_INT_GPIO;

    eth_mac_config_t mac_config = ETH_MAC_DEFAULT_CONFIG();
    mac_config.rx_task_stack_size = 4096;
    mac = esp_eth_mac_new_ch390(&ch390_config, &mac_config);
    ESP_GOTO_ON_FALSE(mac != NULL, ESP_FAIL, err, TAG, "Failed to create CH390 MAC");

    eth_phy_config_t phy_config = ETH_PHY_DEFAULT_CONFIG();
    phy_config.phy_addr = ESP_ETH_PHY_ADDR_AUTO;
    phy_config.reset_gpio_num = -1;
    phy = esp_eth_phy_new_ch390(&phy_config);
    ESP_GOTO_ON_FALSE(phy != NULL, ESP_FAIL, err, TAG, "Failed to create CH390 PHY");

    esp_eth_config_t eth_config = ETH_DEFAULT_CONFIG(mac, phy);
    ESP_GOTO_ON_ERROR(esp_eth_driver_install(&eth_config, &eth_handle), err, TAG, "Failed to install CH390 driver");

    uint8_t eth_mac[6] = {0};
    bool has_mac = (esp_eth_ioctl(eth_handle, ETH_CMD_G_MAC_ADDR, eth_mac) == ESP_OK);
    uint8_t zeros[6] = {0};
    if (!has_mac || memcmp(eth_mac, zeros, sizeof(zeros)) == 0) {
        ESP_GOTO_ON_ERROR(esp_read_mac(eth_mac, ESP_MAC_ETH), err, TAG, "Failed to read fallback ETH MAC");
        ESP_GOTO_ON_ERROR(esp_eth_ioctl(eth_handle, ETH_CMD_S_MAC_ADDR, eth_mac), err, TAG,
                          "Failed to set fallback ETH MAC");
    }

    esp_netif_config_t netif_cfg = ESP_NETIF_DEFAULT_ETH();
    eth_netif = esp_netif_new(&netif_cfg);
    ESP_GOTO_ON_FALSE(eth_netif != NULL, ESP_ERR_NO_MEM, err, TAG, "Failed to create ETH_DEF netif");

    eth_glue = esp_eth_new_netif_glue(eth_handle);
    ESP_GOTO_ON_FALSE(eth_glue != NULL, ESP_ERR_NO_MEM, err, TAG, "Failed to create CH390 netif glue");

    ESP_GOTO_ON_ERROR(esp_netif_attach(eth_netif, eth_glue), err, TAG, "Failed to attach CH390 driver to netif");
    ESP_GOTO_ON_ERROR(esp_event_handler_instance_register(ETH_EVENT, ETHERNET_EVENT_CONNECTED, on_eth_connected,
                                                          eth_netif, &eth_event_instance),
                      err, TAG, "Failed to register CH390 IPv6 link-local handler");
    eth_event_registered = true;

    eth_start_attempted = true;
    ESP_GOTO_ON_ERROR(esp_eth_start(eth_handle), err, TAG, "Failed to start CH390 Ethernet");

    ESP_LOGI(TAG, "CH390 SPI Ethernet started (CLK=%d, MOSI=%d, MISO=%d, CS=%d, INT=%d, %d MHz)",
             CONFIG_ESP_BR_BOARD_CH390_SPI_SCLK_GPIO, CONFIG_ESP_BR_BOARD_CH390_SPI_MOSI_GPIO,
             CONFIG_ESP_BR_BOARD_CH390_SPI_MISO_GPIO, CONFIG_ESP_BR_BOARD_CH390_SPI_CS_GPIO,
             CONFIG_ESP_BR_BOARD_CH390_SPI_INT_GPIO, CONFIG_ESP_BR_BOARD_CH390_SPI_CLOCK_MHZ);
    return ESP_OK;

err:
    if (eth_handle != NULL) {
        /* Quiesce RX delivery before tearing down netif/glue in case esp_eth_start() enabled RX before failing. */
        (void)esp_eth_update_input_path(eth_handle, NULL, NULL);
    }
    if (eth_start_attempted && eth_handle != NULL) {
        (void)esp_eth_stop(eth_handle);
    }
    if (eth_event_registered) {
        (void)esp_event_handler_instance_unregister(ETH_EVENT, ETHERNET_EVENT_CONNECTED, eth_event_instance);
    }
    if (eth_glue != NULL) {
        (void)esp_eth_del_netif_glue(eth_glue);
    }
    if (eth_handle != NULL) {
        esp_err_t uninstall_err = esp_eth_driver_uninstall(eth_handle);
        if (uninstall_err != ESP_OK) {
            ESP_LOGE(TAG, "Failed to uninstall CH390 driver cleanly (%s); retaining netif and driver resources",
                     esp_err_to_name(uninstall_err));
            return ret;
        }
    }
    if (mac != NULL) {
        /* If esp_eth_driver_install() failed after mac->init(), remove the INT ISR before freeing MAC. */
        (void)gpio_isr_handler_remove(CONFIG_ESP_BR_BOARD_CH390_SPI_INT_GPIO);
    }
    if (phy != NULL) {
        (void)phy->del(phy);
    }
    if (mac != NULL) {
        (void)mac->del(mac);
    }
    if (eth_netif != NULL) {
        esp_netif_destroy(eth_netif);
    }
    if (spi_bus_initialized) {
        (void)spi_bus_free((spi_host_device_t)CONFIG_ESP_BR_BOARD_CH390_SPI_HOST);
    }
    return ret;
}

#endif
