# Building the Dongle-M firmware from source

This guide covers building the ESP32 OpenThread Border Router firmware and packaging the two standard installation images. The ESP32 application includes a SONOFF MG24 radio image for automatic recovery.

If you just want to install or upgrade your Dongle-M, use the [Web Flasher](https://scoobler.github.io/esp-thread-br-sonoff-donglem/) or download the [published firmware](https://github.com/Scoobler/esp-thread-br-sonoff-donglem/releases/latest). No separate radio download is needed.

## 1. Set up ESP-IDF

Install Git, Python 3 and [ESP-IDF v5.5.6](https://docs.espressif.com/projects/esp-idf/en/v5.5.6/esp32/get-started/), including the ESP32 toolchain. Activate the ESP-IDF environment before running the commands below.

From a Linux or macOS shell:

```bash
git clone --recurse-submodules https://github.com/Scoobler/esp-thread-br-sonoff-donglem.git
cd esp-thread-br-sonoff-donglem
idf.py --version
```

To build a particular release, check out its tag and update the submodules to match.

## 2. Obtain the MG24 firmware

The build needs the exact SONOFF EFR32MG24 OpenThread RCP GBL used by this project. The standalone file is not included in the Git repository. SONOFF has kindly granted permission for its inclusion in our distributed ESP32 firmware images.

SONOFF provides radio firmware through its [Dongle Flasher](https://dongle.sonoff.tech/sonoff-dongle-flasher/). Obtain the matching GBL from SONOFF and check it against the following details. If you cannot obtain the exact file, contact SONOFF or open a GitHub issue before attempting a source build; there is no verified direct download link for this particular binary in this guide.

| Property | Required value |
| --- | --- |
| Device | Dongle-M, EFR32MG24 |
| RCP version | 2.4.4 |
| Runtime and bootloader baud | 115200 |
| Spinel identity | `SL-OPENTHREAD/2.4.4.0_GitHub-7074a43e4` |
| File size | 120264 bytes |
| SHA-256 | `d134ae0b0d3082598cb89434212ec40043c37ab338e8ac5fefa48cfe672a2a5f` |

The version number alone is not sufficient: different builds with the same version label may have different contents.

Create the firmware directory and copy the downloaded GBL to the filename expected by the build:

```bash
mkdir -p .local/firmware
cp /path/to/downloaded.gbl .local/firmware/donglem_mg24_openthread_stable_2.4.4_115200.gbl
```

Replace `/path/to/downloaded.gbl` with the actual path to your file.

Verify it before building:

```bash
python3 tools/release/verify_dongle_m_rcp_firmware.py \
  --firmware .local/firmware/donglem_mg24_openthread_stable_2.4.4_115200.gbl \
  --expected-size 120264 \
  --expected-sha256 d134ae0b0d3082598cb89434212ec40043c37ab338e8ac5fefa48cfe672a2a5f
```

The build also performs this check automatically. A missing or different GBL will stop the build. Do not bypass the check.

See the [radio firmware record](ci/sonoff-mg24-2.4.4.json) and [SONOFF copyright notice](ci/SONOFF-RCP-NOTICE.txt) for details.

## 3. Build the firmware

Run the board-specific build wrapper from the repository root, with ESP-IDF active:

```bash
build_dir=examples/basic_thread_border_router/build-sonoff-dongle-m

python3 tools/release/build_dongle_m.py --build-dir "$build_dir"
```

The wrapper selects the ESP32 target, uses the Dongle-M board defaults, and checks the resulting SDK configuration. Use a new build directory for each clean build; the wrapper will not reuse an existing effective SDK configuration.

You can set a custom build version with the optional `--project-ver` argument.

## 4. Create the installation images

```bash
python3 tools/release/merge_dongle_m_image.py "$build_dir" \
  --output artifacts/sonoff-dongle-m-full.bin

python3 tools/release/create_upgrade_image.py "$build_dir" \
  --output artifacts/sonoff-dongle-m-upgrade.bin
```

Both tools generate a matching SHA-256 checksum file.

| Image | Flash offset | Use |
| --- | --- | --- |
| `sonoff-dongle-m-full.bin` | `0x0` | Fresh installation, after a full-chip erase |
| `sonoff-dongle-m-upgrade.bin` | `0x20000` | Settings-preserving update of a compatible existing installation |

See the [README's alternative installation methods](../README.md#alternative-installation-methods) for manual flashing instructions. Back up your settings and Thread dataset first.

For flashing individual ESP-IDF components, use the generated `flash_args` or `flasher_args.json` in the build directory.

## 5. Test your build

Check startup, RCP detection, Thread attachment, Ethernet and Wi-Fi, the onboard Web UI and USB management. If you intend to use the Upgrade image, verify that the existing settings and Thread dataset survive the upgrade.

A local build is not automatically equivalent to a published, hardware-tested release. Test your changes on suitable hardware before using them in a working Thread network.

## Maintainer notes: changing the embedded radio image

<details>
<summary><strong>RCP integration and release maintenance</strong></summary>

Changing the bundled radio firmware is different from installing an alternative compatible RCP on an individual Dongle-M. The latter does not require rebuilding the ESP32 firmware; see the [README](../README.md#mg24-radio-firmware).

The embedded radio metadata currently appears in several parts of the code and build tooling. Before replacing the bundled image, consolidate its metadata into a single source used by the relevant production consumers, while preserving independent integrity checks. This improvement is deferred for the existing v3.0.0 bundle.

The following areas need review when changing the embedded image:

| Area | Files or settings |
| --- | --- |
| Embedded bytes, identity, baud and digest | `examples/basic_thread_border_router/main/dongle_m_embedded_rcp.c` and `CMakeLists.txt` |
| Radio startup and recovery | `dongle_m_rcp_startup.c`, `dongle_m_rcp_update.c`, `dongle_m_rcp_recovery.c` and `dongle_m_rcp_bootloader.c` |
| Board defaults | `sdkconfig.defaults.sonoff_dongle_m` and `Kconfig.projbuild` |
| Build and release verification | `.github/workflows/build_dongle_m.yml`, `tools/release/` and the firmware record under `docs/ci/` |
| Browser and regression tests | Installed-device USB status, bundle verification and version-specific fixtures |

Record the exact GBL size, SHA-256, Spinel identity, runtime baud and bootloader baud. Confirm distribution permission and attribution before including a replacement in public firmware.

Keep the browser's update verification based on the installed firmware's reported target rather than a hard-coded latest version. The bundle hash identifies the existing update transaction; the current transaction design does not require a protocol redesign merely to replace the embedded image.

Retain automatic detection at both supported runtime baud rates. The ESP32 USB programming speed is separate from the MG24 UART and bootloader speeds.

Use the standard Full and Upgrade image tools, rather than the historical DMPKG package format. Run the host and browser regression tests and check radio retention, automatic recovery and explicit updating on hardware whenever the radio implementation changes.

For the official CI workflow, see the [release guide](ci/dongle-m-releases.md).

</details>
