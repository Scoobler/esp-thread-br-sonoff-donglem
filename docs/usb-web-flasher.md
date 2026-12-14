# Dongle-M USB flashing and management

The [Dongle-M Web Flasher](https://scoobler.github.io/esp-thread-br-sonoff-donglem/) uses Web Serial and Espressif's [esptool-js](https://github.com/espressif/esptool-js) to install firmware and manage the Dongle-M over USB-C. Use desktop Chrome or Edge and a USB data cable.

For step-by-step installation, see the [README quick start](../README.md#quick-start).

## Installation images

| Image | Flash offset | Purpose |
| --- | --- | --- |
| `sonoff-dongle-m-otbr-<version>.bin` | `0x0` | Full image for Fresh installation, after a full-chip erase |
| `sonoff-dongle-m-otbr-<version>-upgrade.bin` | `0x20000` | Settings-preserving Upgrade of compatible project firmware |

Fresh installation erases the ESP32 configuration. Upgrade leaves the configuration partitions below `0x20000` intact and writes both application slots and Web storage. It does not preserve OTA rollback. Upgrade must not be used to convert stock SONOFF ESP32 firmware.

Both images contain the same embedded MG24 RCP. A compatible installed radio is retained unless an explicit update is requested. Missing or incompatible RCP firmware is handled by the bounded automatic recovery process. The browser does not flash the MG24 directly.

The flasher verifies the published firmware checksum before programming. The release tools validate the expected partition layout and produce the corresponding checksums. See the [architecture reference](sonoff-dongle-m-migration.md#partition-layout-and-installation-images) for the layout.

## Flash / Update

The Flash / Update tab guides users through choosing an installation method, connecting to the device and backing up available settings before flashing.

Older firmware may not support the USB management service. An unavailable settings connection does not by itself mean that flashing is unsupported. Use the onboard Settings page or serial dataset export where necessary.

The optional **Also update the MG24 radio firmware** checkbox requests installation of the embedded radio image after the ESP32 firmware has restarted. The browser monitors the resulting transaction and verifies its completion against the target reported by the device. An unconfirmed outcome is not reported as a successful update. Automatic recovery remains enabled independently of the checkbox.

For manual flashing, use the correct image and offset in the [alternative installation methods](../README.md#alternative-installation-methods). Never erase flash for a settings-preserving Upgrade.

## USB Settings

The Settings tab can configure the hostname, backbone mode and Wi-Fi credentials, read or replace the Active Thread dataset, and create or restore backups.

Device and Wi-Fi configuration can be saved before the normal network management interface is available. When a restart is required, the browser reconnects to the same device and verifies the resulting configuration. Thread dataset operations require OpenThread readiness.

The USB management interface and console coordinate access to the serial port. Close other serial applications before connecting. Allow the browser's bounded reconnection attempts to complete following a restart.

## Backup and restore

The USB and onboard Web UI use compatible backup formats. Select any available combination of:

- Device settings
- Advanced Thread settings
- Wi-Fi configuration
- Active Thread dataset

Sensitive sections are read only when explicitly selected. Password-based encryption and decryption take place locally in the browser. The backup password is not sent to the Dongle-M.

Restoration applies selected sections, retains unselected or absent sections and verifies the outcome. A restart and reconnection may be required before restoring the dataset. See the [backup format and REST API](br-settings.md).

## Packaging and hosting

The Web Flasher source is under `site/flasher/`. The release assembler includes the browser code, local dependencies, both images, SHA-256 files and firmware manifest. It verifies the matching image contents and layout.

GitHub Actions provides source-validation runs and downloadable firmware candidates. Candidate and PR validation do not publish a release or deploy Pages. Approved version tags publish the verified release and corresponding Web Flasher. Exact qualified artifact promotion is supported; see the [CI and release guide](ci/dongle-m-releases.md).

## Hardware validation

The final v3.0.0 candidate passed 60/60 operator-reported physical acceptance checks, including installation, USB management, backup and restore, and settings retention.

A separate GitHub-hosted candidate ([CI run 49121426869](https://github.com/Scoobler/esp-thread-br-sonoff-donglem/actions/runs/49121426869)) passed 12/12 physical smoke checks. The reported tests covered Full and Upgrade installation, radio retention, networking, Thread/Home Assistant, diagnostics, encrypted backup and cold-start recovery. The additional explicit radio update completed with verified identity. The flasher also rejected an invalid Upgrade image before programming. USB negotiation retries were observed and recovered during successful operations.

Earlier releases established the settings-preserving upgrade path on Ethernet and Wi-Fi hardware, including migration from v2.0.1. The earlier hardware records remain in the [document history](https://github.com/Scoobler/esp-thread-br-sonoff-donglem/commits/release-candidate/v3.0.0-rc1-integration/docs/usb-web-flasher.md) and version-specific release notes.

A successful build is not a substitute for hardware testing. Keep the exact qualified binaries and matching browser package for release.
