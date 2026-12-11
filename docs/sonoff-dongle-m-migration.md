# Sonoff Dongle-M Upstream Migration

This document records the important engineering decisions behind migrating the original Sonoff Dongle-M OpenThread Border Router proof-of-concept to the current upstream-based implementation.

It is intended as a historical technical reference for future maintenance and upstream updates, not an active instruction document. Candidate-specific gates, old baselines, plans and decisions describe the state at the time recorded. Follow the current `AGENTS.md` and user-approved scope for ongoing work. Installation and user documentation belongs in the main `README.md`.

---

## Baseline

The current implementation was rebuilt against Espressif's `esp-thread-br` rather than continuing to modify the original proof-of-concept.

- **Upstream:** Espressif `esp-thread-br`
- **Upstream baseline:** `0bad9f1f69cebe2e2ab768bbc6f71769a3661e33`
- **ESP-IDF:** v5.5.4
- **Legacy Dongle-M reference:** `0a1c04447762d31abd7acd8ff28dcc810f041e19`

The migration retains the current upstream architecture and Web UI wherever practical. The legacy custom Web UI was not ported.

The main objective is to keep Dongle-M-specific changes isolated so future Espressif updates can be adopted without repeatedly rebuilding a heavily modified fork.

---

## Board support

Current upstream provides the `ESP_BR_BOARD_TYPE` Kconfig architecture. The Dongle-M is implemented within this as:

`CONFIG_ESP_BR_BOARD_SONOFF_DONGLE_M`

Hardware-specific configuration is kept in the board profile and Dongle-M-specific components rather than being scattered through generic OTBR code.

Non-Dongle builds retain the normal upstream paths.

### ESP32

Validated on the tested Dongle-M:

- ESP32-D0WDQ2-V3, revision 3.1
- 16 MB flash
- DIO, 40 MHz

### EFR32MG24 RCP UART

| Function | ESP32 GPIO |
| --- | ---: |
| RX | GPIO13 |
| TX | GPIO17 |
| Reset (active low) | GPIO15 |
| Bootloader selection | GPIO12 |

The host probes a compatible Spinel RCP at **115200 baud** and then **460800
baud**, using 8N1 with no flow control. It does not change the MG24 UART
configuration.

GPIO12 and GPIO15 are board metadata only in the current profile and are not driven to replace or update the MG24 firmware. GPIO12 is an ESP32 bootstrapping pin; future active bootloader control must not drive it high while the ESP32 is resetting.

### Ethernet

The Dongle-M uses an **IP101GA** PHY over the classic ESP32 RMII interface.

| Function | GPIO / value |
| --- | ---: |
| RMII clock | GPIO0 |
| MDC | GPIO23 |
| MDIO | GPIO18 |
| PHY reset | GPIO5 |
| PHY address | 1 |

The fixed classic-ESP32 RMII signals are TX_EN GPIO21, TXD0 GPIO19, TXD1 GPIO22, RXD0 GPIO25, RXD1 GPIO26 and CRS_DV GPIO27.

### RGB LED

| Colour | GPIO |
| --- | ---: |
| Red | GPIO4 |
| Green | GPIO14 |
| Blue | GPIO2 |

The RGB channels are **active-high** and driven using ESP-IDF LEDC PWM.

The current policy provides:

- Red → Green → Blue boot self-test
- Blue for Ethernet
- Orange for Wi-Fi
- Purple for provisioning/recovery SoftAP
- Short green Thread-attached pulse
- Short red Thread-detached/disabled pulse

---

## Stock MG24 RCP compatibility

The current supported radio firmware is the **stock Sonoff Thread RCP**, installed using the original Sonoff firmware before replacing the ESP32 firmware.

The verified RCP communicates using Spinel over UART at 115200 8N1 with no flow control and reports radio capabilities `0x00ff`.

It does not advertise `RX_ON_WHEN_IDLE`.

ESP-IDF v5.5.4 exposes `CONFIG_OPENTHREAD_RX_ON_WHEN_IDLE`. This requirement is disabled for the Dongle-M profile so the host does not require a capability the stock RCP does not advertise.

This changes only the host's required capability mask; it does not modify or fake the RCP's reported capabilities.

Stage 5 private validation candidates embed the immutable, Sonoff-authorised
MG24 GBL as read-only application data. The common RCP manager retains a
working compatible RCP at either 115200 or 460800 baud unless the owner has
persisted an explicit update request. After exhausted Spinel detection it may
install the verified bundle automatically; explicit requests persist before a
controlled restart. The manager commits each of at most three attempts before
bootloader entry, reconciles an interrupted transfer by probing first, and
holds the ESP32 in a console-visible fault state after failure or exhaustion.
It requires neither `rcp_fw`, DMPKG metadata nor unpublished v3 state; legacy
staged state is ignored rather than treated as authorization.

The embedded GBL is SHA-256 and Gecko-header validated before any UART/GPIO
ownership change. The updater returns the MG24 to application mode and releases
UART1 before the manager performs post-install Spinel verification. This is a
private Stage 5 hardware-validation candidate, not a public release policy.

### Stage 5 pre-flash candidate record

- Private branch: `stage5/embedded-rcp-private`
- Candidate source: `54be719eebe2c7edf14080b1448abfeb945e4097`
- Project identity: `v3.0.0-stage5-private`
- ESP-IDF: v5.5.6
- Embedded Sonoff MG24 GBL: 120264 bytes,
  SHA-256 `d134ae0b0d3082598cb89434212ec40043c37ab338e8ac5fefa48cfe672a2a5f`
- Full image at `0x0`: SHA-256
  `c7d28686ec787feebfa40c96693e342aba6a946dd647dd482d664b4a5c6543cb`
- Upgrade image at `0x20000`: SHA-256
  `1627d0146d5551376459caabd7aaea2c8cc7e74736955d15939eeaf97fa945a6`
- Upgrade image SHA-256 checks the complete padded image and places the same
  application bytes in OTA 0 and OTA 1. The Full image likewise has matching
  application bytes at `0x20000` and `0x320000`.
- Both images use the exact public six-partition layout. No `rcp_fw` storage or
  standalone MG24 flash segment is included. The Upgrade range begins at
  `0x20000`, so it preserves the bootloader, partition table, NVS, OTA data and
  PHY initialization region.
- The Upgrade packager accepts only that six-partition layout and rejects an
  appended `rcp_fw` partition.

Stage 4 UART ownership follow-ups are resolved in the Stage 5 path. Spinel
probing refuses an already installed UART driver; the Gecko bootloader checks
UART ownership before entry, tracks ownership only after claiming the UART,
and releases it after restoring MG24 application mode. Startup invokes the
version-returning probe before OpenThread takes UART1. One-shot diagnostic
bootloader/updater actions are not called from Stage 5 startup; explicit
`dongle update-rcp` uses the persisted manager request and controlled restart.
The status command probes without disturbing an installed OpenThread UART.

Pre-flash validation: the common production manager harness compiled and ran
with Zig 0.14.1, `-Wall -Wextra -Werror -Wpedantic`, ASan and UBSan. Upgrade
and Full packager tests passed, including strict `rcp_fw` rejection and layout
checks. This subsection records the pre-flash evidence; the physical results
are recorded below.

### Stage 5 physical qualification

Candidate `54be719eebe2c7edf14080b1448abfeb945e4097` passed all **51 applicable
functional checks** on physical Sonoff Dongle-M hardware. There were no
failures.

- Direct v2.4.1 upgrades retained configuration, Wi-Fi, the Thread dataset and
  the existing RCP at both 115200 and 460800 baud.
- Clean Full installations retained compatible RCP firmware at both baud rates.
- Ethernet, Wi-Fi, Web UI, Home Assistant/Matter and bidirectional TREL all
  operated correctly.
- An explicit update replaced v2.4.5 with the bundled v2.4.4, preserved
  settings, completed GBL transfer in 17.57 s, verified Spinel at 18.33 s and
  reached Thread-router operation at 23.88 s.
- Explicit same-version reinstallation succeeded.
- Automatic Zigbee-to-Thread conversion succeeded with both Full and Upgrade
  artifacts. Sonoff Zigbee installation replaces the ESP32 firmware, so this
  is a Fresh-installation scenario; settings preservation is not an applicable
  acceptance requirement.
- Software reboots and cold power cycles did not repeat successful
  installations.

This qualification covers the candidate and artifacts recorded above. It does
not authorize a public release, merge to `main`, tag, publication or Stage 6.

### Stage 5 fault-injection qualification and closeout

Candidate `85928575` passed all **66 applicable fault-injection checklist
items** on physical hardware. The qualification confirmed durable restart after
the pre-install attempt commit; simulated post-transfer restart; simulated
transport and verification failures; persistent attempt records across software
and cold reboots; three-attempt exhaustion; fault LED indication; console
availability; and inhibition of backbone/OpenThread startup.

Authorised recovery was completed from the captured pre-recovery state
`verification-pending`, attempts `2`. It was not an exhausted transaction, so
this evidence must not be described as a physical exhausted-to-explicit
recovery. The genuine authorised transfer uploaded the GBL in **16.552 s**,
released UART at **16.752 s**, and verified v2.4.4 at 115200 baud at
**17.312 s**. The explicit transaction then reported `COMPLETE`, attempts `1`,
error `0`, with authorisation consumed. Thread leader operation was reached at
44.002 s; bidirectional TREL operated with zero outbound failures.

Software and cold reboots did not repeat installation. The manager and FI state
were cleared. The normal Stage 5 Upgrade was restored successfully; FI commands
were absent and settings, RCP, Thread, WebUI and TREL were retained.

The existing native coverage was not repeated unnecessarily. The strict C
manager harness separately covers persistent three-attempt exhaustion and
fresh explicit transaction replacement (`test_exhaustion_survives_reboots` and
`test_explicit_request_is_a_fresh_transaction`), while the Python model covers
persistent exhaustion and consumed explicit authorization. It does not provide
a single end-to-end exhausted-to-authorized-install test; the physical record
therefore remains accurately limited to recovery from verification-pending at
attempts 2.

Production exclusion evidence remains: FI hooks and commands are guarded by
`CONFIG_ESP_BR_DONGLE_M_RCP_FAULT_INJECTION`; normal effective-config
validation rejects that symbol; the restored normal Upgrade exposed no FI
commands. The existing `dongle rcp-status` UART-ownership diagnostic follow-up
is retained: status probing does not disturb an installed OpenThread UART.

The remaining qualification limits are a genuine interrupted MG24 write and a
physical clear-while-RCP-unavailable FI interlock test. Subject to review, the
recommended disposition is to accept Stage 5 and locally integrate the private
work into `development/dongle-m-v3`. This is not authorization to merge to
`main`, publish or start Stage 6.

### Completed abnormal-recovery qualification and retained limitations

Existing native coverage consists of the production C manager harness in
`examples/common/thread_border_router/tests/dongle_m_rcp_manager_test.c` and
the Python recovery model and transfer tests in
`examples/common/thread_border_router/tests/test_dongle_m_rcp_recovery.py`.
Together they cover retention, explicit requests, automatic recovery, durable
attempts, three-attempt exhaustion, bundle validation, NVS read/write refusal,
post-install verification failure and interrupted-state probe reconciliation.
They do not exercise the real ESP-IDF NVS adapter across a reboot, the actual
controlled restart path, or a physical MG24 transport interruption.

The development-only manager-boundary seam described in the proposal was
implemented and qualified in the private FI build. Hardware exercised the
durable restart, simulated transport/verification outcomes, persistent retry
budget, fault hold, and authorised explicit recovery paths. The existing native
tests cover the corresponding manager invariants separately; no additional
native run is required for this closeout.

The seam is compiled out of production configurations and does not alter
the bootloader, UART or XMODEM implementation. Do not deliberately interrupt
an MG24 flash write. Simulated transport failures and reset points are useful
for manager/NVS correctness but are not evidence of a genuine interrupted
MG24 transfer. A separate, explicitly approved hardware experiment would be
needed for that claim.

Checkpoint 4 rev3 corrects the rev2 recovery panic: the Xtensa main-task call
chain had inlined 2049-byte metadata and 512-byte hash buffers, exhausting the
configured 5120-byte stack. The candidate now heap-allocates those buffers,
keeps the validators out of the startup/update frames, and reports stack
high-water and heap-integrity checkpoints. The corrected rev3 image was used
for the recorded recovery/retention hardware stages.

---

## Partition layout

The current Dongle-M partition layout is:

| Partition | Offset | Size |
| --- | ---: | ---: |
| NVS | `0x9000` | 24 KiB |
| OTA data | `0xf000` | 8 KiB |
| PHY init | `0x11000` | 4 KiB |
| OTA 0 | `0x20000` | 3 MiB |
| OTA 1 | `0x320000` | 3 MiB |
| Web storage | `0x620000` | 512 KiB |

The layout preserves upstream OTA support while using the Dongle-M's 16 MB flash.

The embedded GBL occupies application space only; no `rcp_fw` partition is
present. A Full image is flashed at `0x0`; an Upgrade image is flashed at
`0x20000` and writes the two app slots and web storage only. Both use the same
embedded application and preserve NVS, OTA selection and PHY calibration.

For builds and release packaging, the flash metadata generated by ESP-IDF is authoritative rather than the offsets documented here.

---

## OpenThread startup

The infrastructure interface must be selected before OpenThread is initialised.

ESP-IDF requires `esp_openthread_set_backbone_netif()` to run before `esp_openthread_init()`, so the Dongle-M determines its Ethernet/Wi-Fi backbone first and then starts OpenThread using that interface.

The corrected startup path also maintains one matching OpenThread lock scope through Border Router initialisation, dataset handling and `esp_openthread_auto_start()`.

Both behaviours were established during hardware testing and are retained in the current implementation.

Within that lock scope, `esp_br_settings_apply_boot()` records the stack defaults and applies the persisted settings after Border Router initialisation and before `esp_openthread_auto_start()`. This lets it change settings that require Thread to be stopped and keeps Border Router initialisation from overwriting saved values. It also enables TREL by default. The settings routes are registered through `esp_br_web_register_extension()`, so they precede the static-file catch-all. See [br-settings.md](br-settings.md). Contributor-tested on two units; not yet validated by the maintainer.

### v2.4.0 unified settings boundary

The table in `esp_br_settings.c` is the single authority for writable advanced
Thread settings: it describes type, range, default, persistence, runtime apply,
restart requirements and interface exposure. The WebUI REST handlers and the
serial `dongle get/set/reset` commands use that same validation and NVS path.
The existing `dongle_m_settings.c` remains the owner of the board-specific
backbone mode and hostname keys in the `br` namespace; those keys are not copied
into the `br_settings` namespace. It registers backup callbacks so those values
participate in the portable schema without duplicating ownership. Wi-Fi
credentials and the Active Dataset remain owned by their existing
ESP-IDF/OpenThread services.

TX power and CCA threshold are deliberately not writable settings. They remain
read-only values in the Radio diagnostics response, and old NVS overrides are no
longer loaded or applied. Restore imports ignore those fields with a warning.

The portable `dongle-m-backup` v1 schema separates device, advanced Thread,
Wi-Fi and Active Dataset sections. Ordinary exports omit sensitive values;
explicit sensitive Wi-Fi/dataset export is encrypted in the browser using
vendored Noble AES-GCM/PBKDF2 modules. Wi-Fi updates reuse the existing
`wifi_config` namespace, preserve a blank password during unrelated updates,
and require an explicit clear action to remove it. The legacy `esp-br-backup`
v1 shape remains accepted for supported imports.

The upstream Web server has two small integration hooks: extension URI
registration and an application-owned HTML script path. The latter appends
`/br/web-extension.js` to SPIFFS HTML responses, so an application-only Upgrade
can add Settings and Radio navigation while preserving the old SPIFFS partition.
The modified upstream files are `components/esp_ot_br_server/include/esp_br_web.h`,
`src/esp_br_web.c` and `frontend/static/api.js`; the first two add the generic
hook and the last removes extension-specific links so non-extension builds keep
their original navigation.

---

## Network policy

The Dongle-M uses deterministic **Ethernet-first** infrastructure selection:

| Situation at startup | Behaviour |
|---|---|
| No Ethernet link within 8 s | Use saved Wi-Fi (about 12 s), or open the first-time provisioning SoftAP if none is saved |
| Ethernet link and IPv4 within 15 s | Use Ethernet |
| Ethernet link, but no IPv4 within 15 s | Fall back as above |
| The lease arrives after the wait gave up | Store a *slow DHCP* flag in NVS; later boots wait 30 s instead of 15 s |
| Flag set, but still no IPv4 within 30 s | Clear the flag and fall back; Ethernet is treated as failed |
| Ethernet gets IPv4 while the provisioning SoftAP is open | Leave provisioning and reboot; the next boot selects Ethernet |
| Saved Wi-Fi fails repeatedly | Open the recovery SoftAP |

The longer DHCP wait exists for switch ports that delay forwarding, such as STP/RSTP on non-edge ports or 802.1X/MAB with dynamic VLAN assignment; about 8.5 s from link-up to lease was observed on both. Without a cable only the short link wait applies, so Wi-Fi-only installations are not delayed. The waits are `ESP_BR_DONGLE_M_ETHERNET_LINK_WAIT_MS`, `ESP_BR_DONGLE_M_ETHERNET_WAIT_MS` and `ESP_BR_DONGLE_M_ETHERNET_SLOW_WAIT_MS`.

Leaving provisioning reboots instead of continuing in the same boot because the upstream Web UI only starts on an IP event received outside provisioning mode; on an IPv4-only network it would otherwise stay down until the next boot.

The Wi-Fi recovery threshold is five failed boots. The recovery SoftAP is available for approximately three minutes before normal retry behaviour resumes.

Successful Wi-Fi connection or changing the configured SSID resets the Wi-Fi failure history. Ethernet success does not reset it.

The selected infrastructure interface remains authoritative for that boot.

### Network mode and hostname settings

`dongle_m_settings.c` stores two settings in the `br` NVS namespace: `net_mode` (`auto`, `ethernet`, `wifi`) and `hostname`. Kconfig provides the defaults (`ESP_BR_DONGLE_M_NETMODE_DEFAULT`, `ESP_BR_DONGLE_M_HOSTNAME`); the `dongle` console command changes the stored values.

| Mode | Startup | Runtime |
|---|---|---|
| `auto` | As in the table above | As described below |
| `ethernet` | Waits for an Ethernet IPv4 address indefinitely; Wi-Fi and the SoftAP are never started | An Ethernet loss does not reboot into Wi-Fi; the device waits for Ethernet to return |
| `wifi` | Ethernet is not started | No Ethernet recovery reboots |

The console command is registered before backbone selection, so the mode can be changed while an Ethernet-only device is waiting.

`dongle netmode --default` removes only `br/net_mode`; the compiled Kconfig mode is selected on the next reboot. It is successful if no override is stored and does not affect hostname, Wi-Fi credentials, Thread data, or other NVS state. In Ethernet-only mode, missing link or IPv4 causes a 100 ms blue on/off fault flash; link and IPv4 restoration returns automatically to the normal Ethernet LED policy. RCP faults retain priority.

`esp_ot_br.c` sets the upstream mDNS hostname `esp-ot-br`; the board code then applies the configured hostname, so no upstream file needs to change. A hostname that was set explicitly (or a non-default Kconfig hostname) is also applied with `esp_netif_set_hostname()` on `ETHERNET_EVENT_START` and before the Wi-Fi station connects, so it is sent as DHCP option 12. Without such a setting the DHCP hostname stays at the ESP-IDF default.

All three modes, the hostname (including DHCP option 12, verified with a packet capture) and retention across the Upgrade image were tested on a Dongle-M.

---

## Runtime infrastructure recovery

Live replacement of the OpenThread backbone was investigated but deliberately not implemented.

OpenThread core can reinitialise Border Routing against another infrastructure index, but ESP-IDF v5.5.4 does not expose a complete public operation to atomically rebind the Espressif backbone netif and all dependent platform services.

Partially changing the interface risks inconsistent state across services such as UDP bindings, NAT64/DNS64, mDNS, RA/ND and routing.

The Dongle-M therefore uses a **controlled reboot** for infrastructure recovery rather than manipulating private Espressif state.

### Ethernet → Wi-Fi

When Ethernet is active:

- loss is confirmed for approximately **5 seconds**;
- a brief interruption is ignored if Ethernet recovers;
- if Ethernet remains unavailable and saved Wi-Fi exists, the device performs a controlled reboot;
- normal startup then selects Wi-Fi;
- without saved Wi-Fi, the device remains running rather than entering a reboot loop.

### Wi-Fi → Ethernet

When Wi-Fi is active:

- Ethernet must obtain usable connectivity;
- Ethernet must remain continuously available for **30 seconds**;
- loss during that period cancels the timer;
- after 30 seconds of stable Ethernet, the device performs a controlled reboot;
- normal startup restores preferred Ethernet operation;
- after three such reboots without Ethernet staying up, the device stays on Wi-Fi for 30 minutes before trying again (`ESP_BR_DONGLE_M_ETHERNET_RECOVERY_MAX`);
- ten minutes of stable Ethernet reset this backoff.

The recovery-attempt count persists in NVS. The 30-minute cooldown timer is RAM-only, so a power cycle restarts the cooldown timing; persistence of cooldown timing across resets is deliberately deferred.

The Thread dataset, Wi-Fi configuration and MG24 firmware are not deliberately altered by these recovery reboots.

This approach has been hardware validated in both directions. The three-attempt
recovery backoff, full 30-minute cooldown and cooldown expiry have also been
exercised on hardware. Remembering a slow DHCP network in NVS and using the
subsequent 30-second startup wait remain untested.

---

## Release packaging

The public release format is a single merged **ESP32 host image**, flashed at offset `0x0`.

The repository tool:

`tools/release/merge_dongle_m_image.py`

reads ESP-IDF's generated `flasher_args.json` and uses it as the authoritative source for the images, offsets and flash configuration.

The tool:

1. verifies that the ESP-IDF-listed images exist;
2. refuses to include an image identified as RCP firmware;
3. invokes `esptool merge_bin` using the generated flash settings;
4. creates one ESP32 image for flashing at `0x0`;
5. writes a matching SHA-256 checksum.

The merged package contains:

- bootloader
- partition table
- initial OTA data
- `esp_ot_br`
- `web_storage`

It contains the immutable verified MG24 GBL only as application read-only data;
it contains no standalone MG24 flash segment.

Generated images remain beneath the ignored `artifacts/` directory and are not committed.

---

## Hardware validation

The current upstream-based implementation has been tested on physical Sonoff Dongle-M hardware.

Validated areas include:

- ESP32 board profile and 16 MB flash
- stock MG24 Spinel communication and OpenThread operation
- IP101GA Ethernet
- Wi-Fi
- first-time provisioning
- recovery provisioning
- current upstream Web UI
- Thread network creation/joining and saved dataset restoration
- Border Routing and NAT64
- Home Assistant / Matter operation
- active-high RGB status behaviour
- Ethernet-first startup
- Ethernet → Wi-Fi recovery
- Wi-Fi → Ethernet recovery
- Thread reattachment following controlled reboot

### Merged image validation

The single ESP32 image generated by `tools/release/merge_dongle_m_image.py` has also been hardware validated by flashing it at `0x0`.

The test covered:

1. clean boot;
2. first-time SoftAP;
3. Wi-Fi commissioning;
4. applying an existing Thread Active Dataset;
5. joining the Thread network as a router;
6. connecting Ethernet while running on Wi-Fi;
7. the 30-second Ethernet stability timer;
8. controlled reboot;
9. successful restart using Ethernet.

The metadata-driven merged-image path is therefore considered **hardware validated**.

### v2.0.2 validation record

The v2.0.2 candidate was validated on Ethernet and Wi-Fi Dongle-M units from
source `178975dbf68cbf16631f3f942d6ebdec5f94dd8a`, built with ESP-IDF v5.5.4.
Tests 1–5, 7 and 8 passed, including the full 30-minute Ethernet-recovery
cooldown and its expiry. Remembered slow-DHCP/NVS behaviour was not tested.

The tested firmware checksums were local `020bd736…` and CI `c0e96a58…`.
They identify the tested images only; no binary-reproducibility claim is made.

### Checkpoint 3B engineering baseline (not a release candidate)

The local Checkpoint 3B baseline has hardware evidence for a production
candidate with MG24 OpenThread 2.4.5 at 460800 baud (22/22 acceptance tests)
and the original Sonoff MG24 OpenThread 2.4.4 at 115200 baud (16/16 regression
tests). An explicitly enabled diagnostic migration from the stock 115200-baud
RCP to the staged 460800-baud image also passed 16/16 post-migration regression
tests and did not repeat on reboot.

This diagnostic migration was not an automatic-update policy at Checkpoint 3B.
Checkpoint 4 rev3 adds a separate, bounded recovery policy. Its recorded
hardware acceptance passed automatic Zigbee-to-Thread recovery (13/13),
already-upgraded handling (3/3), stock 115200 retention (6/6), and normal
border-router operation (6/7). Controlled interrupted-installation recovery,
persistent retry handling, native C and JavaScript regression execution, new
Matter commissioning, and final soak/release validation remain outstanding.

The baseline is release-blocked: when the MG24 runs Zigbee firmware and the
ESP32 has entered its red RCP-fault indication, later ESP32 flashing can report
an invalid flash ID (`ffffff`) until a full power cycle followed by immediate
programming-mode entry. The root cause remains unverified. The browser flasher
also needs invalid-flash-ID rejection before destructive erase operations.

---

## Current status

| Area | Status |
| --- | --- |
| Upstream-based ESP32 OTBR | **Hardware validated** |
| Dongle-M board profile | **Hardware validated** |
| Ethernet / Wi-Fi policy | **Hardware validated** |
| Runtime recovery | **Hardware validated** |
| RGB status | **Hardware validated** |
| Merged ESP32 release image | **Hardware validated** |
| Stock Sonoff MG24 RCP | **Supported / hardware validated** |
| Forced diagnostic MG24 migration | **Hardware validated; not a release policy** |
| Replacement MG24 RCP package path | **Checkpoint 4 rev3 hardware-validated baseline; unreleased** |
| Automatic MG24 recovery | **51/51 functional checks plus 66/66 FI checks passed; genuine interrupted-write and clear-while-unavailable limits retained** |
| Optional older-stock `+RCP` upgrade | **Superseded by embedded explicit-update path; Stage 5 hardware validated** |
| ESP32 flashing after RCP fault | **Release blocker / root cause unverified** |

---

## Future RCP work and Stage 5 disposition

For current embedded RCP metadata, provenance gates, and replacement
maintenance, see [Sonoff Dongle-M embedded RCP maintenance](sonoff-dongle-m-rcp-maintenance.md).

Stage 5 abnormal-recovery qualification is complete for the recorded FI scope.
The package uses the stock Sonoff-compatible bundled GBL as read-only
application data; it is not a standalone MG24 flash segment.

Before this unreleased baseline can become part of the normal release process,
the following limitations must remain explicit:

- genuine interruption during an MG24 flash write;
- physical clear-while-RCP-unavailable FI interlock coverage.

The longer-term goal is a known-compatible and versioned pair:

`ESP32 OTBR firmware + EFR32MG24 RCP firmware`

with a safe installation and recovery mechanism.

The Stage 5 candidate is hardware qualified for the recorded 51 functional and
66 FI checks. Subject to review, accept it for local integration into
`development/dongle-m-v3`; it remains private and is not authorized for
publication, `main` promotion or Stage 6.

### Private fault-injection candidate (review only)

- Source: `0b7d255f25656ef1aeb4261607f3cc62e60e8dfa` on
  `stage5/embedded-rcp-private` (implementation `218de5a5`, warning cleanup
  `0b7d255f`); ESP-IDF v5.5.6; identity `v3.0.0-stage5-fi`.
- Build: `examples/basic_thread_border_router/build-sonoff-dongle-m-stage5-fault-injection-r2`.
- Upgrade artifact: `artifacts/sonoff-dongle-m-stage5-fault-injection-upgrade.bin`,
  6,815,744 bytes, flash offset `0x20000`, SHA-256
  `e1e6171c74e3d063a5765d0be44e66fd43fc1ca714a7f4a36de8fe7ad74976d5`.
- Application SHA-256:
  `3dc16149b986723382c602681d07885c1c312adc9a1fec9c79d33aa7a4ce5db0`.
- This build sets only the private `CONFIG_ESP_BR_DONGLE_M_RCP_FAULT_INJECTION`
  symbol. Real MG24 installation is denied by default; only a durable,
  transaction-matching `dongle-rcp-fi recover` authorization can release it.
  Fault state uses a separate NVS namespace and never erases unrelated settings
  or the manager transaction. No `rcp_fw` partition is present.
- Native strict-warning Zig 0.14.1 ASan/UBSan manager tests (normal and FI
  checkpoint modes), 36 Python recovery tests and 4 SDK-config tests passed.
  This artifact has not been flashed and is not a release candidate.

### Private USB-management receive-ownership review (2026-12-03; no implementation)

The Stage 6C/6D startup-window design is not acceptable for Dongle-M use.  It
installs and deletes UART0 in `dongle_m_usb_management_run()`, treats an
already-installed driver as successful management initialization, and returns
UART0 receive ownership to the upstream REPL after one negotiation/session.
Consequently it cannot negotiate after `ot_console_start()`, in the RCP fault
hold, or after CLOSE, expiry, or a host reconnect.  The 20 ms serialized-output
budget and bounded log queue are useful properties to retain, but they do not
make the receive path exclusive.

The proposed integration is one permanent Dongle-M UART0 transport owner:

1. It attaches only to an already-installed UART0 driver; it never calls
   `uart_driver_install`, `uart_driver_delete`, `uart_param_config`, or
   `uart_set_pin`.  Failure to find the driver, attach its receive path, create
   the queues, or install the transport must return an error to boot -- never
   silently report success or fall through to competing readers.
2. Its sole RX task reads UART0 and classifies bytes before they reach a
   consumer.  A syntactically complete `DMUSB/1 NEGOTIATE` line begins or
   replaces a management session; framed bytes for that live session are
   consumed by management.  All other bytes, including escape sequences, tab,
   CR/LF and editing/history input, are enqueued in order to the console input
   stream.  Management has an always-running negotiation state, including RCP
   fault hold.  CLOSE, idle expiry, malformed/oversize frames, and host loss
   clear only management framing/session state and immediately resume
   negotiation; they never stop the RX task or hand UART reads to another task.
3. The same board transport provides the console's input stream and a single
   bounded TX serializer.  Console output, logs, negotiation acknowledgements,
   management replies and queued log events enter that serializer; management
   control replies retain the finite write deadline and logs remain bounded
   and lossy under pressure.  A session transition cannot interleave a console
   line with a NUL-framed management reply.  The console keeps the stock
   linenoise editor, ten-entry history, completion and registered commands;
   it merely reads its bytes from the transport queue instead of directly from
   UART0.

The inspected ESP-IDF console implementation exposes no supported way to instantiate its UART REPL
over an externally-owned RX/TX stream.  `ot_console_start()` calls
`esp_console_new_repl_uart()`, which configures, installs, reads from and
deletes UART0.  The apparent `linenoiseSetReadFunction()` escape hatch is a
global internal hook reset by REPL setup, and cannot safely arbitrate UART0.
Thus a Dongle-M-only wrapper cannot meet both exclusive receive ownership and
unaltered linenoise behaviour without relying on private console internals.

Implementation is therefore blocked on explicit approval of this minimal
upstream-console API addition (no ESP-IDF, managed-component, or OpenThread
source change is authorized by this record):

| Exact upstream file | Approval-gated change | Why it is necessary |
| --- | --- | --- |
| `components/console/include/esp_console.h` | Declare a public external-stream REPL constructor/configuration. | Lets an application supply already-open, non-owned input/output streams without claiming a UART. |
| `components/console/esp_console_repl_chip.c` | Implement that constructor and a deleter which never configures, installs or deletes the UART; bind the supplied streams to the REPL task. | Preserves stock REPL/linenoise semantics while preventing its direct UART RX ownership. |
| `components/console/esp_console_common.c` | Make the REPL task use the supplied streams on all supported libc configurations. | Keeps prompt, editing, history, completion and command dispatch on the supplied queue-backed stream. |
| `components/console/test_apps/console/main/test_console.c` | Add coverage for external non-owned streams and delete semantics. | Guards the ownership contract upstream. |

No `linenoise` source change is proposed.  The board-local implementation,
after that approval, is limited to
`examples/common/thread_border_router/src/dongle_m_usb_management.c`, its
header, the thread-border-router CMake dependency declaration, and the
Dongle-M startup call in `examples/basic_thread_border_router/main/esp_ot_br.c`.
It replaces the startup-only `run()` call with fail-closed transport
initialization and starts the normal console against the external stream.  No
ESP-IDF, managed dependency, or OpenThread file may be modified without the
separate approval above.

Required integration tests must use a target-side pseudo-terminal/UART driver
test harness and the actual console REPL stream, not parser-only tests or
browser-response mocks.  They must demonstrate: (a) normal typed commands,
editing escape sequences, history and tab completion through the queue;
(b) negotiation and a read-only request after the REPL is running; (c) the
same negotiation while the RCP fault hold is active; (d) repeated
NEGOTIATE/request/CLOSE, idle-expiry and disconnect/reconnect cycles followed
by normal console commands; (e) no second UART receive call/driver lifecycle
operation and fail-closed startup if the required transport cannot attach; and
(f) concurrent console output/log pressure plus management replies, proving
bounded serialized output and recovery.  Hardware qualification must retain
the unresolved DTR/RTS automatic-reset observation and the post-RCP-fault
disconnect/reset/invalid-flash-ID finding; neither is resolved or weakened by
this design review.

This is a private engineering design record only.  It authorizes no Stage 7
work, firmware build, flashing, publication, push, tag, release, or hardware
validation claim.

### USB-management console-session correction (2026-12-03; pending physical validation)

The external-stream REPL proposal above is superseded.  The approved Dongle-M
integration is local-only: the registered `dongle usb-management` command
enters one bounded binary management session synchronously. The stock ESP-IDF
REPL remains the normal UART0 owner; while the handler runs it is blocked, so
the management module is the sole UART0 receiver. It returns to normal
linenoise operation after CLOSE, expiry, error, or bounded cleanup.

The module reuses the already-installed console driver and public UART VFS
APIs; it does not install, delete, configure or repin UART0. It sends exact
`DMUSB/1 READY\r\n`; the browser must wait for it before sending the existing
nonce negotiation and binary HELLO. Leading command CR/LF is bounded, output
is serialized through the VFS path with raw line endings during the session,
and both line-ending mode and the scoped log hook are restored on every exit.
Residual queued session bytes are drained within a finite byte/time bound
before the REPL resumes. No ESP-IDF, OpenThread, or managed-component change
is required.

This keeps existing linenoise editing, history, completion and commands,
including the command registration available before RCP fault-hold branching.
The unresolved USB disconnect/reset and DTR/RTS observations are unchanged.
The shared browser tests are simulated; target compilation checks the real
integration, and physical qualification must exercise the console/management
handoff and fault-hold path before release.

### Stage 6D console-session candidate watchdog failure (2026-12-04; review required)

Physical activation of commit `3ec5b3966c909838a8d25e7e1faef13a20344631`
reaches the synchronous `dongle usb-management` handler, sends
`DMUSB/1 READY\r\n`, and accepts the browser nonce negotiation.  It then
panics with the CPU0 interrupt watchdog and resets (`SW_CPU_RESET`) before the
browser receives the nonce ACK.  This is a confirmed software failure; it is
not hardware validation and no candidate is approved for promotion, release,
tagging or publication.

The supplied ELF identity was verified against
`examples/basic_thread_border_router/build-sonoff-dongle-m-stage6d-console-20bc0863-r2/esp_ot_br.elf`:

- SHA-256: `f91b8590ac51e67333c15eca7877a23f46befd35041da34fc757e5a5fe3a5351`.
- Source: the commit above; project version `v3.0.0-dev-stage6d-console`;
  target ESP32; ESP-IDF v5.5.6.

The CPU0 trace resolves through `run_negotiation()` (line 375), `send_json()`
and `write_bytes()` (line 63), then through console VFS `console_write()`,
UART VFS `uart_write()`, `uart_write_bytes()`/`uart_tx_all()`, and finally
`xQueueSemaphoreTake()`/`xPortEnterCriticalTimeout()`.  Thus the interrupted
operation is emission of the framed `hello_ack`, not parsing or receiving the
nonce.  CPU1 is the ordinary FreeRTOS idle task.

Correction (2026-12-04): the following earlier root-cause conclusion was
overstated. The trace locates the stall in the UART TX mutex queue's internal
spinlock acquisition; it does not establish the spinlock owner, mutex owner,
memory integrity, or why acquisition stalled. CPU1's idle snapshot does not
establish its earlier state. The pinned `uart_tx_chars()` also takes the same
`tx_mux` with `portMAX_DELAY`, so its old deadline cannot bound that call.
Do not implement the proposed replacement or claim a confirmed root cause
without further evidence. The prior interpretation follows for context:

The suspected cause was the Stage 6D replacement of the direct console-UART
write with `write(STDOUT_FILENO, ...)` while the synchronous session has
installed its global log hook.  The management serializer holds its own mutex
and enters the normal console-VFS-to-UART-VFS forwarding stack; UART VFS emits
each byte through the UART driver's non-recursive `tx_mux`.  That driver-mutex
acquisition is unbounded and the trace is at the point at which FreeRTOS tries to
enter the queue critical section when the CPU0 interrupt watchdog fires. The
200 ms board mutex timeout does not bound this lower driver path.

There is no recursive `usb_vprintf()` callback in the captured stack.  While
active that callback formats and queues logs under the separate `s_logs.mux`;
it does not call VFS or the management serializer.  It remains an unsafe
global interception surface that must be covered by regression testing, but it
is not evidence for a recursive log-write cause for this panic.  Nor does the
console VFS forwarding call itself form a recursive stdout loop: it forwards
to its separately opened `/dev/uart/0` descriptor.  The offending lock layer
is the UART driver's `tx_mux`, reached through that VFS serializer stack.

The previously proposed correction for review was local to the Dongle-M management module:
remove the session's `write(STDOUT_FILENO, ...)` VFS serializer path and use
one bounded management TX routine that does not retain the board mutex across
an unbounded UART-driver wait.  Keep the synchronous console-command design,
the existing log queue, and upstream/ESP-IDF sources unchanged.  Do not relax
the interrupt watchdog.  The precise primitive and its error/timeout handling
require review before implementation.

Required regression evidence before another physical candidate includes a
target-side UART/console harness which: (a) drives READY, nonce ACK and framed
hello/replies while asserting no nested management serializer entry; (b)
forces an occupied or stalled UART TX path and proves bounded failure and
cleanup without a watchdog reset; (c) generates logs concurrently with every
management output transition and proves that the hook neither re-enters TX nor
holds its critical section across output; and (d) confirms normal console
commands after CLOSE, timeout and error cleanup.  Hardware retest must then
exercise a full browser negotiation, read-only request, CLOSE and return to
the console.

Separately, browser connection/disconnection has intermittently rebooted the
device, including disconnects before any nonce negotiation.  That observation
has no captured watchdog backtrace and is not attributed to the confirmed
CPU0 `tx_mux` watchdog failure above.  It remains an independent, unresolved
USB host-line/reset investigation (including DTR/RTS behavior) and must be
recorded and tested separately.

### Stage 6D deterministic CLOSE-to-console boundary (2026-12-04; hardware validation pending)

The synchronous-command architecture retains the stock ESP-IDF REPL as the
normal UART0 receiver and makes the management worker the only receiver while
the command is running.  The prior finite residual drain did not define which
owner receives bytes that arrive at the busy-to-idle boundary: it could discard
the first human console input, or a late binary-session byte could reach the
REPL.  A permanent parallel reader or a board-local replacement editor would
expand scope and risk the protected linenoise/history/completion behavior, so
neither is used.

For a normal protocol CLOSE, the worker now sends framed `close_ack`, remains
the receiver, then emits a fresh 64-bit hexadecimal `DMUSB/1 IDLE <token>`
line.  The browser must echo exactly `DMUSB/1 RELEASE <token>` within one
second.  Only after consuming that exact line does the worker emit
`DMUSB/1 CONSOLE` and return to the REPL.  The browser waits for CONSOLE before
sending further console input, and successful release no longer performs a
residual drain that could race those bytes.  Stale, malformed and mismatched
lines remain worker-owned until the bounded lease expires.  The session parser
passes any bytes remaining in the same UART read after CLOSE directly to this
release parser, which is the critical coalesced-read case.  The token is
freshness/correlation only, not an authentication mechanism.

Expiry, malformed traffic, read failure and host loss remain bounded failure
paths.  They retain the existing finite residual discard because no cooperating
host can establish a safe return boundary; the browser does not send console
input until a fresh activation attempt.  This limitation is explicit and must
be exercised during hardware qualification.  Target-side production-source
ASan/UBSan tests cover a coalesced CLOSE/release read, invalid cleanup and log
hook cleanup; browser transport tests cover repeated sessions and matching
release handling.

Local hardware-qualification candidate:

- Firmware-relevant source commit: `50b81f4b2568e34772dd1a8bda5796effab11200`;
  ESP-IDF v5.5.6; incorporated upstream baseline
  `847d04f9211d37f082d660fa1f54944d496fca16`.
- Clean build directory:
  `examples/basic_thread_border_router/build-sonoff-dongle-m-stage6d-release-fence`;
  requested project version `v3.0.0-dev-stage6d-release-fence` (the fixed-size
  ESP-IDF app descriptor displays the truncated `v3.0.0-dev-stage6d-release-fenc`).
- Application SHA-256:
  `6cc3a778d41abd4143d26bf86ee3356edd1e7c83fa83187a3fdf332d5652696f`;
  ELF SHA-256:
  `f0d7d1aec5373aae6ecaca4a8c0381a5a989feb9ea9366d501d286626240f576`.
- Merged image (offset `0x0`):
  `artifacts/stage6d-release-fence/sonoff-dongle-m-otbr-stage6d-release-fence.bin`,
  6,946,816 bytes, SHA-256
  `5154ba0b55370725d8d016abf6859fa7b2a0135cf6a28eff7d94e6863efbb3e6`.

This candidate has software validation only. Normal CLOSE fencing is not the
complete deterministic USB architecture: the subsequent readiness review
identified unresolved busy-to-idle admission and abnormal recovery. Complete
those implementation gaps before full physical normal/fault-hold qualification.
This record authorizes neither flashing, release promotion nor public publication.

---

## Upstream maintenance

Future upstream updates should follow a simple gated process:

1. Fetch current `origin/main` and Espressif upstream; inspect the upstream-only range. Merge on a dedicated upstream-sync branch using the normal merge workflow in `AGENTS.md`; do not rebase published `main`.
2. Review the Dongle-M-specific delta.
3. Build with the ESP-IDF toolchain required by the upstream revision and record its exact version.
4. Generate the merged ESP32 image.
5. Hardware test the generated image.
6. Publish only after hardware validation passes.

A successful compile or CI build is **not** considered hardware validation.

The guiding principle is to keep the Dongle-M patchset small, isolated and maintainable while remaining as close to Espressif upstream as practical.
