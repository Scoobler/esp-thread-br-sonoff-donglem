/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: CC0-1.0
 */

#include "esp_br_board.h"

#include "esp_log.h"
#include "sdkconfig.h"

#define TAG "esp_br_board"

#if CONFIG_ESP_BR_BOARD_SONOFF_DONGLE_M
#if !CONFIG_IDF_TARGET_ESP32
#error "The Sonoff Dongle-M board profile requires the classic ESP32 target"
#endif
#if !CONFIG_ESPTOOLPY_FLASHSIZE_16MB
#error "The Sonoff Dongle-M board profile requires a 16 MB flash configuration"
#endif
#if !CONFIG_OPENTHREAD_RADIO_SPINEL_UART
#error "The Sonoff Dongle-M stock MG24 RCP requires Spinel UART"
#endif
#if CONFIG_AUTO_UPDATE_RCP
#error "Use the Dongle-M-specific RCP recovery controller instead of upstream AUTO_UPDATE_RCP"
#endif
#if CONFIG_OPENTHREAD_RX_ON_WHEN_IDLE
#error "The stock Sonoff MG24 RCP does not report RX_ON_WHEN_IDLE"
#endif
#if !CONFIG_EXAMPLE_CONNECT_ETHERNET || !CONFIG_EXAMPLE_USE_INTERNAL_ETHERNET || !CONFIG_EXAMPLE_ETH_PHY_IP101
#error "The Sonoff Dongle-M profile requires the ESP32 EMAC and IP101GA PHY"
#endif
#if !CONFIG_ETH_PHY_INTERFACE_RMII || !CONFIG_ETH_RMII_CLK_INPUT
#error "The Sonoff Dongle-M IP101GA must use RMII with its external clock on ESP32 GPIO0"
#endif

_Static_assert(CONFIG_ESP_BR_RCP_UART_PORT == 1, "Dongle-M MG24 must use UART1");
_Static_assert(CONFIG_PIN_TO_RCP_TX == 13, "Dongle-M host RX/RCP TX must use GPIO13");
_Static_assert(CONFIG_PIN_TO_RCP_RX == 17, "Dongle-M host TX/RCP RX must use GPIO17");
_Static_assert(CONFIG_PIN_TO_RCP_RESET == CONFIG_ESP_BR_BOARD_MG24_RESET_GPIO, "MG24 reset GPIO mismatch");
_Static_assert(CONFIG_PIN_TO_RCP_BOOT == CONFIG_ESP_BR_BOARD_MG24_CONTROL_GPIO, "MG24 bootloader GPIO mismatch");
_Static_assert(CONFIG_EXAMPLE_ETH_MDC_GPIO == CONFIG_ESP_BR_BOARD_ETH_MDC_GPIO, "Ethernet MDC GPIO mismatch");
_Static_assert(CONFIG_EXAMPLE_ETH_MDIO_GPIO == CONFIG_ESP_BR_BOARD_ETH_MDIO_GPIO, "Ethernet MDIO GPIO mismatch");
_Static_assert(CONFIG_EXAMPLE_ETH_PHY_RST_GPIO == CONFIG_ESP_BR_BOARD_ETH_RESET_GPIO, "Ethernet reset GPIO mismatch");
_Static_assert(CONFIG_EXAMPLE_ETH_PHY_ADDR == CONFIG_ESP_BR_BOARD_ETH_PHY_ADDR, "Ethernet PHY address mismatch");
_Static_assert(CONFIG_ETH_RMII_CLK_IN_GPIO == CONFIG_ESP_BR_BOARD_ETH_RMII_CLK_GPIO, "RMII clock GPIO mismatch");
#elif CONFIG_ESP_BR_BOARD_SONOFF_DONGLE_MP10
#if !CONFIG_IDF_TARGET_ESP32S3
#error "The Sonoff Dongle-MP10 board profile requires the ESP32-S3 target"
#endif
#if !CONFIG_ESPTOOLPY_FLASHSIZE_16MB
#error "The Sonoff Dongle-MP10 board profile requires a 16 MB flash configuration"
#endif
#if CONFIG_SPIRAM
#error "The Sonoff Dongle-MP10 profile keeps PSRAM disabled"
#endif
#if !CONFIG_OPENTHREAD_RADIO_SPINEL_UART
#error "The Sonoff Dongle-MP10 stock CC2674P10 RCP requires Spinel UART"
#endif
#if CONFIG_AUTO_UPDATE_RCP
#error "CC2674P10 automatic RCP update is intentionally unsupported in the Dongle-MP10 profile"
#endif
#if CONFIG_OPENTHREAD_RX_ON_WHEN_IDLE
#error "The stock Sonoff CC2674P10 RCP does not report RX_ON_WHEN_IDLE"
#endif

_Static_assert(CONFIG_ESP_BR_RCP_UART_PORT == 1, "Dongle-MP10 CC2674P10 must use UART1");
_Static_assert(CONFIG_PIN_TO_RCP_TX == 18, "Dongle-MP10 host RX/RCP TX must use GPIO18");
_Static_assert(CONFIG_PIN_TO_RCP_RX == 17, "Dongle-MP10 host TX/RCP RX must use GPIO17");
_Static_assert(CONFIG_PIN_TO_RCP_RESET == 21, "Dongle-MP10 CC2674P10 reset must use GPIO21");
_Static_assert(CONFIG_PIN_TO_RCP_BOOT == 16, "Dongle-MP10 CC2674P10 boot must use GPIO16");
_Static_assert(CONFIG_ESP_BR_BOARD_LED_RED_GPIO == 10, "Dongle-MP10 red LED must use GPIO10");
_Static_assert(CONFIG_ESP_BR_BOARD_LED_GREEN_GPIO == 11, "Dongle-MP10 green LED must use GPIO11");
_Static_assert(CONFIG_ESP_BR_BOARD_LED_BLUE_GPIO == 12, "Dongle-MP10 blue LED must use GPIO12");
_Static_assert(CONFIG_ESP_BR_BOARD_CH390_SPI_SCLK_GPIO == 42, "Dongle-MP10 CH390 SCLK must use GPIO42");
_Static_assert(CONFIG_ESP_BR_BOARD_CH390_SPI_MOSI_GPIO == 41, "Dongle-MP10 CH390 MOSI must use GPIO41");
_Static_assert(CONFIG_ESP_BR_BOARD_CH390_SPI_MISO_GPIO == 39, "Dongle-MP10 CH390 MISO must use GPIO39");
_Static_assert(CONFIG_ESP_BR_BOARD_CH390_SPI_CS_GPIO == 2, "Dongle-MP10 CH390 CS must use GPIO2");
_Static_assert(CONFIG_ESP_BR_BOARD_CH390_SPI_INT_GPIO == 38, "Dongle-MP10 CH390 INT must use GPIO38");

#include <stdbool.h>
#include <stdint.h>
#include "openthread/platform/radio.h"

void __real__ZN2ot6Spinel11RadioSpinel4InitEbbPNS0_12SpinelDriverEtb(
    void *self, bool skip_compat, bool reset_radio, void *driver, uint16_t required_caps, bool rcp_time_sync);

void __wrap__ZN2ot6Spinel11RadioSpinel4InitEbbPNS0_12SpinelDriverEtb(
    void *self, bool skip_compat, bool reset_radio, void *driver, uint16_t required_caps, bool rcp_time_sync)
{
    /* The stock Sonoff CC2674P10 OpenThread RCP does not advertise OT_RADIO_CAPS_RECEIVE_TIMING. */
    uint16_t adjusted = required_caps & ~(uint16_t)OT_RADIO_CAPS_RECEIVE_TIMING;
    ESP_LOGW(TAG, "CC2674P10 compatibility: masking OT_RADIO_CAPS_RECEIVE_TIMING (0x%04x -> 0x%04x)",
             required_caps, adjusted);
    __real__ZN2ot6Spinel11RadioSpinel4InitEbbPNS0_12SpinelDriverEtb(
        self, skip_compat, reset_radio, driver, adjusted, rcp_time_sync);
}
#endif

void esp_br_board_log_profile(void)
{
#if CONFIG_ESP_BR_BOARD_SONOFF_DONGLE_M
    ESP_LOGI(TAG, "Board profile: Sonoff Dongle-M (classic ESP32, 16 MB flash)");
    ESP_LOGI(TAG, "Stock MG24 RCP: UART%d, host RX GPIO%d, host TX GPIO%d, 8N1, no flow control",
             CONFIG_ESP_BR_RCP_UART_PORT, CONFIG_PIN_TO_RCP_TX, CONFIG_PIN_TO_RCP_RX);
    ESP_LOGI(TAG, "MG24 Spinel baud: probe 115200 first, then 460800 before OpenThread starts");
    ESP_LOGI(TAG, "MG24 control GPIOs: reset GPIO%d, bootloader GPIO%d (automatic recovery policy enabled)",
             CONFIG_ESP_BR_BOARD_MG24_RESET_GPIO, CONFIG_ESP_BR_BOARD_MG24_CONTROL_GPIO);
    ESP_LOGI(TAG, "Ethernet: IP101GA RMII, PHY addr %d, MDC GPIO%d, MDIO GPIO%d, reset GPIO%d, clock input GPIO%d",
             CONFIG_ESP_BR_BOARD_ETH_PHY_ADDR, CONFIG_ESP_BR_BOARD_ETH_MDC_GPIO,
             CONFIG_ESP_BR_BOARD_ETH_MDIO_GPIO, CONFIG_ESP_BR_BOARD_ETH_RESET_GPIO,
             CONFIG_ESP_BR_BOARD_ETH_RMII_CLK_GPIO);
    ESP_LOGI(TAG, "RGB hardware: red GPIO%d, green GPIO%d, blue GPIO%d (status policy starts after OpenThread initialization)",
             CONFIG_ESP_BR_BOARD_LED_RED_GPIO, CONFIG_ESP_BR_BOARD_LED_GREEN_GPIO,
             CONFIG_ESP_BR_BOARD_LED_BLUE_GPIO);
    ESP_LOGW(TAG, "Stock MG24 compatibility: RX_ON_WHEN_IDLE is not required or advertised by the host");
#elif CONFIG_ESP_BR_BOARD_SONOFF_DONGLE_MP10
    ESP_LOGI(TAG, "Board profile: Sonoff Dongle-MP10 (ESP32-S3, 16 MB flash, PSRAM disabled)");
    ESP_LOGI(TAG, "Stock CC2674P10 RCP: UART%d, host RX GPIO%d, host TX GPIO%d, 8N1, no flow control",
             CONFIG_ESP_BR_RCP_UART_PORT, CONFIG_PIN_TO_RCP_TX, CONFIG_PIN_TO_RCP_RX);
    ESP_LOGI(TAG, "CC2674P10 Spinel baud: probe %d first, then fallback rates before OpenThread starts",
             CONFIG_ESP_BR_RCP_UART_BAUDRATE);
    ESP_LOGI(TAG, "CC2674P10 control GPIOs: reset GPIO%d, bootloader GPIO%d (defined only; automatic update disabled)",
             CONFIG_ESP_BR_BOARD_MG24_RESET_GPIO, CONFIG_ESP_BR_BOARD_MG24_CONTROL_GPIO);
    ESP_LOGI(TAG, "Ethernet: CH390 SPI%d, SCLK GPIO%d, MOSI GPIO%d, MISO GPIO%d, CS GPIO%d, INT GPIO%d, %d MHz",
             CONFIG_ESP_BR_BOARD_CH390_SPI_HOST + 1, CONFIG_ESP_BR_BOARD_CH390_SPI_SCLK_GPIO,
             CONFIG_ESP_BR_BOARD_CH390_SPI_MOSI_GPIO, CONFIG_ESP_BR_BOARD_CH390_SPI_MISO_GPIO,
             CONFIG_ESP_BR_BOARD_CH390_SPI_CS_GPIO, CONFIG_ESP_BR_BOARD_CH390_SPI_INT_GPIO,
             CONFIG_ESP_BR_BOARD_CH390_SPI_CLOCK_MHZ);
    ESP_LOGI(TAG, "RGB hardware: red GPIO%d, green GPIO%d, blue GPIO%d (status policy starts after OpenThread initialization)",
             CONFIG_ESP_BR_BOARD_LED_RED_GPIO, CONFIG_ESP_BR_BOARD_LED_GREEN_GPIO,
             CONFIG_ESP_BR_BOARD_LED_BLUE_GPIO);
    ESP_LOGW(TAG, "Stock CC2674P10 compatibility: RX_ON_WHEN_IDLE and RX_TIMING are not required by the host");
#elif CONFIG_ESP_BR_BOARD_DEV_KIT
    ESP_LOGI(TAG, "Board profile: ESP Thread Border Router dev kit");
#elif CONFIG_ESP_BR_BOARD_M5STACK_CORES3
    ESP_LOGI(TAG, "Board profile: M5Stack CoreS3");
#else
    ESP_LOGI(TAG, "Board profile: standalone dev kits");
#endif
}
