# Sonoff Dongle-MP10 Architecture & Maintenance Notes

This document records the technical design and hardware details for supporting **Sonoff Dongle-MP10** (`ESP32-S3R8` + `CC2674P10` + `WCH CH390`) alongside **Sonoff Dongle-M** (`ESP32` + `EFR32MG24` + `IP101GA`).

---

## Board support

Dongle-MP10 is selected within `ESP_BR_BOARD_TYPE` via:

`CONFIG_ESP_BR_BOARD_SONOFF_DONGLE_MP10` (`IDF_TARGET_ESP32S3`)

Shared Dongle policy (network failover/recovery, SoftAP provisioning, RGB status LEDs, `/br/*` settings and backup, HTTP mutation guards, Web startup gate, and Spinel RCP baud probing) is gated under `CONFIG_ESP_BR_BOARD_SONOFF_DONGLE`. Ethernet link bring-up is abstracted behind `CONFIG_ESP_BR_BOARD_HAS_ETHERNET` (`link_eth_ip101.c` for Dongle-M, `link_eth_ch390.c` for Dongle-MP10).

Dongle-M-specific embedded MG24 RCP management (`dongle_m_embedded_rcp.c`, `dongle_m_rcp_startup.c`, `dongle_m_rcp_bootloader.c`, `dongle_m_rcp_recovery.c`, `dongle_m_rcp_update*.c`), UART0 USB management (`dongle_m_console.c`, `dongle_m_usb_management.c`), and the Web Flasher **Settings** tab remain gated to `CONFIG_ESP_BR_BOARD_SONOFF_DONGLE_M`. On Dongle-MP10, the native USB-Serial/JTAG console uses upstream `ot_console_start()`, and device settings/backup/restore use the Web UI (`/br/*`) and `dongle` serial CLI.

### Hardware summary

- **Host SoC:** `ESP32-S3R8`, 16 MB quad flash, 8 MB embedded PSRAM (`CONFIG_SPIRAM` intentionally disabled in `sdkconfig.defaults.sonoff_dongle_mp10`), native USB-Serial/JTAG console and flashing port (`CONFIG_ESP_CONSOLE_USB_SERIAL_JTAG=y`).
- **CC2674P10 RCP UART1** (`460800` baud default, 8N1, no flow control; `dongle_m_rcp_probe_version` probes `CONFIG_ESP_BR_RCP_UART_BAUDRATE` first, then `115200`, `460800`, and `921600`):
  - RX (RCP TX -> Host RX): `GPIO18` (`CONFIG_PIN_TO_RCP_TX`)
  - TX (Host TX -> RCP RX): `GPIO17` (`CONFIG_PIN_TO_RCP_RX`)
  - Reset (active low): `GPIO21` (`CONFIG_PIN_TO_RCP_RESET`)
  - Bootloader select: `GPIO16` (`CONFIG_PIN_TO_RCP_BOOT`)
- **WCH CH390 SPI Ethernet** (`espressif/ch390` `^0.4.1`, `target == esp32s3`, `SPI2_HOST`, 20 MHz, `CONFIG_EXAMPLE_CONNECT_ETHERNET=n`):
  - SCLK `GPIO42`, MOSI `GPIO41`, MISO `GPIO39`, CS `GPIO2`, INT `GPIO38`
  - `link_eth_ch390.c` owns `ETH_DEF`, calls `esp_netif_create_ip6_linklocal()` on `ETHERNET_EVENT_CONNECTED`, and quiesces RX and unwinds driver/netif/SPI resources on init failure so Wi-Fi/SoftAP fallback works cleanly.
  - `dongle_m_network.c` enables `ETH_CMD_S_ALL_MULTICAST` on `ETH_DEF` for IPv6 Router Advertisements.
- **RGB LED & Button:** active-high LEDC PWM (5 kHz) on Red `GPIO10`, Green `GPIO11`, Blue `GPIO12`. `GPIO0` is the user button and ESP32-S3 ROM download strapping pin and is not driven by firmware.

---

## Stock CC2674P10 RCP compatibility

The supported radio firmware is Sonoff's stock **CC2674P10 OpenThread RCP** (`460800` baud). Because flashing overwrites the stock Sonoff host firmware and console, the radio must already be switched to OpenThread RCP mode using stock Sonoff firmware beforehand.

TI's SimpleLink OpenThread radio driver (`TexasInstruments/ot-ti`) omits `RX_ON_WHEN_IDLE` and `OT_RADIO_CAPS_RECEIVE_TIMING` (`rx-timing`) because its RF state machine cannot reliably return to sleep after a scheduled receive window (`ReceiveAt`). Since an always-on Border Router listens continuously rather than acting as a sleepy CSL receiver (while keeping `OT_RADIO_CAPS_TRANSMIT_TIMING` for CSL transmission), masking `rx-timing` on the host satisfies ESP-IDF's startup check without patching ESP-IDF (see [espressif/esp-thread-br#126](https://github.com/espressif/esp-thread-br/issues/126)):

- `CONFIG_OPENTHREAD_RX_ON_WHEN_IDLE=n` in `sdkconfig.defaults.sonoff_dongle_mp10`.
- `esp_br_board.c` (with `-Wl,--wrap` in `examples/common/thread_border_router/CMakeLists.txt`) masks `OT_RADIO_CAPS_RECEIVE_TIMING` (`0x0080`) in `ot::Spinel::RadioSpinel::Init()` for `CONFIG_ESP_BR_BOARD_SONOFF_DONGLE_MP10` only.

Automatic RCP update stays disabled (`CONFIG_AUTO_UPDATE_RCP=n`) and no RCP image is bundled in the merged firmware.

---

## Building & Web Flasher

From the repository root using the configured ESP-IDF toolchain:

```sh
python3 tools/release/build_dongle_m.py \
  --board dongle-mp10 \
  --build-dir examples/basic_thread_border_router/build-sonoff-dongle-mp10-<candidate> \
  --project-ver <project-version>

python3 tools/release/merge_dongle_m_image.py \
  examples/basic_thread_border_router/build-sonoff-dongle-mp10-<candidate> \
  --output artifacts/sonoff-dongle-mp10-otbr.bin

python3 tools/release/create_upgrade_image.py \
  examples/basic_thread_border_router/build-sonoff-dongle-mp10-<candidate> \
  --output artifacts/sonoff-dongle-mp10-otbr-upgrade.bin
```

Dongle-MP10 reuses `partitions-sonoff-dongle-m.csv` (16 MB flash, no `rcp_fw` partition), preserving the `0x20000` OTA0 / `0x320000` OTA1 / `0x620000` `web_storage` layout for `create_upgrade_image.py`.

The browser Web Flasher (`site/flasher/boards.mjs`, `site/flasher/flasher.js`) provides a Dongle-MP10 board selector, validates full ESP-IDF image segments/checksums/SHA-256 and partition/dual-slot layout before erasing or writing, passes `"keep"` flash parameters to preserve merged bootloader headers, and uses ESP32-S3 RTC watchdog reset (`esp32s3WatchdogReset`) to exit USB-Serial/JTAG download mode automatically.

---

## Validation status

- Built and validated with ESP-IDF `v5.5.6`, passing `validate_dongle_m_sdkconfig.py --board dongle-mp10` and the Node/Python host test suites.
- Verified on physical Dongle-MP10 hardware (`ESP32-S3` rev v0.2, `16MB` flash): settings-preserving Upgrade flash at `0x20000`, `watchdog_reset` reboot, CC2674P10 Spinel RCP at `460800` baud, CH390 Ethernet (IPv4 + IPv6 link-local + SLAAC + RA/PIO/RIO), SoftAP fallback when unplugged, Thread `leader` + `border_routing` + dataset retention + sleepy child reattach, onboard Web UI (`/`, `/br/netif`, `/br/settings`, TREL enabled), HTTP origin guard (`403` on cross-origin `POST`, no wildcard CORS), and HTTPS Web Flasher.
