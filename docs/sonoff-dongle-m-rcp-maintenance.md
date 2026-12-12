# Sonoff Dongle-M embedded RCP maintenance

This is the board-specific developer procedure for the embedded EFR32MG24
Thread RCP used by the Sonoff Dongle-M. The owner has accepted SONOFF’s written permission to embed the identified GBL in v3.0.0. Keep the standalone build input private. See the [provenance record](ci/sonoff-mg24-2.4.4.json) and [CI operating procedure](ci/dongle-m-releases.md).

## Current metadata layout

The current tree does not have one authoritative metadata definition. The
compiled bundle descriptor is
`examples/basic_thread_border_router/main/dongle_m_embedded_rcp.c`; the binary
itself is supplied privately as
`.local/firmware/donglem_mg24_openthread_stable_2.4.4_115200.gbl`. Its compiled
descriptor contains the byte length, SHA-256, exact Spinel identifier, runtime
baud, and bootloader baud. Production startup consumes its identifier, runtime
baud, and hash. The current values are checked or repeated elsewhere:

| Value | Current source and consumers | Replacement maintenance |
| --- | --- | --- |
| Hardware target | Dongle-M board profile in `sdkconfig.defaults.sonoff_dongle_m`; EFR32MG24 named in bundle path and board documentation | Keep the Sonoff Dongle-M/EFR32MG24 target explicit; a different radio or transport needs code and hardware review |
| Human version (`2.4.4`) | Not in the compiled bundle descriptor. Repeated in `dongle_m_rcp_update.c`, `dongle_m_rcp_recovery.c`, CI and package metadata arguments | Update each checked value and generated package metadata; do not use this label as exact identity |
| Exact Spinel identifier | `dongle_m_embedded_rcp.c`; consumed by `dongle_m_rcp_startup.c`, manager verification and USB status | Update the descriptor and verify actual post-install `NCP_VERSION` on hardware |
| Runtime baud (`115200`) | Bundle descriptor; board sdkconfig/Kconfig default; recovery/update checks and packaging defaults | Update descriptor and all enforced runtime settings; retain 460800 as a supported detected compatibility rate where appropriate |
| Bootloader baud (`115200`) | Descriptor has a field, but the bootloader transport currently uses its own constant in `dongle_m_rcp_bootloader.c` | Update both until consumers derive from the descriptor; confirm bootloader protocol compatibility |
| GBL length (`120264`), SHA-256 and bundle ID | Length/SHA in `dongle_m_embedded_rcp.c`; CMake and CI independently pin length/SHA; manager transaction ID is the GBL SHA-256 | Replace the GBL and update all independent build checks. Keep runtime digest verification independent |
| GBL header | Independent format checks in `dongle_m_embedded_rcp.c`, release verifier, and updater/recovery code | Change only if the actual GBL format changes; this is an integrity/type check, not version metadata |
| Provenance and redistribution | Build workflow requires private approval inputs; the content-addressed source reference and notice are under `docs/ci/` | Confirm immutable origin, exact source hash, permissions, attribution, and any conditions before distribution |

The production Web Flasher's corrected readiness path reads the exact target
identifier, target baud, and target hash from the installed firmware's USB
status, then verifies cached and transaction-observed Spinel identity. It must
not assume that the newest release's embedded RCP matches historical releases
or custom compatible firmware. `site/flasher/flasher-ui-state.mjs` retains an
older hard-coded 2.4.4/115200 helper used only by its tests today; do not wire
that helper into production readiness. The browser's 115200 ESP32 serial
programming speed is a separate transport setting.

Several `dongle_m_rcp_update.c` and `dongle_m_rcp_recovery.c` constants and
DMPKG packaging fields belong to the older staged-image compatibility path.
They are intentional independent constraints while that path remains in the
tree; they are not proof that the embedded bundle metadata is single-source.
Fixed values in regression fixtures are also deliberate test expectations.
Package hashes, embedded runtime hashing, and source validation are independent
integrity checks and must remain independent after any refactor.

## Current replacement procedure

Until the metadata refactor is approved and implemented, a replacement requires
coordinated edits. Replacing only the GBL and changing one C definition is
insufficient.

1. Obtain an immutable, documented GBL source and confirm the exact target
   hardware, human release version, full Spinel identifier, runtime baud,
   bootloader baud, redistribution permission, required attribution, and any
   licence conditions. Record the evidence privately. Do not add the binary to
   Git.
2. Place the approved file at
   `.local/firmware/donglem_mg24_openthread_stable_<version>_<runtime-baud>.gbl`.
   Compute its byte length and SHA-256. Verify its Gecko bootloader header and
   compare the results to the provenance record.
3. Update the source path in
   `examples/basic_thread_border_router/main/CMakeLists.txt` and the compiled
   bundle fields in `examples/basic_thread_border_router/main/dongle_m_embedded_rcp.c`.
   Update the independent expected length/hash arguments in that CMake file and
   `.github/workflows/build_dongle_m.yml`; update CI version/hash checks and
   source filename if applicable.
4. Review and update all applicable consumers: `dongle_m_rcp_bootloader.c`,
   `dongle_m_rcp_update.c`, `dongle_m_rcp_recovery.c`,
   `sdkconfig.defaults.sonoff_dongle_m`, `Kconfig.projbuild`,
   `tools/release/create_firmware_packages.py`, release package invocation and
   manifest checks. Do not change general 460800 detection, ESP32 USB baud,
   or unrelated historic compatibility values merely because they resemble
   an RCP baud.
5. Update only test fixtures that represent the embedded target. Keep negative
   and compatibility fixtures intact. Add validation proving CMake, firmware
   metadata, generated manifests and browser status agree, while the linked
   bytes still pass independent length/header/SHA checks.
6. Build from a fresh directory with the documented Dongle-M build wrapper,
   validate effective TREL and production diagnostics, and generate Full and
   Upgrade images with the existing release tools. Confirm the GBL remains an
   application-embedded payload and is not a standalone MG24 flash segment.
   Verify offsets, hashes, manifest entries and matched browser packaging.
7. Run focused host and browser regression suites, then perform targeted
   physical qualification for first-baud detection, exact identity at the
   declared runtime rate, compatible-RCP retention, automatic recovery and
   explicit update if those paths are affected. A transport or boot protocol
   change requires a separate implementation review and physical plan; metadata
   edits alone cannot establish support.

## Required architecture improvement

Permanent requirement: embedded RCP firmware metadata has one authoritative
source. Production consumers derive version, identity, baud and integrity
information from that source or appropriately generated representations.
Replacing an approved embedded RCP must not require discovering and manually
updating duplicated version-specific constants across unrelated production
code. Preserve independent integrity and provenance validation. The browser
must derive the installed target from device status and must not assume it
matches the newest release, historical releases or custom compatible firmware.

Before a future replacement is treated as maintainable, engineering should
approve a production refactor that defines embedded RCP metadata once and
generates or consumes it in startup, the manager, status serialization,
bootloader setup, package tooling, release validation, CI, and browser package
generation. Keep independent artifact hash checks and provenance/permission
gates. This audit identified the need; it did not implement production changes.

The exact command forms are:

```sh
python3 tools/release/verify_dongle_m_rcp_firmware.py \
  --firmware .local/firmware/donglem_mg24_openthread_stable_<version>_<baud>.gbl \
  --expected-size <bytes> --expected-sha256 <sha256>
python3 tools/release/build_dongle_m.py \
  --build-dir examples/basic_thread_border_router/build-sonoff-dongle-m-<candidate> \
  --project-ver <project-version>
python3 tools/release/merge_dongle_m_image.py \
  --output artifacts/<candidate>/sonoff-dongle-m-full.bin \
  examples/basic_thread_border_router/build-sonoff-dongle-m-<candidate>
python3 tools/release/create_upgrade_image.py \
  --output artifacts/<candidate>/sonoff-dongle-m-upgrade.bin \
  examples/basic_thread_border_router/build-sonoff-dongle-m-<candidate>
```

Replace each angle-bracket value with the reviewed candidate values. Do not
reuse an effective SDK configuration. The current build workflow is
`.github/workflows/build_dongle_m.yml`; it validates `MG24_REDISTRIBUTION_APPROVED`,
`MG24_FIRMWARE_SHA256`, `MG24_FIRMWARE_VERSION`, and the
release source-reference and attribution inputs `MG24_SOURCE_REFERENCE` and
`MG24_ATTRIBUTION`. Changing the image requires deliberate updates to that
release tooling's fixed version/hash/size checks and retained filename; these checks remain
separate from the runtime SHA-256 check.

If the retained DMPKG compatibility packages are also regenerated, use
`tools/release/create_firmware_packages.py <build-dir> --mg24-image <gbl> --mg24-version <version> --mg24-baud <runtime-baud> --variants full upgrade` and run its package verification. Those package arguments are currently another metadata input, not the authoritative embedded bundle definition. Do not use DMPKG packaging as a replacement for the standard Full/Upgrade image tools above.

## Accepted v3.0.0 engineering exception

For the qualified v3.0.0 implementation, the project owner accepted the
existing embedded-RCP metadata architecture and its completed maintainability
audit. The single-source metadata refactor is deferred until a future embedded
RCP replacement. This exception applies to the exact qualified v3.0.0 target;
it does not remove the permanent requirement above. A future replacement still
requires one authoritative metadata source, independent integrity and
provenance validation, and the full review and qualification described here.

The project owner also accepted the existing transaction-management
architecture: the bundle hash remains the transaction identity, with no new
operation nonce or protocol redesign required for v3.0.0. The physical
qualification campaign is accepted as complete on its recorded evidence; no
additional destructive testing is required for that implementation.
