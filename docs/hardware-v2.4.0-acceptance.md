# v2.4.0 candidate hardware acceptance

This is the hardware-validation matrix for the local v2.4.0 candidate. It is
not a release approval record. Promotion remains blocked until the user
explicitly reports `HARDWARE PASS`.

## Candidate

- Project source: record the final local candidate commit after source changes
  are committed.
- Upstream baseline: `847d04f9211d37f082d660fa1f54944d496fca16`
- ESP-IDF: v5.5.6
- Image: `sonoff-dongle-m-otbr-v2.4.0-rc1.bin`
- Flash offset: `0x0`
- Image SHA-256: record from the generated artifact before testing.

## Matrix

| Area | Acceptance evidence |
| --- | --- |
| Boot and recovery | Cold boot, reboot, power interruption, and OTA-style boot selection complete without a boot loop. |
| MG24 RCP | RCP connects, Spinel remains stable, and the radio reports normal diagnostics. |
| Thread network | A new dataset can form/attach; an existing dataset restores after reboot; child/router operation remains usable. |
| Web UI | Settings, Radio, and existing upstream pages load; navigation remains usable after an app-only upgrade. |
| Ethernet | Wired connectivity obtains the expected address and remains usable through link recovery. |
| Wi-Fi provisioning/fallback | Existing provisioning and fallback behavior works where applicable; no credentials are exposed by ordinary backup download. |
| Home Assistant | The border-router integration can discover/use the device and remains usable during normal network operation. |
| LED indications | Boot, network, Thread, and error indications match the documented expected states. |
| Settings persistence | Generic serial `get`, `set`, and `reset` work for supported keys; reboot preserves supported persistent settings. |
| Backup/restore | Settings-only backup restores settings; encrypted dataset backup decrypts and restores; legacy `esp-br-backup` import remains accepted; excluded TX power/CCA values are ignored. |

## Rollback

Before testing, retain the previously validated release image and its
checksum. If the candidate fails, restore that image and record the exact
scenario, serial output, network state, and candidate checksum. Do not merge,
tag, or publish a failed candidate.

