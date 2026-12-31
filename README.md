<div align="center">

# SONOFF Dongle-M · OpenThread Border Router

**Turn your Dongle-M into a standalone Thread Border Router.**

Ethernet or Wi-Fi · Matter over Thread · USB management · Local backup and recovery

[![Latest release](https://img.shields.io/github/v/release/Scoobler/esp-thread-br-sonoff-donglem?label=Latest%20release)](https://github.com/Scoobler/esp-thread-br-sonoff-donglem/releases/latest)
[![GitHub downloads](https://img.shields.io/github/downloads/Scoobler/esp-thread-br-sonoff-donglem/total?label=Downloads)](https://github.com/Scoobler/esp-thread-br-sonoff-donglem/releases)
[![Buy Me a Coffee](https://img.shields.io/badge/Buy%20me%20a%20coffee-Support-FFDD00?logo=buymeacoffee&logoColor=black)](https://buymeacoffee.com/scoobler)

**[Open the Web Flasher](https://scoobler.github.io/esp-thread-br-sonoff-donglem/)** · [Download firmware](https://github.com/Scoobler/esp-thread-br-sonoff-donglem/releases/latest) · [Report an issue](https://github.com/Scoobler/esp-thread-br-sonoff-donglem/issues)

[Quick start](#quick-start) · [Setup](#first-boot-and-setup) · [Management](#managing-your-dongle-m) · [Home Assistant](#home-assistant) · [Troubleshooting](#troubleshooting) · [Developers](#developers)

</div>

---

## Overview

This independent community firmware runs an OpenThread Border Router directly on the **SONOFF Dongle-M (Dongle Max)**. The onboard ESP32 handles border routing, Ethernet, Wi-Fi and management; the EFR32MG24 provides the IEEE 802.15.4 Thread radio.

There is no need for a separate computer, container or externally hosted OTBR service. The project was created to make the Dongle-M a practical, self-contained infrastructure device for Thread networks, with straightforward configuration, diagnostics and recovery. Updates from Espressif's upstream OpenThread Border Router firmware are regularly reviewed and integrated.

| Networking | Installation & recovery | Management |
| --- | --- | --- |
| Ethernet-first with Wi-Fi fallback | Browser-based USB flashing | USB and onboard Web UI |
| Ethernet-only or Wi-Fi-only modes | Settings-preserving upgrades | Persistent device and Thread settings |
| Thread, IPv6 border routing and TREL | Embedded MG24 recovery | Radio, mesh and interface diagnostics |
| Multiple Border Routers | Encrypted, selective backups | Home Assistant integration |

> [!IMPORTANT]
> **Hardware:** this firmware is for the SONOFF Dongle-M with an ESP32-D0WDR2-V3 host and EFR32MG24 radio. From v3.1.1, the onboard 2 MB PSRAM must initialise and pass its startup test for the firmware to boot. It is not a firmware image for the Dongle-P, Dongle-E, Dongle-MP10 or other models. It provides Thread border routing, not a Zigbee coordinator or Matter controller.

### What's new in v3.1.1

OpenThread now has **512 message buffers**, up from 65, to accommodate bursts of traffic. One message can occupy several buffers, so the buffer count does not indicate how many devices can join.

The firmware enables PSRAM for explicit allocations. OpenThread's platform allocator and message pool prefer PSRAM to reduce demand on internal RAM. The pool reserves its storage at startup. Its 64 KiB of message data and 2 KiB of buffer pointers can each fall back to internal RAM if needed. Ordinary `malloc` allocations stay in internal RAM.

Use **Radio** to check memory and buffer use without connecting USB. See the [v3.1.1 release notes](docs/releases/v3.1.1.md) for installation guidance and validation results.

### Installation and recovery in v3

The third major release makes installation and recovery much easier:

- **Fresh installation from stock firmware:** the embedded OpenThread RCP can automatically replace an incompatible or missing radio firmware, including conversion from Zigbee firmware.
- **USB Settings:** configure the Dongle-M, Wi-Fi and the Thread dataset directly from the Web Flasher, even before the network management interface is available.
- **Backup and restore:** encrypted backups can be created and selectively restored over USB or the onboard Web UI, with guided restart and reconnection where needed.
- **Controlled radio updates:** retain a working compatible MG24 by default, or explicitly install the bundled version when needed.

For detailed changes, see the [changelog](CHANGELOG.md) and [release history](https://github.com/Scoobler/esp-thread-br-sonoff-donglem/releases). The guide below describes the v3 firmware generation; the Web Flasher and latest-release link always reflect the currently published release.

## Quick start

### 1. Choose an installation method

For most users, the project's [Web Flasher](https://scoobler.github.io/esp-thread-br-sonoff-donglem/) is all that is needed. Use desktop Chrome or Edge and connect the Dongle-M to your computer with a USB-C data cable. Close any serial terminal or other application using the Dongle-M's USB port.

| If your Dongle-M is currently running… | Choose |
| --- | --- |
| Original SONOFF firmware, Zigbee firmware, or an unknown ESP32 firmware | **Fresh installation** |
| A compatible existing installation of this project's firmware | **Upgrade** |
| This project's firmware, but you deliberately want to erase the configuration | **Fresh installation** |

> [!WARNING]
> Fresh installation erases all ESP32 settings, including Wi-Fi credentials and the Thread dataset. Upgrade is intended to preserve those settings, but a backup is still recommended. For an unknown or incompatible partition layout, use Fresh installation and restore a backup.

### 2. Install with the Web Flasher

1. Open [Dongle-M Web Flasher](https://scoobler.github.io/esp-thread-br-sonoff-donglem/).
2. In **Flash / Update**, choose **Fresh installation** or **Upgrade** and use the published firmware.
3. Normally leave **Also update the MG24 radio firmware** unchecked. A working compatible radio is retained; missing or incompatible RCP firmware is handled automatically by the installed firmware.
4. Confirm the operation, select **Connect and install firmware**, and choose the USB serial port.
5. Follow the backup prompts. For an existing installation, save a secure backup before continuing.
6. Allow the ESP32 installation, restart, any necessary radio recovery and USB reconnection to finish. Follow the resulting status and Settings instructions.

Do not unplug the Dongle-M during programming or interrupt radio verification. If the flasher cannot confirm completion, follow its reconnection or readiness-check instructions rather than immediately starting another update.

<details>
<summary><strong>View Flash / Update screenshots</strong></summary>

<p align="center">
  <a href="docs/images/web-flasher-fresh.webp"><img src="docs/images/web-flasher-fresh.webp" width="48%" alt="Web Flasher: Fresh installation selected, with erase warning"></a>
  <a href="docs/images/web-flasher-upgrade.webp"><img src="docs/images/web-flasher-upgrade.webp" width="48%" alt="Web Flasher: Upgrade selected, with settings-preservation guidance"></a>
</p>

*Fresh installation (left) and Upgrade (right). Click either screenshot to view it at full size.*

</details>

### 3. Configure and connect

- **Ethernet:** connect a network cable. In the default automatic mode, Ethernet is preferred.
- **Wi-Fi:** use the Web Flasher's **Settings** tab to enter the network credentials and save them, or use the device's provisioning access point.
- **Existing Thread network:** restore the original Active Thread dataset if needed.
- **New Thread network:** complete network setup and use the onboard Web UI or the appropriate Thread ecosystem tools to establish the network.

Open the device's IP address in your browser, then follow the [Home Assistant setup](#home-assistant) if applicable.

## First boot and setup

The ESP32 first detects the MG24 radio and its operating baud rate (115,200 or 460,800), then establishes a usable Ethernet or Wi-Fi connection before starting OpenThread and its normal network Web UI.

To find the device, check your router's DHCP client list or try [http://esp-ot-br.local](http://esp-ot-br.local/) if mDNS is available on your network. You can also inspect the USB console for the assigned IP address.

The default hostname is `esp-ot-br`. Give each Dongle-M a unique hostname when using more than one.

<details>
<summary><strong>Ethernet, Wi-Fi and automatic failover</strong></summary>

### Backbone modes

| Mode | Behaviour |
| --- | --- |
| Auto (default) | Ethernet preferred; saved Wi-Fi is the fallback |
| Ethernet only | Wi-Fi and the provisioning access point are not started |
| Wi-Fi only | Ethernet is not started |

Change the mode in USB Settings, the onboard Settings page or the serial console.

In automatic mode, Ethernet is tried first. With no cable, startup moves on after approximately eight seconds. With a link, the initial DHCP allowance is approximately 15 seconds and can adapt up to 30 seconds for slower networks. If saved Wi-Fi is unavailable, the firmware can offer a provisioning/recovery access point.

When using Wi-Fi without Ethernet, connect to the provisioning access point if needed and follow its Wi-Fi configuration page. Alternatively, configure Wi-Fi directly using USB Settings. If the device is in Ethernet-only mode, use USB to change the mode before attempting Wi-Fi provisioning.

Backbone changes use a controlled restart rather than attempting an unsafe live rebind of the OpenThread infrastructure interface. Ethernet returning while Wi-Fi is active must be stable for approximately 30 seconds. Repeated unsuccessful Ethernet returns trigger a 30-minute Wi-Fi cooldown after three attempts; the attempt count persists, while the cooldown timer itself is RAM-only.

Expect a short interruption to border routing during these controlled restarts.

</details>

<details>
<summary><strong>Understanding the RGB status LED</strong></summary>

| Indication | Meaning |
| --- | --- |
| Red → green → blue | Startup self-test after compatible radio detection |
| 🔵 Blue | Ethernet backbone |
| 🟠 Orange | Wi-Fi backbone |
| 🟣 Purple | Wi-Fi provisioning or recovery access point |
| Brief 🟢 green pulse | Attached to Thread |
| Brief 🔴 red pulse | Thread detached or disabled |
| Rapid blue flashing | Ethernet-only mode, waiting for link or IP address |
| Alternating red and blue | MG24 update/recovery active — do not interrupt |
| Continuous red flashing | RCP fault — check USB status and startup logs |

The green or red Thread pulse occurs approximately every two seconds over the normal backbone colour. A short startup delay avoids a misleading detached indication during attachment.

Radio updating alternates red and blue at 250 ms intervals. A radio fault flashes red at 500 ms on / 500 ms off and takes priority over ordinary status. The rapid Ethernet-only indication uses approximately 100 ms on / 100 ms off.

</details>

## Managing your Dongle-M

There are two complementary management interfaces. USB is particularly useful when network access has been lost or the device has not yet been provisioned.

| Feature | Web Flasher · USB Settings | Onboard Web UI |
| --- | :---: | :---: |
| Hostname and backbone mode | ✓ | ✓ |
| Wi-Fi configuration | ✓ | ✓ |
| Active Thread dataset | ✓ | ✓ |
| Encrypted backup and selective restore | ✓ | ✓ |
| Firmware installation | ✓ | — |
| Live advanced Thread settings | — | ✓ |
| Radio and mesh diagnostics | — | ✓ |

### USB Settings

Open the [Web Flasher](https://scoobler.github.io/esp-thread-br-sonoff-donglem/), select **Settings**, connect the Dongle-M and use the available sections.

Device and Wi-Fi changes can be saved and restarted when required. The browser reconnects to the device and checks the resulting settings. A compatible USB management service is required; older firmware may not provide these features.

<details>
<summary><strong>View USB Settings screenshots</strong></summary>

<p align="center">
  <a href="docs/images/web-flasher-settings-device.webp"><img src="docs/images/web-flasher-settings-device.webp" width="48%" alt="USB Settings: connection, hostname, backbone selection and Active Thread dataset"></a>
  <a href="docs/images/web-flasher-settings-backup.webp"><img src="docs/images/web-flasher-settings-backup.webp" width="48%" alt="USB Settings: Wi-Fi configuration, Backup and Restore, and installation progress"></a>
</p>

*Click either screenshot to view it at full size.*

</details>

### Onboard Web UI

When OpenThread and its infrastructure connection are ready, visit the Dongle-M's IP address using a browser.

| Page | Purpose |
| --- | --- |
| Dashboard | Thread role, network identifiers, IPv6 and system information |
| Management → Settings | Device configuration, advanced Thread settings, Wi-Fi, backup and restore |
| Management → Network | Scan or form a Thread network |
| Management → Commissioner | Thread commissioning for compatible joiners |
| Management → Addresses | IPv6 addresses and on-mesh prefixes |
| Management → Tools | Diagnostic IPv6 pings |
| Radio | Radio statistics, neighbours, routes, children, TREL and network interfaces |
| Topology | Visual view of the Thread mesh |
| About | OpenThread, ESP-IDF and RCP information |

<details>
<summary><strong>Advanced settings and radio diagnostics</strong></summary>

The Settings page provides validated persistent overrides for MAC frame retries, TREL, router eligibility, leader weight, router thresholds, child capacity, border routing preferences, DHCPv6-PD, NAT64, Backbone Router behaviour and log levels.

Settings are stored in NVS. Changes apply immediately where supported, otherwise the interface indicates that a restart is required. Removing an override returns that setting to its firmware default.

On **Radio**, select **Refresh** for a new snapshot. Optional automatic refresh waits five seconds after each completed request and pauses while the tab is hidden.

- **Uptime & memory** shows time since system boot and since OpenThread started. For internal RAM and PSRAM, compare current free bytes, minimum free bytes and the largest free block. The largest block shows how much contiguous memory is available for one allocation.
- **OpenThread message buffers** shows total, free, current and peak usage. Compare current and peak percentages to see whether demand has subsided. Resetting radio counters leaves the buffer peak intact.
- Expand **Message queues** for message counts, buffers and bytes in 6LoWPAN send and reassembly, IPv6, MPL, MLE, CoAP, Secure CoAP and Application CoAP. Expanding the table uses the current snapshot.

The Radio page includes per-neighbour RSSI, link quality, frame and message error rates, router and child tables, MAC/MLE counters, CCA failure rate, TREL peers, routing prefixes and network interface addresses. The interface address list refreshes on page load and manual Refresh.

TX power and CCA threshold are **read-only diagnostics**. This project does not expose controls for modifying them.

See the [settings and REST API reference](docs/br-settings.md) for supported keys, ranges, request formats and status endpoints.

</details>

<details>
<summary><strong>View onboard Settings screenshot</strong></summary>

<p align="center">
  <a href="docs/images/onboard-web-ui-settings.webp"><img src="docs/images/onboard-web-ui-settings.webp" width="100%" alt="Onboard Settings page showing MAC frame retry settings and TREL configuration"></a>
</p>

*Click the screenshot to view it at full size.*

</details>

## Backups and restoring your Thread network

Use **Backup & Restore** in USB Settings or the onboard Settings page before upgrading, resetting or changing your Thread network.

A backup can include any combination of four complete sections:

| Section | Contains |
| --- | --- |
| Device settings | Hostname and backbone selection |
| Advanced Thread settings | Saved advanced configuration overrides |
| Wi-Fi configuration | Saved SSID and password, if configured |
| Active Thread dataset | The credentials and parameters identifying the Thread network |

Select the available sections you want to save, enable encryption for sensitive sections, and keep the backup file and password in a secure location.

To restore, open the backup file, unlock it if encrypted, choose the sections to restore and confirm. USB restoration can guide a necessary restart and reconnect before applying the Thread dataset.

> [!IMPORTANT]
> The Active Thread dataset contains sensitive network credentials. Do not share it in screenshots, GitHub issues or logs. Retaining the correct dataset is essential to rejoining an existing Thread network without unnecessarily recommissioning devices.

<details>
<summary><strong>Backup compatibility, encryption and restore behaviour</strong></summary>

- Encryption uses password-based AES-256-GCM with PBKDF2-HMAC-SHA256 (600,000 iterations). Encryption and decryption take place locally in the browser; the backup password is not sent to the device.
- Sensitive sections are fetched only when selected. Unavailable sections are excluded. Plaintext sensitive exports require explicit acknowledgement.
- The versioned JSON format is shared between compatible USB and onboard Web UI management. Earlier supported Settings-page backups can be restored.
- Unselected, absent or excluded sections remain unchanged. Missing settings within a selected Device or Advanced Thread section return to current defaults.
- Individual settings can be changed separately through Settings, but backup restoration selects entire sections rather than individual settings.
- A selected dataset requires OpenThread readiness. Device, Wi-Fi and advanced settings can be staged over USB before the backbone is available, with a restart and reconnection as needed.
- Restoring a different dataset can disconnect existing Thread devices. Verify the restored network before changing anything else.

The onboard Web UI backup format was introduced in v2.4.0. For older firmware without backup support, use the manual serial procedure below.

</details>

<details>
<summary><strong>Manual Thread dataset backup and recovery (including older firmware)</strong></summary>

Connect to the USB serial console at 115200 baud, 8 data bits, no parity, one stop bit, no flow control. Press Enter for the console prompt.

Export the Active Operational Dataset:

```text
ot dataset active -x
```

Save the entire hexadecimal dataset securely. Close the terminal before flashing.

After installation and network provisioning, wait for normal OpenThread operation, then run the same command and compare the result with your backup. If the existing dataset matches, leave it alone.

If restoration is required:

```text
ot dataset set active <YOUR_SAVED_HEX_DATASET>
```

Replace the placeholder with your saved value, restart the Dongle-M, and verify the dataset again with `ot dataset active -x`. Confirm the original network and device connectivity.

OpenThread console commands are not available while the device is waiting for a backbone connection or in radio fault hold. Complete provisioning or resolve the radio fault first.

</details>

## Home Assistant

The Dongle-M can be used as a standalone OpenThread Border Router alongside Home Assistant. It does not replace Home Assistant's Matter integration or Matter server.

1. In **Settings → Devices & services**, add the **OpenThread Border Router** integration.
2. Enter the device URL, including `http://`, for example `http://192.168.1.50`.
3. Open the **Thread** integration and check that the Border Router and its network are present.
4. Use the intended Thread network as the preferred network where appropriate. If required, synchronise Thread credentials to your phone using the Home Assistant Companion App.
5. Commission compatible Matter-over-Thread devices through the Matter integration.

See the official [OpenThread Border Router](https://www.home-assistant.io/integrations/otbr/), [Thread](https://www.home-assistant.io/integrations/thread/) and [Matter](https://www.home-assistant.io/integrations/matter/) integration guides.

If joining an existing Thread network, use its original complete dataset. Do not select **Form Network** simply because a new Border Router has been installed.

<details>
<summary><strong>Multiple Border Routers, TREL and network requirements</strong></summary>

Thread supports multiple Border Routers on the same network. To add another Dongle-M, restore the **same complete Active Operational Dataset** and assign a unique hostname. Matching just the network name, channel or PAN ID is not enough.

TREL (Thread Radio Encapsulation Link) is built in and enabled by default. Compatible Thread devices with TREL, including Border Routers, can exchange Thread frames over the IP backbone as well as through the radio mesh. This can improve connectivity between suitably configured Border Routers. It does not create a separate Thread network or remove the need for radio coverage to ordinary Thread devices.

IPv6 connectivity, multicast discovery and appropriate routing between the Border Router, Matter controller and other infrastructure are important. A simple shared LAN is the recommended starting point. VLANs, restrictive firewall rules and multicast filtering require careful configuration; IPv4 reachability alone does not establish that Matter over Thread will work.

TREL peer discovery can be inspected on the Radio page. A visible peer is useful diagnostic evidence, but does not by itself prove end-to-end Matter traffic or every possible failover path.

</details>

## MG24 radio firmware

Both standard ESP32 images contain the approved SONOFF OpenThread RCP firmware for the EFR32MG24. You do not need a separate radio firmware file for normal installation.

| Radio condition | Firmware behaviour |
| --- | --- |
| Compatible Spinel RCP responds | Retain the installed radio firmware |
| No compatible RCP responds at either supported baud rate | Attempt bounded automatic recovery using the embedded image |
| Explicit radio update requested | Install the embedded image, then verify its exact Spinel identity and baud |
| Recovery cannot complete | Stop normal OpenThread startup and show the RCP fault indication |

The currently bundled SONOFF OpenThread RCP is **v2.4.4 (115,200 baud)**, selected for its stability during project testing. It is installed automatically when no compatible RCP is detected. If **v2.4.5 (460,800 baud)** or another compatible RCP is already installed and responds correctly, it is left unchanged unless an explicit radio update is requested. The host detects both supported UART rates automatically. See the [embedded RCP provenance record](docs/ci/sonoff-mg24-2.4.4.json) and release notes for the exact bundled identity.

Normally leave the optional MG24 update unchecked. Checking it is a deliberate request to install the bundled version, which can replace a newer or custom radio image with an older version. A compatible response is not a guarantee of support for every custom RCP implementation.

<details>
<summary><strong>Radio updating, recovery and serial commands</strong></summary>

The browser programs the ESP32, not the MG24 directly. The installed firmware owns the radio update and verifies the embedded payload and exact post-install Spinel identity.

When requested, the Web Flasher monitors update status and waits for confirmation. If confirmation is unavailable, it reports the unconfirmed state rather than assuming success. Do not repeatedly issue updates when the previous operation may still be active.

For manual flashing users, the USB console also provides:

```text
dongle rcp-status
dongle update-rcp
```

The first command reports radio status. The second explicitly requests installation of the embedded RCP through a controlled restart. Keep the device powered throughout. Do not attempt concurrent settings changes, restarts or another radio update during programming.

Recovery uses persisted attempt tracking and is bounded to three attempts per recovery episode. A failed or interrupted update does not cause an unlimited reboot loop. If recovery is exhausted, inspect status and logs over USB before taking further action. The device may need deliberate recovery or restoration using SONOFF's official tools.

</details>

<details>
<summary><strong>Installing an alternative MG24 RCP firmware</strong></summary>

To deliberately install a different compatible OpenThread RCP version instead of the bundled image:

1. Back up your Dongle-M settings and Active Thread dataset. The following procedure requires a Fresh installation and will erase the ESP32 configuration.
2. Restore the original SONOFF ESP32 firmware using the [official SONOFF Dongle Flasher](https://dongle.sonoff.tech/sonoff-dongle-flasher/).
3. Open the stock SONOFF Web UI and follow SONOFF's instructions to select Thread RCP Mode and install the desired compatible EFR32MG24 OpenThread RCP firmware (115,200 or 460,800 baud).
4. Return to the [Dongle-M Web Flasher](https://scoobler.github.io/esp-thread-br-sonoff-donglem/) and choose **Fresh installation**.
5. Leave **Also update the MG24 radio firmware** unchecked, then install the full firmware image.
6. After startup, verify the detected RCP version and baud rate using the onboard Web UI or `dongle rcp-status` in the USB console. Restore your saved settings and Thread dataset as needed.

A compatible RCP that responds correctly will be retained. Leaving the checkbox unchecked prevents an explicit update request, but does not disable automatic recovery: if the newly installed RCP is not detected as compatible, the firmware will attempt to recover using the bundled image.

Matching the baud rate alone does not guarantee compatibility with every RCP version. Alternative firmware versions outside the tested combinations may require additional validation.

</details>

## Alternative installation methods

<details>
<summary><strong>Manual flashing with esptool (Windows, Linux or macOS)</strong></summary>

Download the correct binary and its matching SHA-256 sidecar from the [latest release](https://github.com/Scoobler/esp-thread-br-sonoff-donglem/releases/latest). Verify the checksum before writing.

| File | Offset | Effect |
| --- | --- | --- |
| `sonoff-dongle-m-otbr-<version>.bin` | `0x0` | Full image; full-chip erase required |
| `sonoff-dongle-m-otbr-<version>-upgrade.bin` | `0x20000` | Upgrade; no full-chip erase |

Install [esptool](https://github.com/espressif/esptool) if necessary. The following examples use the esptool 4.x command syntax. Replace `COM3` with your port and `FULL_IMAGE.bin` or `UPGRADE_IMAGE.bin` with the actual downloaded filename.

**Fresh installation — destructive:**

```powershell
py -m esptool --chip esp32 --port COM3 erase_flash
py -m esptool --chip esp32 --port COM3 --baud 460800 write_flash 0x0 FULL_IMAGE.bin
```

**Upgrade — existing compatible project firmware only:**

```powershell
py -m esptool --chip esp32 --port COM3 --baud 460800 write_flash 0x20000 UPGRADE_IMAGE.bin
```

For Linux/macOS, use `python3 -m esptool` and the appropriate serial device, such as `/dev/ttyUSB0`.

The USB flashing speed of 460800 is independent of the MG24's runtime UART baud rate. The firmware handles automatic radio recovery after boot, regardless of the ESP32 installation method.

The Upgrade image writes both application slots and the Web UI, leaving the existing configuration partitions intact. It does **not** preserve OTA rollback. Do not erase flash or write at offset `0x0` when intending to preserve settings.

</details>

<details>
<summary><strong>Official SONOFF flasher and returning to stock</strong></summary>

The [SONOFF Dongle Flasher](https://dongle.sonoff.tech/sonoff-dongle-flasher/) can be used to restore the official SONOFF firmware. Follow the manufacturer's instructions for your specific hardware and intended radio firmware.

It can also be used as an alternative Fresh installation method for this project's **full merged ESP32 image**, using its custom firmware option.

Treat this as a destructive installation and back up the original configuration first. Never use the project's Upgrade image in the SONOFF flasher; it requires the specific `0x20000` write supported by the project's Web Flasher or manual esptool.

The original SONOFF onboard firmware-update page is not intended for installing these raw merged ESP32 images.

</details>

## Troubleshooting

| Symptom | What to check |
| --- | --- |
| USB port not visible | Use a data cable, desktop Chrome/Edge, correct serial driver and close other serial clients. |
| Backup unavailable before upgrade | Older firmware may not support USB management. Use the onboard backup page or manual dataset export. |
| Browser loses connection after restart | Allow reconnection and follow the status prompts. A serial-port open may reset some devices. |
| No normal Web UI after Fresh installation | Configure Ethernet or Wi-Fi via USB; wait for OpenThread startup. |
| Ethernet-only device cannot connect | Check cable, DHCP and rapid blue LED. USB Settings can return it to Auto. |
| Continuous red flashing | Radio fault, not a normal detached Thread pulse. Inspect USB radio status and startup logs. |
| Red/blue alternation | Radio update active; keep power connected. |
| Thread devices missing after upgrade | Verify the saved and current datasets match; do not form a new network unnecessarily. |
| Home Assistant cannot discover or reach devices | Check IPv6, mDNS, routing, the intended Thread network and firewall/VLAN policy. |

<details>
<summary><strong>USB serial console and recovery commands</strong></summary>

Use a serial terminal at **115200 baud, 8N1, no flow control**. Press Enter to obtain the console prompt. Close the terminal before connecting the browser.

| Command | Purpose |
| --- | --- |
| `dongle help` | List Dongle-M-specific commands and usage |
| `dongle` | View device settings |
| `dongle get [key]` | Read non-sensitive settings |
| `dongle set <key> <value>` | Set a validated override |
| `dongle reset <key>` | Remove a saved override |
| `dongle netmode auto` | Ethernet first, Wi-Fi fallback |
| `dongle netmode ethernet` | Ethernet only |
| `dongle netmode wifi` | Wi-Fi only |
| `dongle netmode --default` | Restore the compiled default mode |
| `dongle hostname <name>` | Configure a unique hostname |
| `dongle hostname --default` | Restore the default hostname |
| `dongle rcp-status` | Inspect radio identity and recovery state |
| `dongle reboot` | Restart the ESP32 |

Hostnames are single DNS labels, 1–32 lowercase letters, digits or hyphens, with no leading or trailing hyphen. Backbone changes apply after restart; hostname changes can update mDNS immediately, with DHCP changes on the next boot.

The device-management console remains useful without normal network access. OpenThread commands need the Thread stack to be initialised. Type `help` to see the available console commands, or `dongle help` for the Dongle-M-specific command usage.

</details>

If you need help, [open a GitHub issue](https://github.com/Scoobler/esp-thread-br-sonoff-donglem/issues) with your device model, firmware and RCP versions, backbone mode, LED behaviour, steps to reproduce and relevant **sanitised** console logs. Never include Wi-Fi passwords, full datasets or unencrypted backup files.

## Security and responsible use

The Dongle-M's onboard HTTP management interface and REST API are intended for trusted local networks. They are **not authenticated or HTTPS-encrypted**. Do not forward management ports to the internet.

Browser-origin and content-type checks reduce cross-origin writes; they are not a replacement for authentication, network access controls or comprehensive DNS-rebinding protection. Backup encryption protects exported credentials, not the management connection itself.

Keep a secure backup before firmware updates, retain the original release files and keep the USB connection uninterrupted during flashing. This is independently maintained community firmware, not an official SONOFF or Espressif product release. Use it at your own discretion.

## Developers

<details>
<summary><strong>Hardware and firmware architecture</strong></summary>

| Component | Dongle-M configuration |
| --- | --- |
| Host | ESP32-D0WDR2-V3, 16 MB flash, 2 MB in-package PSRAM |
| Radio | EFR32MG24, Spinel over UART1 |
| UART | Host RX GPIO13, TX GPIO17, 8N1, no flow control |
| RCP runtime baud | Automatically detected: 115200 or 460800 |
| Ethernet | IP101GA PHY, RMII, address 1 |
| Ethernet GPIOs | MDC 23, MDIO 18, reset 5, clock input 0 |
| RGB LED | Active-high PWM: red 4, green 14, blue 2 |
| MG24 control | Reset GPIO15 (active low), bootloader select GPIO12 |

GPIO12 is also an ESP32 bootstrapping pin. Do not drive it high during ESP32 reset. The board-specific radio manager owns embedded recovery; Espressif's separate automatic RCP updater is disabled in the Dongle-M profile.

The project extends [Espressif's esp-thread-br](https://github.com/espressif/esp-thread-br) rather than implementing a new Thread stack. OpenThread runs on the ESP32 with the MG24 acting as a radio co-processor.

### Flash layout

| Region | Offset |
| --- | --- |
| Bootloader | `0x1000` |
| Partition table | `0x8000` |
| NVS | `0x9000` |
| OTA selection | `0xF000` |
| PHY calibration | `0x11000` |
| Application slot 0 | `0x20000` |
| Application slot 1 | `0x320000` |
| Web storage | `0x620000` |

Use the generated ESP-IDF flash metadata rather than hard-coding these addresses in new build tools. The release assembler validates the layout and the corresponding Full and Upgrade images.

</details>

<details>
<summary><strong>Building from source and packaging firmware</strong></summary>

The [source build guide](docs/sonoff-dongle-m-rcp-maintenance.md) walks through setting up ESP-IDF, preparing the radio firmware, building the ESP32 application and generating the Full and Upgrade images.

You will need ESP-IDF v5.5.6 and the matching SONOFF MG24 GBL file. The standalone GBL is not included in the repository; the guide provides the required filename, size and checksum. A matching download must be obtained separately. If you simply want to install the firmware, use the published images instead — they already include the RCP.

</details>

<details>
<summary><strong>CI, release integrity and validation</strong></summary>

GitHub Actions validates the browser, settings, host harnesses and release tooling. Candidate builds verify the MG24 firmware, compile the ESP32 application, create both standard images and assemble the matching Web Flasher. Candidate artifacts are downloadable without updating the public release.

Version tags support automated builds and publication, or promotion of an explicitly qualified, previously built artifact set. The public release and Web Flasher must reference the same firmware hashes. Build timestamps can change binary hashes; a successful rebuild does not automatically establish byte-for-byte equivalence with a physically tested candidate.

Extended testing of the firmware implementation included in v3.1.1 on a Dongle-M and a large Matter network showed stable internal RAM and PSRAM. Peak use reached 88 buffers and all 512 became available again.

The v3.0.0 release candidate completed 60/60 final operator-reported hardware acceptance checks after the earlier development qualification campaign. Testing included Fresh and Upgrade installations, encrypted backup/restore, Thread attachment, Ethernet/Wi-Fi operation, topology/diagnostics and compatible-radio retention. Earlier campaigns also exercised explicit radio replacement and automatic recovery. Automated regression results and any known limitations belong in the corresponding release notes.

See the [CI and release guide](docs/ci/dongle-m-releases.md) and the [Actions history](https://github.com/Scoobler/esp-thread-br-sonoff-donglem/actions) for build and release procedures.

</details>

### Further reading

| Document | Topic |
| --- | --- |
| [Settings and REST API](docs/br-settings.md) | Configuration keys, diagnostics and backup format |
| [CI and release procedure](docs/ci/dongle-m-releases.md) | Build inputs, validation and publication |
| [Building from source](docs/sonoff-dongle-m-rcp-maintenance.md) | Build instructions and radio firmware integration |
| [Changelog](CHANGELOG.md) | Changes across releases |
| [Release history](https://github.com/Scoobler/esp-thread-br-sonoff-donglem/releases) | Downloads and version-specific notes |

## Credits and community

This project is built on the excellent work of [Espressif](https://www.espressif.com/), [ESP-IDF](https://github.com/espressif/esp-idf), [esp-thread-br](https://github.com/espressif/esp-thread-br), [OpenThread](https://openthread.io/) and [esptool-js](https://github.com/espressif/esptool-js). The upstream Border Router and Web UI form the foundation of the firmware; the Dongle-M adaptation adds board support, management, recovery and installation features.

Thank you to **SONOFF and the Dongle team** for supplying the official MG24 OpenThread RCP firmware and granting permission for its inclusion and redistribution within the project firmware. The embedded radio firmware remains subject to its respective copyright ownership and is separate from the project's open-source licence. See the [SONOFF RCP notice](docs/ci/SONOFF-RCP-NOTICE.txt). This permission does not imply endorsement or official support.

Special thanks to **[Igor Sweet](https://github.com/igor-sweet)** and **[@mRgAmEwAtCh](https://github.com/mRgAmEwAtCh)** for their contributions to the project. Thanks also to everyone testing firmware on real hardware, reporting issues, sharing diagnostic results, suggesting improvements and helping other users in the community. Those contributions make a real difference to the quality and reliability of the firmware.

Issues, constructive feedback and pull requests are welcome. Please see the [contributors](https://github.com/Scoobler/esp-thread-br-sonoff-donglem/graphs/contributors) and [issue tracker](https://github.com/Scoobler/esp-thread-br-sonoff-donglem/issues) for the wider community's work.

---

<div align="center">

### Support the project

If this firmware has been useful, optional support helps continued development and hardware testing.

**[☕ Buy me a coffee](https://buymeacoffee.com/scoobler)**

[Back to top](#sonoff-dongle-m--openthread-border-router)

</div>
