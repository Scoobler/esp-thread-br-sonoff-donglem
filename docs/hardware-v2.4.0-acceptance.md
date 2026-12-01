# v2.4.0 release acceptance

Hardware validation is complete. Promotion remains subject to explicit release authorization.

## Release source and pre-tag package verification

- Firmware-relevant source: `9151d3e6ee39fb7fdfdf4ee8532edcf171cf145d`
- Upstream baseline: `847d04f9211d37f082d660fa1f54944d496fca16`
- ESP-IDF: v5.5.6
- Pre-tag Fresh image: `sonoff-dongle-m-otbr-v2.4.0-network-diagnostics.bin`, flash at `0x0`,
  6,946,816 bytes, SHA-256 `0c7077ea5bb6035977e3e9bfb83ec16bda5e7cf0f303b04d309dc02598a51d46`
- Pre-tag Upgrade image: `sonoff-dongle-m-otbr-v2.4.0-network-diagnostics-upgrade.bin`, flash at
  `0x20000` only, 6,815,744 bytes, SHA-256
  `c0d4b326e03914189945d98c4c90d9f985003095c70fc8e46f80c803aba73a65`
- Portable JavaScript test ZIP: `dongle-m-backup-js-tests.zip`, 81,363 bytes,
  SHA-256 `dfc886ae08b331e86f42e6c2f13b1db8b1e66f3fd13c6d855a3c06687a1eb257`
- The local pre-tag build reported `v2.3.1-32-ge23da8f`. The release workflow checks out the
  exact `v2.4.0` tag, so ESP-IDF's standard `git describe` version is `v2.4.0`. The tagged CI
  build produces the authoritative release checksums.

## Matrix

| Area | Acceptance evidence |
| --- | --- |
| Fresh installation | Flash the merged image at `0x0` after a deliberate erase; provision the network and create/restore a Thread dataset without relying on old NVS. |
| Upgrade from v2.3.1 | Write only the settings-preserving Upgrade image at `0x20000` without erase; verify old backbone mode, hostname, Wi-Fi credentials, dataset, and Web UI access remain available. Never use the Fresh image for this check. |
| Boot and recovery | Cold boot, reboot, power interruption, and OTA-style boot selection complete without a boot loop. |
| MG24 RCP | Stock RCP at 115200 connects; supported newer RCP at 460800 connects; Spinel remains stable and radio diagnostics are normal. |
| Thread network | A new dataset can form/attach; an existing dataset restores after reboot; child/router operation remains usable. |
| Web UI | Settings, Radio, and existing upstream pages load; navigation remains usable after an app-only upgrade. |
| Backbone modes | Auto, Ethernet-only, and Wi-Fi-only operation select the expected interface; Ethernet fault LED behavior remains correct. |
| Ethernet | Wired connectivity obtains the expected address and remains usable through link recovery and the existing fallback policy. |
| Wi-Fi provisioning/fallback | Existing provisioning and fallback behavior works where applicable; no credentials are exposed by ordinary backup download. |
| Home Assistant | The border-router integration can discover/use the device and remains usable during normal network operation. |
| LED indications | Boot, network, Thread, and error indications match the documented expected states. |
| Serial recovery | With the network disconnected, existing `dongle` commands and generic setting discovery/update/reset remain usable; invalid input leaves configuration unchanged. |
| Serial device settings | `dongle get/set/reset device.netmode` and `device.hostname` work without network service; invalid values do not mutate NVS; restart-required status is clear. |
| Serial Wi-Fi and dataset | `dongle wifi show` does not print credentials; explicit set/clear works; `dongle dataset show` is metadata-only and `show-sensitive` is opt-in; valid/invalid TLVs behave correctly. |
| Settings persistence | Generic serial `get`, `set`, and `reset` plus Web UI changes/resets work for supported keys; reboot preserves supported persistent settings. |
| TREL and diagnostics | TREL enabled and disabled states work; Radio diagnostics/counters update and reset; TX power/CCA remain read-only. |
| Multiple border routers | Two Dongle-M devices on one Thread network share the expected partition; TREL peer discovery and traffic work. |
| Matter operation | Existing Matter devices remain usable and a new Matter device can be commissioned. |
| Backup/restore | Settings-only, Wi-Fi-only, dataset-only and complete exports restore selectively; encrypted and plaintext flows work; legacy/incomplete imports, cross-device restore, wrong passwords, corrupted files, and excluded TX power/CCA are handled safely. |
| Prior validation | Fresh install, backup restoration, both supported RCP baud rates, new Matter commissioning, multi-router TREL traffic, and overnight stability passed. Dataset Copy was removed; Network Interfaces use Nano-safe labels and TCP/IP-context enumeration. |
| Final smoke | 7/7 checks passed, including correct interface labels and bidirectional TREL operation. |
| Backup/restore corrections | Ordinary export contains no sensitive placeholders; selected sections alone are fetched; Web UI uses custom dialogs, masked passwords, explicit plaintext acknowledgement and clear unavailable-section messages. |
| Validation and rollback | Malformed/unsupported/unknown inputs are rejected before mutation; failed settings, device, Wi-Fi and dataset writes attempt rollback and report partial failure. |
| Persistence and soak | Reboot/power-cycle persistence, partition/connectivity behavior, and a longer multi-border-router soak remain stable. |

## Software validation

- ESP-IDF v5.5.6 build completed successfully; the synchronized `/br/netif` endpoint, Radio page, and Settings page linked successfully.
- Python backup-contract and upgrade-image regressions: 22 passed.
- Independent Node.js execution of the portable JavaScript ZIP passed all 11 tests without harness modifications.
- Final hardware smoke testing passed 7/7 checks. No remote promotion has been performed.

## Rollback

Retain the previously validated release image and its checksum for rollback.
If a production issue is found, restore it and record the exact scenario,
serial output, network state, and release checksum.

For every dataset/TREL check, capture before/after peer information, link
quality, relevant counters, Thread partition IDs, and Matter device
availability. Record fresh-install and upgrade observations separately.

