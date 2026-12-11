# Changelog

All notable changes to this project are documented here.

The format follows [Keep a Changelog](https://keepachangelog.com/en/1.1.0/),
and this project uses [Semantic Versioning](https://semver.org/).

## [Unreleased]

- Shortened Web Flasher RCP monitoring to five minutes while keeping timeout outcomes unconfirmed and settings gated; format full cached Spinel identities safely and verify requested updates against the firmware-reported embedded identifier, bundle hash and baud.
- Verify the embedded RCP identifier and runtime baud before a transaction can complete, and protect persisted retry history from concurrent management writes and restarts.
- Reject browser-originated cross-origin mutations on Dongle-M management APIs, validate JSON media types, and clear avoidable browser backup crypto byte buffers after use.
- Fix Dongle-M startup rejecting all RCPs before probing by wiring the embedded target identity and baud into production manager initialization; retain compatible radios and preserve exact post-update verification.

### Changed

- Explain legacy USB backup detection timeouts without misidentifying firmware,
  wait for correlated MG24 update completion before reporting installation
  complete, and block disruptive management writes/restarts while radio
  programming or verification is active. Rename the Wi-Fi action to “Save and
  restart” and bring successful restore feedback into view.

- Add explicit Save and restart actions for Device and Wi-Fi settings. Restart
  only when a successful result requires it, then reconnect to the same
  Dongle-M, refresh the settings and verify their readback. Restore now applies
  the same restart workflow, verifies selected sections before completion, and
  keeps raw restart result codes in the technical log.

- Restore selected device, Wi-Fi and Advanced Thread settings while OpenThread
  is still waiting for a backbone, then restart and reconnect before restoring
  a Thread dataset. Keep live OpenThread and dataset operations lock-protected;
  simplify the guided restore to one contextual acknowledgement.

- Make the Web Flasher warning follow Fresh or Upgrade selection, style the
  Wi-Fi SSID field consistently, and select backup sections from non-sensitive
  firmware availability. Restore now reports confirmed outcomes and can guide
  a confirmed two-step restore while a fresh device is being provisioned.
  Targeted physical qualification is required.

### Added

- Integrate the production Web Flasher with USB device management, settings,
  Wi-Fi, Thread dataset, encrypted backup and selective restore. Preserve the
  Fresh and settings-preserving Upgrade images, and expose an explicit
  post-install request for the embedded MG24 updater. Physical Stage 8
  qualification is pending.

### Changed

- Simplify the Web Flasher into Flash / Update and Settings tabs, guide Fresh
  and Upgrade through optional backup, and move backup and restore into
  accessible dialogs. Sensitive fields are masked by default. Stage 8 usability
  requalification is required before physical acceptance.

- Add shared USB management services for hostname and backbone settings,
  Wi-Fi configuration, active Thread datasets, and v1 backup/restore. Backup
  transfers use bounded integrity-checked chunks and a single explicit restore
  commit; encrypted sensitive sections remain browser-side. Stage 7 hardware
  qualification is pending.

- Give the Dongle-M a board-owned UART console reader with bounded command
  queuing, explicit BUSY replies and a fresh challenge before USB management
  activation. Preserve coalesced console input after the normal CLOSE release
  fence and add bounded abnormal-return input quarantine. Physical qualification
  remains pending.

- Make the private USB-management console return deterministic after a normal
  CLOSE: firmware retains UART receive ownership through a fresh release token,
  and the browser waits for its matching console-return marker before resuming
  raw-console monitoring. Hardware qualification remains pending.

- Recover the browser serial reader from bounded non-fatal stream errors and
  require a fresh console prompt after data loss. Hardware retesting is pending.

- Synchronize browser USB management with the console prompt after a session,
  answering fragmented cursor-position queries before reactivation. Physical
  validation of this browser change is pending.

- Strengthen the private fault-hold NVS preflight to validate structured page
  and entry state and recognize independently verified unused namespaces.

- Fail the release build if the generated configuration does not explicitly
  disable private RCP fault injection.

- Initialize normal USB management connections with separately awaited RTS
  false then DTR false calls, following a physically tested non-resetting
  sequence. The integrated browser change still requires hardware retesting.

- Recover browser USB management after a session deadline even if heartbeat
  transmission is suspended; reject stale queued operations and restore raw
  monitoring before a new session. Physical validation is still required.

- Share one browser serial reader between raw monitoring and USB management,
  preserving trailing console output across repeated sessions. Simulated
  regression tests passed; hardware validation remains outstanding.

- Move the USB management session to a dedicated task with bounded
  session buffers, checked UART writes, and HELLO negotiation before session
  establishment. This change still requires target and hardware validation.

### Added

- Private Stage 5 candidate: activate the common embedded-RCP manager at
  startup. It retains working 115200/460800 Spinel RCPs, performs verified
  bounded bundled recovery after exhausted detection, and honours persisted
  `dongle update-rcp` requests through a controlled restart. The application
  embeds the authorised GBL, requires no `rcp_fw`/DMPKG state, reconciles
  interrupted transfers and holds a console-visible fault after three durable
  failed attempts. Full (`0x0`) and Upgrade (`0x20000`) images use the same
  application while preserving protected flash regions. This remains private
  hardware-validation work and is not a release.
- Stage 5 pre-flash review: candidate source `54be719eebe2c7edf14080b1448abfeb945e4097`,
  branch `stage5/embedded-rcp-private`, ESP-IDF v5.5.6, project identity
  `v3.0.0-stage5-private`. The Full/Upgrade artifacts contain identical
  application bytes in both OTA slots and use the public six-partition table
  without `rcp_fw`. Upgrade packaging now rejects the legacy appended `rcp_fw`
  layout. Strict-warning Zig 0.14.1 ASan/UBSan manager harness and targeted
  image-package tests passed. No hardware validation has been performed for
  Stage 5.

- Stage 5 physical qualification passed all 51 applicable functional checks on
  candidate `54be719eebe2c7edf14080b1448abfeb945e4097`. Direct v2.4.1
  upgrades retained configuration, Wi-Fi, Thread dataset and existing RCPs at
  115200 and 460800 baud. Full installations retained compatible RCPs;
  Ethernet, Wi-Fi, Web UI, Home Assistant/Matter and bidirectional TREL passed.
  Explicit bundled replacement, same-version reinstall, Full and Upgrade
  Zigbee-to-Thread conversion, software reboots and cold cycles passed. The
  explicit replacement transferred the GBL in 17.57 s, verified Spinel in
  18.33 s and reached Thread-router operation in 23.88 s. Zigbee conversion
  is a Fresh-installation case because Sonoff Zigbee installation replaces the
  ESP32 image; settings preservation is not applicable. No failures occurred.
  This is private engineering evidence and is not a release authorization.

- Remaining abnormal-recovery qualification is proposed as development-only
  fault injection around the production manager and real NVS adapter: reset
  after durable attempt commit, simulated bootloader/XMODEM transport errors,
  post-transfer verification failure, persistent three-attempt exhaustion and
  explicit recovery. The proposal excludes production builds and deliberately
  avoids interrupting a real MG24 flash write; simulated outcomes do not count
  as evidence of a genuine interrupted transfer.
- Private FI Upgrade candidate `v3.0.0-stage5-fi` was built from source
  `0b7d255f25656ef1aeb4261607f3cc62e60e8dfa` with ESP-IDF v5.5.6. It uses a
  separate fault-state NVS namespace, default-denies real MG24 installation,
  and permits it only after durable transaction-specific `dongle-rcp-fi recover`.
  Artifact SHA-256:
  `e1e6171c74e3d063a5765d0be44e66fd43fc1ca714a7f4a36de8fe7ad74976d5`.
  This private artifact is unflashed and not publishable.
- Stage 5 abnormal-recovery qualification passed all **66 applicable FI checks**
  on candidate `85928575`. It covered durable pre-install and simulated
  post-transfer restarts, simulated transport and verification failures,
  persistent attempts across cold cycles, three-attempt exhaustion, fault LED,
  console access and backbone/OpenThread inhibition. Authorised recovery then
  uploaded the GBL in 16.552 s, released UART at 16.752 s and verified v2.4.4
  at 115200 baud at 17.312 s; the explicit transaction completed with
  attempts=1, error=0 and consumed authorisation. Thread leader, bidirectional
  TREL and zero outbound failures were confirmed. The captured transaction
  immediately before recovery was verification-pending at attempts=2, not
  exhausted; the record does not claim a physical exhausted-to-explicit path.
  Software/cold reboots did not repeat installation. The FI and manager state
  were cleared, and the normal Stage 5 Upgrade restored settings, RCP, Thread,
  WebUI and TREL with FI commands absent.
- Stage 5 closeout remains limited by the absence of a genuine interrupted
  MG24-write experiment and by no physical clear-while-RCP-unavailable FI
  interlock test. The existing RCP-status UART-ownership diagnostic follow-up
  remains retained. Subject to review, accept Stage 5 and locally integrate
  into `development/dongle-m-v3`; do not publish, tag or begin Stage 6.

- Stage 4 v2.4.1-origin upgrade candidate `v3.0.0-dev-v241-safe` passed all
  14 agreed Dongle-M hardware checks, including RCP retention at 115200 and
  460800, live TREL traffic, persistent inactive requests and bounded fault
  handling. This is unreleased development evidence; automatic embedded RCP
  recovery remains inactive.

- Add early Dongle-M console and fault-LED initialization with `dongle
  rcp-status` diagnostics and a persisted `dongle update-rcp` request. The
  embedded-RCP manager remains inactive: the command does not restart or flash
  the MG24, and an RCP fault keeps the USB console available while blocking
  backbone and OpenThread startup. This development work requires controlled
  activation and hardware qualification before use.

- Add a fail-closed Dongle-M effective-SDK-configuration validator and clean
  candidate-build wrapper. They preserve released board features, including
  TREL, settings, console, networking and the board Web-UI gate, from stale
  generated configuration reuse. This remains development work pending
  hardware validation.

- Checkpoint 4 rev3: add an always-enabled, Dongle-M-specific MG24 RCP
  recovery controller. It validates the staged DMPKG1 package and bundled GBL,
  persists package identity and installation state in a board-scoped NVS
  namespace, records the attempt before Gecko/XMODEM entry, verifies the exact
  target Spinel identity at 460800 baud, and stops after three attempts per
  package/recovery episode. Rev3 recovery and compatible-RCP retention were
  hardware validated in the recorded acceptance stages; it remains unreleased.
- Add optional `+RCP` authorization for eligible older stock
  `SL-OPENTHREAD/2.4.4` firmware. Standard packages recover an unavailable or
  incompatible RCP but retain a working compatible RCP; `+RCP` packages may
  upgrade only the known older stock identity and never downgrade newer or
  unknown custom firmware.
- Keep the four DMPKG1 package variants, including both `+RCP` packages,
  populated with the bundled MG24 payload. The payload is staged in `rcp_fw`;
  it is not added to the merged ESP32 flash-at-0 image.
- Add an uninvoked, Dongle-M-specific MG24 Gecko Bootloader XMODEM-CRC
  transfer backend. It streams and verifies staged SPIFFS metadata and GBL
  SHA-256 before taking UART1, and verifies Spinel at 460800 baud after a
  transfer. The production controller now invokes this validated backend only
  after its persistent recovery state is committed.
- Add an inactive, Sonoff-specific MG24 Gecko Bootloader control interface.
  It owns UART1 only for an explicit session, sends the documented carriage
  return, verifies the complete `BL >` menu prompt, then releases UART1 and
  returns GPIO12 to a pulled-down input. It does not transfer firmware, alter
  normal Spinel startup, or run automatically.
- Add DMPKG1 Web Flasher integration: schema and per-segment
  SHA-256 validation before any erase/write, explicit ESP32 flash offsets, and
  normal or `+RCP` package selection through one MG24 checkbox. The browser
  only stages bundled MG24 data in ESP32 `rcp_fw` storage; it never contacts or
  flashes the MG24.
- Extend tagged-release packaging to publish the four checksum-pinned DMPKG1
  variants and their checksums when the required MG24 source metadata is
  configured. Legacy v2.3.0 raw `.bin` files remain supported by the flasher.

### Validation

- Added browser-package tests with synthetic MG24 storage fixtures, plus
  DMPKG1 builder validation. Checkpoint 4 rev3 hardware testing passed 28 of
  34 acceptance checks: automatic Zigbee-to-Thread recovery (13/13), already
  upgraded RCP handling (3/3), stock 115200 RCP retention (6/6), and normal
  border-router operation (6/7). Controlled interrupted-installation and
  persistent-retry fault handling remain deferred and are not release-validated.
- Checkpoint 3B engineering baseline: a production candidate using MG24
  OpenThread 2.4.5 at 460800 baud passed 22/22 acceptance tests; the original
  Sonoff MG24 OpenThread 2.4.4 at 115200 baud passed 16/16 regression tests.
  An explicitly enabled diagnostic migration from the stock 115200-baud RCP
  to the embedded 460800-baud RCP passed 16/16 post-migration regression tests
  and did not repeat after reboot. This is hardware-validation evidence for a
  local engineering baseline, not a released automatic-update policy.
- The diagnostic migration remains deliberately forced and development-only;
  Checkpoint 4's automatic recovery is a separate bounded policy. Native C
  protocol-harness execution, JavaScript regression execution, new Matter
  commissioning, controlled failure recovery, and soak/release regression
  testing remain outstanding.
- With Zigbee firmware on the MG24, the red RCP-fault indication can leave a
  running ESP32 temporarily unflashable until a full power cycle and immediate
  programming-mode entry. This is a release blocker; the root cause is not
  yet verified. The browser flasher must also reject an invalid flash ID before
  any erase operation.

### Fixed

- Checkpoint 4 rev3 corrects recovery-controller stack corruption found in
  rev2 by moving metadata and GBL-hash buffers to checked heap allocations,
  preventing inlining into the startup path, and adding stack/heap diagnostics.
- Checkpoint 4 rev2 corrects the staged GBL integrity check to hash and count
  the complete file, including the Gecko header.

## [2.4.1] - 2026-12-01

### Fixed

- The backup dialog detects devices without Wi-Fi credentials or an active dataset:
  the backup dialog now unchecks and disables unavailable sections, and the error names any
  section that is still unavailable.
- Saving an invalid hostname or network mode on the Settings page now explains why it was
  rejected instead of only reporting "Settings: Invalid".

## [2.4.0] - 2026-12-01

### Added

- Added the read-only **Network Interfaces** section at the bottom of the Radio page. It shows
  interface names, IPv4 addresses, and all assigned IPv6 addresses, including link-local and ULA
  addresses, from `GET /br/netif` on page load and the existing manual Refresh action. Resolves
  [Issue #9](https://github.com/Scoobler/esp-thread-br-sonoff-donglem/issues/9).
- Added persistent Dongle-M device and advanced Thread settings, a Settings page, Radio
  diagnostics, encrypted browser-local backup/restore, and runtime TREL configuration through
  the integrated [PR #31](https://github.com/Scoobler/esp-thread-br-sonoff-donglem/pull/31).

### Changed

- Kept [Issue #30](https://github.com/Scoobler/esp-thread-br-sonoff-donglem/issues/30) open for
  the remaining USB Web Flasher backup/restore workflow planned for v3.

### Fixed

- Use Newlib Nano-safe network-interface labels and take the lwIP interface snapshot in the TCP/IP
  context, without holding a network lock while sending the HTTP response.
- Network-interface diagnostics use a safe TCP/IP-context snapshot and Nano-safe labels.

### Validation

- Final hardware smoke testing passed 7/7 checks; interface labels were correct and TREL operated
  bidirectionally. Validation covered fresh installation, backup restoration, both supported RCP
  baud rates, new Matter commissioning, multi-router TREL traffic, and a completed overnight soak.
- Independent JavaScript execution passed 11/11 tests; Python backup-contract and upgrade-image
  regressions passed 22/22.

Contributors: Igor Sweet and @mRgAmEwAtCh. The five original PR #31 commits and their authorship
are retained in the release history.

## [2.3.1] - 2026-11-30

### Added

- **Dongle-M device settings:** a `dongle` console command sets the network
  mode (`auto`, `ethernet`, `wifi`) and the hostname. Ethernet-only never
  starts Wi-Fi or the provisioning SoftAP; Wi-Fi-only skips Ethernet. A set
  hostname is used for mDNS and as DHCP hostname. Settings are stored in NVS
  and survive the Upgrade image; Kconfig provides the defaults. Proposed in
  [#27](https://github.com/Scoobler/esp-thread-br-sonoff-donglem/issues/27),
  implemented by Igor Sweet in
  [PR #28](https://github.com/Scoobler/esp-thread-br-sonoff-donglem/pull/28).
- `dongle netmode --default` removes only the saved network-mode override so
  the compiled default applies on reboot. It preserves all other NVS state.
- Ethernet-only mode fast-flashes blue while Ethernet link or IPv4 is absent,
  and returns to the normal Ethernet indication when connectivity returns.

### Fixed

- Report an immediate mDNS hostname-application failure separately from
  successful hostname storage on the serial console.


## [2.3.0] - 2026-11-25

### Added

- GitHub Pages USB flasher candidate with **Fresh installation** (full ESP32
  erase and merged image at `0x0`) and **Upgrade** (application slots and
  Web UI at `0x20000`, preserving NVS and the Thread dataset on the
  validated partition layout). Upgrade is restricted to existing Scoobler
  OpenThread Border Router installations.
- CI-generated full and upgrade images with SHA-256 checksums, an upgrade
  partition-layout safety check and a tagged-release GitHub Pages deployment.

### Documentation

- Make the project's browser flasher the recommended user installation path
  after release. Keep the official Sonoff flasher for MG24 prerequisites and
  ESP32 recovery, and document manual USB flashing for both modes.

### Validation (2026-11-25)

- **HARDWARE PASS** reported for browser full erase/flash with automatic
  reset and first-time Wi-Fi/Thread setup; settings-preserving browser upgrade
  with reboot, Wi-Fi reconnection and saved Thread dataset verified.
- Manual USB upgrade passed on Wi-Fi and Ethernet units; dataset persisted,
  and saved Wi-Fi credentials supported Ethernet-to-Wi-Fi fallback.
- Fixed browser chip-name detection for classic ESP32 revision 3 and used
  an explicit DTR/RTS reset pulse after flashing.
- **Legacy migration PASS:** stock Sonoff ESP32 firmware used to install MG24
  RCP v2.4.4 at 115200 baud, then our v2.0.1 installed and configured with
  Wi-Fi and the existing Thread dataset. Browser Upgrade to the current
  candidate rebooted, rejoined Wi-Fi and preserved the exact Thread dataset.
- Live GitHub Pages deployment and hosted checksum validation remain to be
  checked; no published release yet.

## [2.2.0] - 2026-11-25

### Added

- Sonoff Dongle-M startup now read-only probes the MG24 Spinel RCP at 115200
  baud (Sonoff RCP v2.4.4) and then 460800 baud (v2.4.5), allowing one ESP32
  image to use either version. The probe validates HDLC FCS, Spinel response
  transaction/property/protocol compatibility and the non-empty NCP version
  before OpenThread starts. It allows one delayed retry for slow RCP startup,
  but never resets, configures or flashes the MG24.

### Changed

- A missing or incompatible MG24 now produces a clear diagnostic and leaves
  OpenThread stopped, rather than entering a reboot loop. After both bounded
  detection cycles fail, the Dongle-M RGB LED flashes pure red at 500 ms on /
  500 ms off until power-off or reset.

### Validation

- **HARDWARE PASS** reported on 2026-11-25, using the ESP-IDF v5.5.6
  firmware from source `36ccfc50feda1ffb12ec41cd707825c8e3b3e1bb`,
  [CI run #48](https://github.com/Scoobler/esp-thread-br-sonoff-donglem/actions/runs/45499255468),
  merged image SHA-256 `c03eb7b879704f0bd1f82fa01028576cfaf8753a75f8f7744295bbf4ee5b33f3`.
- Hardware checked: both 115200/460800 Spinel detection, recovery from
  re-flashing MG24, incompatible Zigbee firmware rejection, bounded retry
  and flashing-red fault LED, overnight Thread operation, and Ethernet
  failover/failback. Documentation changes after the tested commit do not
  modify firmware source.
- One 460800-baud RCP radio TX timeout at about 11 h 47 min was recovered
  by OpenThread on the first recovery attempt, with no observed impact;
  cause undetermined. Monitor recurrence separately.

## [2.1.0] - 2026-11-24

### Changed

- Incorporated 13 Espressif `esp-thread-br` upstream commits, from
  `29a2345e3f0c61bba9307f3daea5ed0c94388ed3` through
  `847d04f9211d37f082d660fa1f54944d496fca16`: ot-br-posix 0.6.0-aligned
  Thread REST API v2, refreshed Web UI and OpenAPI schema, REST-init deadlock
  correction, and Web UI display fixes.
- Updated the Dongle-M build toolchain to ESP-IDF v5.5.6. The 16 MB Sonoff
  board profile remains unchanged despite the upstream 4 MB example profile.
- Added a Sonoff-only Web UI startup gate that waits for
  `OPENTHREAD_EVENT_START` before registering the upstream Web/REST server
  and replaying the selected-backbone IP event. This fixes the startup
  crash found during validation, without changing upstream application or
  component source.
- Preserved Ethernet-first selection, Wi-Fi provisioning/fallback, IPv6
  multicast handling, fixed 115200-baud MG24 RCP, LED status and release
  tooling. Only the two approved GitHub Actions workflows are present.

### Validation

- **HARDWARE PASS** recorded on 2026-11-24 for source commit
  `c644ecde32650ad4e7bfd429bee3f3c5d256b72e`.
- [CI run #39](https://github.com/Scoobler/esp-thread-br-sonoff-donglem/actions/runs/45419406778)
  passed on ESP-IDF v5.5.6. Tested CI merged firmware SHA-256:
  `4f130a7253506dce571cb1f58d3d5794002f121dc0dc062c0586028945d7cfee`.
- Physical tests passed on fresh-flashed Wi-Fi and Ethernet Dongle-M hardware:
  stable boot, Wi-Fi setup, Ethernet failover/recovery, Web UI/REST, MG24
  RCP, Thread/dataset, Home Assistant and LEDs. Observed on-mesh, local
  OMR and on-link prefixes remained stable across reported reboots.
- Tagged release binaries are rebuilt by CI; their SHA-256 may differ from
  the hardware-tested CI image. Issues #9, #10 and #15 remain open and
  outside the scope of this release.

## [2.0.2] - 2026-11-24

### Added

- Contributor workflow guidance for origin synchronization, upstream-sync
  branches, Draft PRs, hardware validation, and release promotion.
- Pull-request firmware builds targeting `main`, including builds for Draft
  PRs, with read-only repository permissions.

### Fixed

- **Dongle-M network startup:** a present Ethernet link no longer falls back
  to Wi-Fi or SoftAP provisioning when the DHCP lease takes a few seconds
  longer, for example behind STP or 802.1X/MAB with dynamic VLANs. Networks
  that deliver the lease late are remembered and get a 30 s DHCP wait after
  the normal 15 s link-up DHCP wait,
  provisioning ends when Ethernet becomes ready, and repeated Ethernet
  recovery reboots back off to Wi-Fi. This incorporates [Igor Sweet's
  original PR #8](https://github.com/Scoobler/esp-thread-br-sonoff-donglem/pull/8)
  for [#5](https://github.com/Scoobler/esp-thread-br-sonoff-donglem/issues/5),
  with the DHCP wait increased from 10 s to 15 s after link-up.
- **Dongle-M Ethernet readiness:** clear stale readiness after IPv4 or link
  loss so fallback/provisioning cannot select an unavailable Ethernet
  backbone.
- **Dongle-M board profile:** correct MG24 metadata to reset GPIO15 and
  bootloader-selection GPIO12; normal firmware operation still does not drive
  either control pin or update MG24 firmware.
- **Dongle-M Ethernet multicast:** retain Igor Sweet's earlier [PR #4
  fix](https://github.com/Scoobler/esp-thread-br-sonoff-donglem/pull/4) for
  IPv6 multicast reception on the Ethernet backbone.

### Validation

- Hardware validation passed on Ethernet and Wi-Fi Dongle-M units for tests
  1–5, 7 and 8, including the complete 30-minute Ethernet-recovery cooldown
  and its expiry. The remembered slow-DHCP/NVS behaviour remains untested.
- Validated source: `178975dbf68cbf16631f3f942d6ebdec5f94dd8a`; ESP-IDF
  v5.5.4. Tested firmware checksums: local `020bd736…`; CI `c0e96a58…`.
  These are records of the tested images, not a claim of binary
  reproducibility.

## [2.0.1] - Unreleased

### Added

- README guidance for backing up and restoring the Active Operational Dataset
  before and after firmware upgrades.

### Changed

- Prepared an Espressif upstream refresh consisting of 10 commits from
  `0bad9f1f69cebe2e2ab768bbc6f71769a3661e33` through
  `29a2345e3f0c61bba9307f3daea5ed0c94388ed3`. The refresh updates Wi-Fi MAC
  handling, RCP-update configuration and component metadata, upstream
  documentation, and CI.
- The candidate uses the supported ESP-IDF v5.5.4 build environment. Espressif upstream uses an internal v6.2 image for some CI jobs, but v6.2 is not a project requirement.
- Candidate firmware source: `6b103b6e61ced92d0bb8a4bc77512b94a6dfdd15`; the later candidate-build and README commits do not change firmware-relevant files. The merged ESP32 image SHA-256 is `b6e9bc83e6ae6dfcfec31d28f617ae1360f98be38a6f5653d0389cadef59783f`.
- CI run [#22](https://github.com/Scoobler/esp-thread-br-sonoff-donglem/actions/runs/39788560926) built the PR merge ref `ca19c2b1501c6c424ea1805a95c74181eae2e900` from branch head `f7b657f965ccc9ff905bd8d249e122c298724672`.

### Fixed

- **Dongle-M Ethernet:** receive all multicast traffic on the Ethernet
  backbone, preserving IPv6 multicast traffic needed by Border Router
  operation with ESP-IDF v5.5.4. Implemented by [Igor Sweet in PR #4](https://github.com/Scoobler/esp-thread-br-sonoff-donglem/pull/4)
  ([commit `3cd969c`](https://github.com/Scoobler/esp-thread-br-sonoff-donglem/commit/3cd969cc2c122284312af0c5faf78e53cf9bf024)).

### Validation

- Physically validated on Sonoff Dongle-M hardware: boot, MG24 RCP
  communication, Thread operation, Web UI, Ethernet, Wi-Fi
  provisioning/fallback, Home Assistant operation, and LED indications.
- Firmware and Thread/Wi-Fi credentials are not guaranteed to survive every
  upgrade. Keep a dataset backup and follow the README restoration procedure.

## [2.0.0] - 2026-09-11

- First public release of the current Sonoff Dongle-M OTBR firmware and
  GitHub Actions release-image workflow.
