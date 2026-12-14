# SONOFF Dongle-M: firmware architecture and upstream integration

This technical reference describes the Dongle-M adaptations to Espressif's OpenThread Border Router. For installation and everyday operation, see the [README](../README.md). For local compilation, see the [source build guide](sonoff-dongle-m-rcp-maintenance.md).

## Upstream baseline

The project migrated from a standalone proof of concept to Espressif's `esp-thread-br` architecture, retaining the upstream OpenThread stack and Web UI.

| Reference | Revision |
| --- | --- |
| Original upstream migration | `0bad9f1f69cebe2e2ab768bbc6f71769a3661e33` |
| Legacy Dongle-M implementation | `0a1c04447762d31abd7acd8ff28dcc810f041e19` |
| v3 upstream baseline | `14fee1d83e5ad9e8a0473fad3a0faf07b08caba3` |
| v3 validated ESP-IDF | v5.5.6 |

Board-specific behaviour is isolated wherever possible, allowing upstream improvements to be integrated without maintaining a separate Thread stack or Web UI.

## Board configuration

The Dongle-M profile is selected by `CONFIG_ESP_BR_BOARD_SONOFF_DONGLE_M`.

| Component | Configuration |
| --- | --- |
| ESP32 | ESP32-D0WDQ2-V3, tested revision 3.1 |
| Flash | 16 MB, DIO, 40 MHz |
| MG24 UART | UART1, host RX GPIO13, TX GPIO17, 8N1, no flow control |
| MG24 reset / boot select | GPIO15 (active low) / GPIO12 |
| Ethernet | IP101GA, RMII, PHY address 1 |
| Ethernet clock / MDC / MDIO / reset | GPIO0 / GPIO23 / GPIO18 / GPIO5 |
| RGB LED | Active-high PWM, red GPIO4, green GPIO14, blue GPIO2 |

The fixed RMII signals are TX_EN GPIO21, TXD0 GPIO19, TXD1 GPIO22, RXD0 GPIO25, RXD1 GPIO26 and CRS_DV GPIO27. GPIO12 is also an ESP32 bootstrapping pin and must not be driven high during ESP32 reset.

## Radio compatibility and recovery

The host probes for a compatible Spinel RCP at 115200 and 460800 baud. The stock v2.4.4 and v2.4.5 RCPs have been exercised at their respective rates. The original stock RCP does not advertise the RX_ON_WHEN_IDLE capability; the board profile disables that host requirement rather than altering reported radio capabilities.

Both standard ESP32 images embed the approved MG24 v2.4.4 GBL as read-only application data. The independent Espressif automatic RCP updater remains disabled for this board profile.

The Dongle-M radio manager:

- Retains a working compatible RCP unless an explicit update is requested.
- Verifies the embedded file before programming and records each recovery attempt persistently before entering the radio bootloader.
- Uses bounded recovery, with up to three attempts per recovery episode.
- Probes for the expected Spinel identity and runtime baud after programming, before declaring completion.
- Reconciles pending transactions after restart and leaves a console-visible fault state if recovery cannot complete.

The USB browser interface requests and monitors radio updates; it does not take ownership of the live radio UART. The host-side updater releases the UART and returns the radio to application mode before verification. Recovery does not require a separate staged radio partition.

See the [source build and RCP maintenance guide](sonoff-dongle-m-rcp-maintenance.md) for integration and integrity requirements.

## Partition layout and installation images

| Partition | Offset | Size |
| --- | ---: | ---: |
| NVS | `0x9000` | 24 KiB |
| OTA data | `0xf000` | 8 KiB |
| PHY init | `0x11000` | 4 KiB |
| Application slot 0 | `0x20000` | 3 MiB |
| Application slot 1 | `0x320000` | 3 MiB |
| Web storage | `0x620000` | 512 KiB |

The Full image is written at `0x0` after a full-chip erase. The Upgrade image starts at `0x20000` and writes both application slots and Web storage, leaving NVS, OTA selection and PHY calibration intact. It is not a rollback-enabled OTA update.

The GBL is embedded in the application; no standalone MG24 flash segment or additional `rcp_fw` partition is required. The generated ESP-IDF flash metadata is authoritative. The release tools validate the layout and generate SHA-256 sidecars.

See [USB flashing and upgrade design](usb-web-flasher.md).

## OpenThread and settings

The usable infrastructure interface is selected before OpenThread initialisation. ESP-IDF requires `esp_openthread_set_backbone_netif()` before `esp_openthread_init()`. The startup path maintains a matching OpenThread lock scope through Border Router initialisation, dataset handling and automatic Thread startup.

The shared settings service applies persistent overrides after Border Router initialisation and before Thread startup. The settings catalogue defines validation, defaults, persistence and restart requirements. The board-owned backbone mode and hostname remain in the existing `br` namespace; Wi-Fi credentials and Thread datasets remain owned by their respective ESP-IDF and OpenThread services.

REST, serial and USB management share the relevant settings and restore services. TX power and CCA threshold are diagnostic-only. TREL is enabled by default in the Dongle-M profile and can be configured at runtime.

The board gates the normal Web UI until OpenThread and infrastructure connectivity are ready. USB management remains useful during network provisioning and radio fault hold; live Thread operations require the Thread stack.

The four-section backup format supports device settings, advanced Thread settings, Wi-Fi and the Active Thread dataset. Sensitive data is requested explicitly and can be encrypted locally in the browser. See the [settings and REST API reference](br-settings.md) for details.

## Backbone selection and recovery

The default automatic mode prefers Ethernet, then saved Wi-Fi, then provisioning when required. Ethernet-only and Wi-Fi-only modes constrain the available interfaces.

| Behaviour | Default policy |
| --- | --- |
| Ethernet link wait | Approximately 8 seconds |
| Initial DHCP wait with link | Approximately 15 seconds |
| Remembered slow DHCP wait | Up to 30 seconds |
| Wi-Fi recovery | Recovery SoftAP after repeated failures |
| Ethernet loss confirmation | Approximately 5 seconds |
| Return from Wi-Fi to Ethernet | 30 seconds of stable Ethernet |
| Repeated failed Ethernet returns | 30-minute cooldown after three attempts |

The selected backbone remains authoritative for a boot. Live infrastructure rebinding is deliberately avoided because the Espressif platform does not provide a complete atomic rebind of all dependent services. A controlled restart allows OpenThread and its platform services to initialise consistently on the new backbone.

Recovery attempts are persisted; the cooldown timer is RAM-only. A power cycle restarts the cooldown timing. Ethernet-only mode waits for connectivity rather than enabling Wi-Fi, and Wi-Fi-only mode does not start Ethernet.

The hostname is configurable and stored in NVS. An explicitly configured hostname is applied to mDNS and DHCP; each Border Router should have a distinct name.

## USB management

The board-owned serial console and browser management protocol coordinate exclusive serial ownership. Management sessions use explicit admission, framed transfers, bounded timeouts and a controlled handoff back to the console. The browser can reconnect following a restart and verify the applied settings.

See the [USB management test guide](../examples/common/thread_border_router/tests/README-usb-management.md) for protocol regression tests. The ordinary serial console remains available for diagnostics when the network is not ready.

## Validation and maintenance

The v3.0.0 candidate completed 60/60 final physical acceptance checks. Earlier development qualification exercised automatic radio recovery, explicit radio replacement and both supported UART rates. Simulated failure tests are distinct from deliberately interrupting an actual MG24 flash write.

A separately generated GitHub Actions firmware candidate passed 12/12 physical smoke checks, including Full and Upgrade installation, settings retention, USB management and cold-start recovery. This provides additional confidence in hosted builds; it does not replace the original qualified artifact set.

For new upstream integrations:

1. Review the upstream-only changes and retain the isolated board-specific adaptations.
2. Use the applicable ESP-IDF version and build from clean board defaults.
3. Run host and browser regressions, generate the installation images and record their hashes.
4. Validate the relevant functionality on physical Dongle-M hardware, including Thread, networking, upgrade retention and radio behaviour where affected.
5. Follow the [CI and release guide](ci/dongle-m-releases.md) to publish the reviewed artifacts.

Earlier migration and intermediate qualification records remain available in the [document's history](https://github.com/Scoobler/esp-thread-br-sonoff-donglem/commits/release-candidate/v3.0.0-rc1-integration/docs/sonoff-dongle-m-migration.md). Version-specific results belong in the [release notes](releases/).
