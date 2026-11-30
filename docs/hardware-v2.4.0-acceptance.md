# v2.4.0 RC3 candidate hardware acceptance

This is the hardware-validation matrix for the local v2.4.0 candidate. It is
not a release approval record. Promotion remains blocked until the user
explicitly reports `HARDWARE PASS`.

## Candidate

- Project source: `ba31a33ee72bca067c84063e2fe9e055d68678de` (v2.4.0 RC3
  firmware-relevant candidate source)
- Upstream baseline: `847d04f9211d37f082d660fa1f54944d496fca16`
- ESP-IDF: v5.5.6
- Fresh image: `sonoff-dongle-m-otbr-v2.4.0-rc3.bin`, flash at `0x0`,
  6,946,816 bytes, SHA-256 `13f3c41c8f33bbb51c49b696e6677700f627ab2d1d6dad0f8aef6d6e4d7a6030`
- Upgrade image: `sonoff-dongle-m-otbr-v2.4.0-rc3-upgrade.bin`, flash at
  `0x20000` only, 6,815,744 bytes, SHA-256
  `024f08d8a2947570af005b10ad43af0a09f16aa133fbcddbfc1f3d0c3cc3442d`
- Portable JavaScript test ZIP: `dongle-m-backup-js-tests.zip`, 79,919 bytes,
  SHA-256 `d13b4e970fbed73c3ab138963dddc15d9138bb02795525a258982952e33a97df`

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
| Backup/restore corrections | Ordinary export contains no sensitive placeholders; selected sections alone are fetched; Web UI uses custom dialogs, masked passwords, explicit plaintext acknowledgement and clear unavailable-section messages. |
| Validation and rollback | Malformed/unsupported/unknown inputs are rejected before mutation; failed settings, device, Wi-Fi and dataset writes attempt rollback and report partial failure. |
| Persistence and soak | Reboot/power-cycle persistence, partition/connectivity behavior, and a longer multi-border-router soak remain stable. |

## Rollback

Before testing, retain the previously validated release image and its
checksum. If the candidate fails, restore that image and record the exact
scenario, serial output, network state, and candidate checksum. Do not merge,
tag, or publish a failed candidate.

For every dataset/TREL check, capture before/after peer information, link
quality, relevant counters, Thread partition IDs, and Matter device
availability. Record fresh-install and upgrade observations separately.

