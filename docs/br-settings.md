# Border router settings, status and backup/restore

The `esp_br_settings` component (`CONFIG_ESP_BR_SETTINGS`, enabled in the Dongle-M
build) adds persistent settings, a radio/link status view and a JSON backup/restore
to the border router web server. It registers its routes through
`esp_br_web_register_extension()`, ahead of the static-file catch-all, and serves two
embedded pages: `/settings.html` and `/radio.html`.

Like the rest of the Web UI, these endpoints have no authentication. Sensitive dataset export is
opt-in; browser-side encrypted backups keep credentials out of ordinary settings responses.

The management interface remains unauthenticated and is intended for a trusted local network. On
Dongle-M, state-changing JSON routes require `Content-Type: application/json`; a supplied browser
`Origin` must match the request host, scheme and effective port, and supplied Fetch Metadata must
report `same-origin`. Missing browser headers remain allowed for supported native REST clients,
including Home Assistant. The inherited Thread REST API keeps its `application/vnd.api+json`
contract. The server emits no permissive CORS allow-origin response for Dongle-M. These checks
reduce browser-mediated cross-origin writes; they do not authenticate clients, stop direct LAN
requests, or provide comprehensive DNS-rebinding protection.

All JSON responses use the Web UI envelope:

```json
{"error": 0, "result": { ... }, "message": "Settings: Success"}
```

`error` is an OpenThread error code (`0` on success).

## Settings

Settings are overrides stored in NVS (namespace `br_settings`). Without an override
the firmware/stack default is used. Overrides are applied at boot, after
`esp_openthread_border_router_init()` and before Thread starts, and immediately when
changed, except settings marked `requires_restart`.

| Key | Type | Range / options | Notes |
|---|---|---|---|
| `link.max_frame_retries_direct` | int | 0 … 15 | |
| `link.max_frame_retries_indirect` | int | 0 … 15 | Sleepy children |
| `trel.enabled` | bool | | Default from `CONFIG_ESP_BR_SETTINGS_TREL_DEFAULT` (on) |
| `thread.router_eligible` | bool | | |
| `thread.leader_weight` | int | 0 … 255 | |
| `thread.router_selection_jitter` | int (s) | 1 … 255 | |
| `thread.router_upgrade_threshold` | int | 1 … 32 | |
| `thread.router_downgrade_threshold` | int | 1 … 32 | |
| `thread.network_id_timeout` | int (s) | 10 … 255 | |
| `thread.max_children` | int | 1 … `CONFIG_OPENTHREAD_MLE_MAX_CHILDREN` | Requires restart |
| `border_routing.enabled` | bool | | |
| `border_routing.rio_preference` | enum | `low`, `medium`, `high` | RIO advertised to the LAN. Default `auto`: OpenThread derives it from the role |
| `border_routing.route_preference` | enum | `low`, `medium`, `high` | Route published in Network Data. Default `auto` |
| `border_routing.dhcp6_pd` | bool | | DHCPv6 prefix delegation for the OMR prefix |
| `border_routing.nat64` | bool | | NAT64 prefix publishing. Default on; see note below |
| `bbr.enabled` | bool | | Backbone Router. Default on; see note below |
| `bbr.registration_jitter` | int (s) | 1 … 255 | |
| `log.ot_level` | enum | `none`, `crit`, `warn`, `note`, `info`, `debg` | |
| `log.esp_level` | enum | `none` … up to the build's maximum level | Applies to all tags |

The ESP border router library enables the Backbone Router and NAT64 itself in its OpenThread state
callback, when the device attaches or changes role. Overrides for these two settings are therefore
re-applied after every `OPENTHREAD_EVENT_ROLE_CHANGED`. Their reported default is the library's
behaviour (on), not the value at boot.

### `GET /br/settings`

Returns `result.settings`, an array with one entry per setting:

```json
{"key": "trel.enabled", "group": "TREL", "label": "TREL (Thread over Ethernet/Wi-Fi)",
 "type": "bool", "requires_restart": false, "value": true, "configured": null,
 "default": true, "apply_error": null}
```

`value` is read from the stack, `configured` is the saved override (`null` if none),
`default` is the value recorded at boot before overrides were applied, the library default for
Backbone Router and NAT64, or `"auto"` for settings that return to automatic behaviour when reset.

### `POST /br/settings`

Partial update. `null` removes an override and restores the default. The request is
validated completely before anything is changed.

```sh
curl -X POST http://<br>/br/settings -H 'Content-Type: application/json' \
  -d '{"trel.enabled": true, "border_routing.rio_preference": null}'
```

`result.changes` reports `applied`, `restart_required`, `apply_failed` or an NVS error
per changed key. Invalid input returns HTTP 400 with per-key reasons in `result`.

### `POST /br/settings/reset`

The settings reset endpoint accepts {"keys": ["trel.enabled"]}; an empty body resets all. TX power
and CCA threshold are intentionally absent from this writable service and are only diagnostics.

### Device settings

The same catalogue includes the board-owned device.netmode and device.hostname entries.
device.netmode accepts auto, ethernet or wifi; device.hostname accepts one lowercase DNS label
of up to 32 characters. Both are persisted in the existing br NVS namespace and marked
requires_restart; hostname mDNS application is attempted immediately. Device updates are
validated before any advanced setting is written, and persistence failures attempt rollback.
The device entries remain available through GET /br/settings and the serial dongle get/set/reset
commands even when the Thread instance is not running.

## Status

### `GET /br/status`

Read-only snapshot with `node`, `radio` (channel, TX power, CCA threshold and failure
rate, receive sensitivity, RCP version), `mac_counters`, `mle_counters`, `neighbors`
(average/last RSSI, link margin, link quality, frame/message error rate, age),
`routers` (next hop, path cost, link quality in/out), `children`, `trel` (enabled,
UDP port, peers, counters), `border_routing` (state, OMR and on-link prefixes,
preferences, DHCPv6-PD and NAT64 state, prefix table) and `services` (Backbone Router,
SRP server).

RSSI values are `null` until OpenThread has a measurement. The device's own entry in `routers`
has `"self": true`; its link fields carry no meaning.

### `GET /br/netif`

Read-only lwIP interface snapshot with each interface name, its IPv4 address (when assigned),
and every assigned unicast IPv6 address, including link-local and ULA addresses. The Radio page
loads this separately on page load and when its existing **Refresh** button is used; automatic
status polling does not request this endpoint. It uses the same direct lwIP enumeration as
`ot ip print` and does not execute or parse console output.

### `POST /br/status/counters/reset`

Resets MAC, MLE and TREL counters.

## Backup and restore

### `GET /br/backup`

Downloads a non-sensitive `dongle-m-backup` JSON document. The ordinary request is configuration-only:

```json
{"format": "dongle-m-backup", "version": 1,
 "firmware": {"project": "esp_ot_br", "version": "...", "idf": "v5.5.6"},
 "sections": {
   "device": {"netmode": "auto", "hostname": "esp-ot-br"},
   "advanced_thread": {"trel.enabled": true}}}
```

The ordinary endpoint is configuration-only and includes the device and advanced sections, including
an explicit empty `advanced_thread` object when all advanced settings are at firmware defaults. A
selected defaults-only section is therefore distinguishable from an unselected section.
Sensitive sections are absent unless explicitly requested with repeated query parameters, for
example GET /br/backup?include=wifi&include=dataset. That request includes the saved Wi-Fi
SSID/password and sections.active_thread_dataset.tlvs, the same value as ot dataset active -x.
There is no sensitive placeholder or plaintext credential in an ordinary export. The Web UI
fetches only the selected sensitive sections, encrypts them locally by default, and never sends
the backup password to the device.

The browser encryption envelope uses Noble Ciphers 2.4.0 and Noble Hashes 2.4.0 (MIT),
AES-256-GCM, PBKDF2-HMAC-SHA256 with 600,000 iterations, a fresh 16-byte salt, 12-byte nonce,
16-byte tag, UTF-8 JSON and Base64 binary fields. The authenticated data is the fixed string
`dongle-m-backup\0credentials\0v1`; the tag is stored separately from ciphertext. The password is
never sent to the device, and the format does not claim to secure the HTTP management connection.

### `POST /br/restore`

Body: a backup file, optionally with `"restore": {"device": true, "wifi": true, "dataset": true,
"settings": true}`. These four flags are the only restore selection units: Device settings, Wi-Fi,
the Active Dataset and Advanced Thread settings. Individual-setting restore selection is not part of
the format. Only sections actually present and marked `included` in the selected file are offered by
the Web UI; absent or excluded sections are retained.

- **Settings** restore the selected `advanced_thread` section. Recognised missing settings use current
  defaults; unknown, obsolete, TX-power and CCA fields are ignored with warnings.
- **Device** restores the selected `device` section. Saved backbone mode is exported rather than the
  currently active mode, so pending changes survive backup. Unknown device keys are ignored with a
  warning; invalid known values are rejected before mutation. Missing supported keys reset to current
  firmware defaults and persistence failures attempt rollback.
- **Dataset**: must contain at least the network key, channel, PAN ID, extended PAN ID
  and active timestamp. If it differs from the current Active Dataset, Thread is
  stopped, the dataset is written and Thread is restarted if it was running. No reboot
  is needed. An identical dataset is reported as `unchanged`.

`result.device` is `applied_after_reboot`, `failed` or `skipped`; backbone mode and hostname remain
stored in the existing `br` namespace. `result.dataset` is `applied`, `unchanged`, `skipped` or an
OpenThread error.
`result.wifi` is `applied_after_reboot`, `failed` or `skipped`; Wi-Fi changes use the existing
`wifi_config` NVS namespace and never echo the password. The Settings page leaves a blank password
unchanged and provides a separate explicit clear action.
The response also identifies ignored fields and any reboot/reconnect implications. Invalid known
values, malformed files, unsupported versions and authentication failures are rejected before any
configuration mutation. Dataset replacement captures the prior active dataset and Thread state;
on failure it attempts to restore the dataset, IPv6 state and running state. Wi-Fi and advanced
settings persistence likewise attempt rollback and report partial failures. The legacy
`esp-br-backup` version 1 shape is accepted for dataset and supported settings import.

### Active Dataset controls

The Settings page uses `/br/dataset` for non-sensitive network metadata and only retrieves the complete
TLV value for an explicit **Get Dataset** or backup action. A retrieved read-only value remains masked until
the user selects Reveal, can then be selected and copied manually, and can be hidden again. `POST /br/dataset` uses the same complete-TLV
validation and stop/write/restart recovery helper as serial dataset replacement. New sensitive responses
use `Cache-Control: no-store`; the browser encryption entry module is served at `/br/backup-crypto.js` and
its Noble dependencies resolve to `/crypto/...` extension assets before SPIFFS routing. The existing upstream
`/node/dataset/active` endpoint and Home Assistant
REST contract are unchanged.

## Serial console

The existing `dongle`, `dongle show`, `dongle netmode ...`, `dongle hostname ...` and `dongle reboot`
commands remain available. `dongle get` prints the non-sensitive settings catalogue as JSON;
`dongle get <key>`, `dongle set <key> <value>` and `dongle reset <key>` operate on one setting and
are usable while the network is unavailable. Explicit sensitive commands are:

    dongle wifi show
    dongle wifi set <ssid> <password>
    dongle wifi clear
    dongle dataset show
    dongle dataset show-sensitive
    dongle dataset set <tlvs-hex>

dongle wifi show reports metadata only; passwords are not printed. Dataset TLVs are likewise
metadata-only unless show-sensitive is explicitly requested. Generic discovery never echoes
credentials.

## TREL notes

- TREL peers are discovered through mDNS (`_trel._udp`) on the backbone. The other
  border routers must support and enable TREL.
- ESP-IDF binds TREL to the interface on which the first peer was discovered. After a
  Dongle-M Ethernet/Wi-Fi switch, restart the border router to rebind TREL.
- Check with `dns-sd -B _trel._udp local.` (macOS) or the **Radio** page.
