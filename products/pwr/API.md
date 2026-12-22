# Panda PWR API

**Scope.** This is the wire contract of the `pwr` product: an ESP32-C2 Panda PWR with
the shared core and the power extension. It covers the HTTP routes, the settings document, the state
document, the WebSocket messages, the commands, and the Home Assistant entities.

This contract does not apply to `status` or `jetpack_v2`. Their contract is
[`../../docs/API.md`](../../docs/API.md). Do not send light or printer settings to a PWR, and do not
send `pwr` settings to a light product.

Phase 4 adds the Panda Touch ESP-NOW link to the phase 3 API and Home Assistant interface. Phase 5 serves
the shared web UI at `/` in normal mode: a Power page with the protection settings, the shared Wi-Fi, Home
Assistant, and device settings, and a PWR setup wizard. The API itself is unchanged. The firmware has no
a button on GPIO10 and the status LED, which have no API. The firmware runs on the owner's PWR (owner report, 2026-11-16). See [`README.md`](README.md)
for the source map and the phase status, [`../../docs/hardware-pwr.md`](../../docs/hardware-pwr.md) for the hardware, stock evidence, and open gaps.

This document is the normative contract for the firmware. It uses `panda_pwr` as the HA id and
`<mac12>` as the station MAC in 12 lowercase hex digits. Topics and ids in a real device use its own
MAC.

## Product identity

| Item | Value |
|---|---|
| ESP-IDF project | `panda_pwr_open` |
| Chip | ESP32-C2 |
| Firmware version | `PROJECT_VER` in `products/pwr/CMakeLists.txt` |
| Host name | `pandapwr` |
| Default host for the scripts | `pandapwr.local` |
| Hotspot SSID prefix | `PandaPWR-`, then four MAC hex digits |
| HA id | `panda_pwr` |
| Stock project names accepted by an update | `panda_pwr`, `espnow_example` |

`GET /api/info` reports the usual core members and the power `features` values. The `features`
object ends with these members after `diagnostics`:

```json
"features": {"light": false, "power": true, "touch": true}
```

Phase 4 sends `touch` true. It is a capability flag of this build. It does not change with the
link state: read `power.touch.state` for that. The light products send `light` true and the other two false.

## HTTP endpoints

The shared core routes behave as in the shared table in
[`../../docs/API.md`](../../docs/API.md#http-endpoints): `/`, `/ws`, `/ota`, `/api/info`, `/api/state`,
`/api/settings`, `/api/command`, `/api/wifi/scan`, `/api/log`, and the five captive probes. Safe mode
keeps the shared restricted route table; the power notes are below.

The power extension adds these routes. The method and path are exact.

| Method and path | Purpose |
|---|---|
| `POST /cmd` | Panda Touch HTTP fallback: one raw AA command frame. A valid frame is an HTTP contact. Replies `text/html` `pwr_ok` or `pwr_failed`. See "Touch HTTP fallback". |
| `GET /get_power` | Panda Touch HTTP fallback: the 67-byte status frame, `application/octet-stream`. The request is an HTTP contact. See "Touch HTTP fallback". |
| `GET /update_ele_data` | Stock monitoring JSON of BIGTREETECH `pwr_api.md`: `{"countdown_state":0,"auto_poweroff":"0","countdown":"60","voltage":118.6,"current":0.004,"power":0.1,"power_state":1,"usb_state":0,"ele":0.012}`. `countdown_state` is the raw control: 1 running, 2 or 3 paused, 0 idle; `countdown` is the seconds left, or the duration while idle; `ele` is kWh; an unavailable reading is 0. |
| `GET /api/power/history` | The last 60 one-second active power readings in RAM, oldest first: `{"interval_s":1,"power_w":[12.3,null,0.0]}`. A `null` entry marks a second without a fresh valid reading. See "Power history". |

These product routes are absent in safe mode.

These routes are absent and answer JSON `404 {"ok":false,"error":"unknown API path"}`:
`/api/printers`, `/api/audio`, `/api/diagnostics`, and `/api/diagnostics/flash`. These stock routes
are absent too: `/set`, `/get_state`, `/getaplist`, and `/config`. Of the stock routes, only `/cmd`,
`/get_power`, and `/update_ele_data` exist.

`GET /` serves the power-family gzip UI bundle (`www/power/index.html.gz`); each family embeds its own bundle. The page reads `GET /api/info` and
shows the screens that `features` allows: with `power` true it shows Power, Home Assistant, and Settings, with
no light, printer, music, or strip screen. See "Web UI". The page needs no other asset and no network access.

### Power history

`GET /api/power/history` returns the last 60 one-second active power readings from RAM. The body is
one JSON object:

```json
{"interval_s":1,"power_w":[12.3,null,0.0,118.6]}
```

`interval_s` is always `1`: one entry per second, and the last entry is the newest second. `power_w`
holds 0 to 60 entries, oldest first. The array is empty right after boot and grows by one entry per
second up to 60; after that the oldest entry drops out. An entry is the active power in watts with
0.1 W resolution, or `null` for a second without a fresh valid power reading. The firmware clamps a
reading above 6553.4 W to 6553.4 W, and reports a negative or non-finite reading as `null`. The
response carries `Content-Type: application/json` and `Cache-Control: no-store`.

Safe mode does not serve this route. A firmware without it answers the `/api/*` 404
`{"ok":false,"error":"unknown API path"}`. A client must treat any failure as no history.

### Safe mode

Safe mode keeps the shared restricted route table ([safe mode](../../docs/API.md#safe-mode)): `/`,
`/api/info`, `/ota`, `POST /api/command` (`restart` and `boot_inactive` only), and the captive probes.

The power notes:

Every other `/api/` path, including `/api/state` and `/api/settings`, answers JSON `404`. `/ws` and other
paths answer the captive redirect while the hotspot is on and a plain `404` otherwise. The power
owner does not start in safe mode. Safe mode never serves the shared UI. The outputs stay as the early initialization left them: relay off
and USB1 off. Safe mode writes no relay or energy record.

A settings or command body must arrive within about 5 s. A stalled body ends at the first receive
timeout with `400`.

## Settings document

`GET /api/settings`, `POST /api/settings`, and export use the shared record shape. The NVS record is
a sparse patch over the defaults in namespace `psfw`, key `cfg`. A `POST` body may contain any
subset. Absent members keep their value. An empty or absent secret keeps the stored value.

A power document has the core members and one `pwr` section. It has no `source`, `printer`, or
`light` member.

```json
{
  "version": 1,
  "device": { "hostname": "pandapwr", "lang": "en", "setup_done": true },
  "wifi": { "ssid": "", "password": "", "ap_mode": "auto", "ap_ssid": "PandaPWR-XXXX",
            "ap_password": "", "ap_ip": "192.168.254.1" },
  "ha": { "enabled": false, "host": "", "port": 1883, "user": "", "password": "", "discovery": true },
  "pwr": {
    "relay_boot": "last",
    "usb1_follow": false,
    "auto_off": false,
    "countdown_s": 60,
    "protect": {
      "limit_w": null,
      "limit_s": 30,
      "sustained_w": null,
      "sustained_min": 20,
      "meter_fail_off": true
    }
  }
}
```

### Values and ranges

| Field | Values | Default |
|---|---|---|
| `device.hostname` | 1..31 characters, letters, digits, and `-` | `pandapwr` |
| `device.lang` | `"en"`, `"zh"` | `"en"` |
| `device.setup_done` | bool | `false` |
| `wifi.ap_mode` | `"auto"`, `"always"`, `"off"` | `"auto"` |
| `wifi.ap_ip` | dotted IPv4 or empty | `192.168.254.1` |
| `ha.port` | 1..65535 | `1883` |
| `pwr.relay_boot` | `"off"`, `"on"`, `"last"` | `"last"` |
| `pwr.usb1_follow` | bool | `false` |
| `pwr.auto_off` | bool | `false` |
| `pwr.countdown_s` | integer 0..4294967295 | `60` |
| `pwr.touch.link_priority` | `"wifi"`, `"touch"`; validated but ignored | absent from `GET` |
| `pwr.protect.limit_w`, `pwr.protect.sustained_w` | `null` (off), or a finite number 10..3000 | `null` |
| `pwr.protect.limit_s` | integer 5..600 | `30` |
| `pwr.protect.sustained_min` | integer 1..240 | `20` |
| `pwr.protect.meter_fail_off` | bool | `true` |

Reject wrong types, a fraction for an integer field, NaN, infinity, an unknown enum value, and a
malformed section. The whole patch is atomic: a rejected patch changes no setting and no output.

`pwr.touch.link_priority` is retained for load compatibility only. A `POST` or a stored record may
carry it with `"wifi"` or `"touch"`; any other value is rejected. The value changes nothing and is never
written back, so `GET /api/settings` has no `pwr.touch` member. It no longer drives Touch channel
policy and has no operative choice in the web UI. The radio channel follows the network manager. A bind
sweeps the country channels with one advertisement per 200 ms; after a linked Touch sends its credential
record, the record's last byte selects the station channel once through the network owner. Outside a bind
window the firmware follows the actual Wi-Fi channel and does not re-pin a working station from an old
peer receive channel. A saved network and the peer association are independent.

`pwr.auto_off` is the gate of the one shared countdown. While it is `false`, the countdown is frozen: the
control and the stored time left stay as they are and no second passes. It is not a start refusal: a
Touch, API, or Home Assistant start is accepted with the gate off and is reported as `running` but not
ticking. The PWR itself does not start a countdown from this setting.
The old members `pwr.auto_off_bed_c`, `pwr.auto_off_nozzle_c`, and `pwr.protect.meter_fail_min` are ignored in a
POST, an imported file, and a stored record, with any value. They are never written back.

### Change groups

`POST /api/settings` answers `200 {"ok":true,"changed":[...]}`. The power groups are `device`,
`wifi`, `ha`, and `power`. `power` covers every stored `pwr` field. The retained `pwr.touch.link_priority`
validates but reports no change group. Light group names do not appear.

### Family rejection

A power build rejects a root `light`, `source`, or `printer` member, even when the value is null or
empty:

```json
{"ok":false,"error":"light is not a setting of this product"}
```

The status is `400`, and the patch changes nothing. The message uses the rejected key. Unknown root
members other than these are ignored, as in the shared codec.

A stored record with a light member is rejected at load and falls back to the defaults without
erasing the record. The defaults include empty Wi-Fi and Home Assistant values, so the device starts
its setup hotspot, and `relay_boot` returns to its default `last`. A stored lockout still overrides
`relay_boot`. The next save overwrites the record. A light build rejects `pwr` in the same way; see
[`../../docs/API.md`](../../docs/API.md).

### Example: set Wi-Fi and Home Assistant

Run this after you join the hotspot `PandaPWR-XXXX` at `http://192.168.254.1/`. Replace every value in
angle brackets. The example has no real credentials.

```bash
curl -X POST http://192.168.254.1/api/settings \
  -H 'Content-Type: application/json' \
  --data '{
    "device": {"hostname": "pandapwr", "setup_done": true},
    "wifi": {"ssid": "<wifi-ssid>", "password": "<wifi-password>", "ap_mode": "auto"},
    "ha": {"enabled": true, "host": "<broker-host>", "port": 1883,
           "user": "<broker-user>", "password": "<broker-password>", "discovery": true},
    "pwr": {"relay_boot": "off"}
  }'
```

The answer is `200 {"ok":true,"changed":["device","wifi","ha","power"]}`. A partial `pwr` member
keeps every other power field. The firmware joins the station network and connects to the broker
after the save. `GET /api/state` shows the station address and the broker state.

Do not set `relay_boot` to `on` or `last` on a unit with a load connected. Gap G2 is not measured.

## State document

`GET /api/state` and the WebSocket `state` message use one coherent snapshot. The document has the
shared `uptime_s`, `wifi`, `ha`, `setup_done`, `log_seq`, `cfg_seq`, and `power` members. It has no `printer` or
`light` member. `cfg_seq` changes on every committed settings change and resets on restart; a client reloads
settings when it differs (not equal) from the last seen value.

```json
{
  "uptime_s": 1234,
  "power": {
    "relay": false,
    "usb1": false,
    "usb1_follow": false,
    "auto_off": false,
    "countdown": "idle",
    "countdown_ctl": 0,
    "countdown_ticking": false,
    "countdown_left_s": null,
    "meter": {
      "valid": false,
      "age_s": null,
      "voltage_v": null,
      "current_a": null,
      "power_w": null,
      "energy_kwh": null,
      "frequency_hz": null
    },
    "touch": {
      "state": "disabled",
      "peer": null,
      "last_rx_s": null,
      "channel": null,
      "wifi_channel": null,
      "channel_conflict": false,
      "persist_ok": true,
      "error": "",
      "reachable": false,
      "http_last_s": null
    },
    "touch_limits": {
      "bed": null,
      "nozzle": null
    },
    "protect": {
      "lockout": false,
      "trip": null,
      "alerts": [],
      "persist_ok": true,
      "profile": {
        "peak_w": null,
        "above_limit_s": 0,
        "above_sustained_min": 0,
        "avg_1m_w": null
      }
    },
    "relay_persist_ok": true,
    "indicator": "hotspot"
  },
  "wifi": {"configured": false, "connected": false, "ssid": "", "ip": "", "rssi": 0,
           "since_s": null, "error": "", "ap_on": true, "ap_ip": "192.168.254.1",
           "ap_ssid": "PandaPWR-XXXX"},
  "ha": {"enabled": false, "connected": false, "error": "", "base": "panda_pwr/<mac12>"},
  "setup_done": false,
  "log_seq": 4,
  "cfg_seq": 7
}
```

### Power fields

| Field | Meaning |
|---|---|
| `relay`, `usb1` | Current output levels. `false` is off. |
| `usb1_follow` | The stored follow setting. When true, USB1 equals the relay and a direct USB1 command answers `409`. |
| `auto_off` | The stored auto power-off setting. It gates Touch countdown starts. |
| `countdown` | Presentation word of the raw control: `idle` for 0, `running` for 1, `paused` for 2 or 3. |
| `countdown_ctl` | Raw stored control 0..3, the same value as status byte 42. |
| `countdown_ticking` | True only when auto power-off is on, the control is 1, and no firmware upload runs. |
| `countdown_left_s` | Stored whole seconds left. `null` before the first owner snapshot. |
| `touch_limits` | Read-only auto power-off temperature limits that the Touch sent by cmd 3, kept in RAM only: `{"bed": {"c": 25, "on": false}, "nozzle": {"c": 50, "on": true}}`. `c` is whole degrees C (0 to 127, bits 1 to 7 of the cmd 3 value) and `on` is the Touch switch for that limit (bit 0). `bed` or `nozzle` is `null` until the Touch has sent cmd 3 for that index since boot; both are `null` again after a restart until the Touch resends. A cmd 3 that changes a value, or the first one for an index, publishes the state; an unchanged repeat does not. The PWR does not use or change them. |
| `relay_persist_ok` | `false` while a failed off write of `relay_last` is still being retried. See "Relay persistence". |
| `indicator` | Last member of the `power` object, in `GET /api/state` and the WebSocket `state` message only. The status LED state as one word, highest priority first: `trip`, `alert`, `ota`, `bind`, `hotspot`, `link_error`, `relay_on`, `off`. `hotspot` means the hotspot runs and the station is not connected. WebSocket state pushes stop from the start of a firmware upload until the restart, and HTTP requests wait while the upload body arrives, so a client sees `ota` only through `GET /api/state` in the 1.5 s between a successful upload and the restart. The web page that uploads shows the update pulse itself, below `trip` and `alert`, while it uploads and waits for the restart: until the device answers, or until its restart checks end after about 95 s, when the hollow ring shows. The Home Assistant state topic does not carry it. |
| `protect.persist_ok` | `false` while a lockout write or delete is still being retried. |
| `protect.lockout` | `true` while a trip is latched. |
| `protect.trip` | `null`, or `{"check":"P1","value":1234,"unit":"W","uptime_s":5678}`. |
| `protect.alerts` | `[]` or any of `["welded_relay"]`, `["meter_fail"]`, and `["output_mismatch"]`, in that order. `meter_fail` appears when the meter data is 30 s old with the relay on. `output_mismatch` is latched until reboot when a relay or USB1 pin did not read back the commanded level; the output is not forced off. |
| `protect.profile` | RAM profile: `peak_w` (W or null), `above_limit_s` (seconds), `above_sustained_min` (minutes), `avg_1m_w` (W or null). |

### Meter fields

| Field | Meaning |
|---|---|
| `valid` | `true` only when current, voltage, power, and frequency are all fresh. Stale or absent values are `null`, never zero. |
| `age_s` | Age in seconds of the oldest of the four values. `null` until all four fields have been read at least once. |
| `voltage_v` | RMS voltage in volts, or `null`. |
| `current_a` | RMS current in amperes, or `null`. |
| `power_w` | Absolute active power in watts, or `null`. |
| `frequency_hz` | Mains frequency in hertz, or `null`. |
| `energy_kwh` | Live energy total in kWh, or `null`. See "Energy". |

A value is fresh for less than 3 s after its last good read. The aggregate `valid` is false when any
of the four is stale. A measured zero is reported as `0`, not `null`. A malformed frame, a checksum
error, or a failed read invalidates the affected values; it does not produce zero.

### Countdown

One countdown serves every source. The canonical state is the raw control (0..3), the duration
`pwr.countdown_s`, the stored time left, and the auto power-off gate, plus one owner one-second tick
phase. Source labels appear only in the log.

Control 0 reloads the time left from the duration. Control 1 runs. Controls 2 and 3 are both paused and
keep the time left; a repeated start does not reload it. A duration write sets the duration and the time
left, even for an unchanged value, and never changes the control or the tick phase. Only auto power-off
on, control 1, and no firmware upload permit a decrement. The owner services at most one second per
pass, so a late wake does not subtract every missed second. A frozen countdown does not accumulate
missed seconds. At zero the relay switches off, the control becomes 0 with the duration reloaded, auto
power-off is cleared, and a full settings save is requested. Relay-off does not stop the countdown. The
OTA freeze is the only pause reason: upload time never expires a countdown, and the countdown resumes
when the upload fails.

### Trip and profile

`protect.trip.check` is `P1`, `P1b`, `P2`, `P4`, `P7`, or `P8`. `unit` is `W`, `A`, `s`, or `none`.
A P4 record that cannot be read is a lockout with `value` null and `unit` `none`; the cause is unknown. A P7 trip has `value` null and `unit` `none`.
A P8 trip uses the fixed delay: with `pwr.protect.meter_fail_off` true, it fires when the meter data is
30 s old and the relay is on. The `meter_fail` alert uses the same 30 s.
The trip stays in the state while it is latched. An explicit relay-on command clears it and reports
the clearing source in the event log.

Numbers are rounded for the wire: voltage 0.1 V, current 0.001 A, power 0.1 W, frequency
0.1 Hz, energy 0.000001 kWh, and age 0.1 s. The profile rounds peak 0.1 W, `above_limit_s` 0.1 s,
`above_sustained_min` 0.01 min, and `avg_1m_w` 0.1 W. A trip value is rounded to 0.001 of its unit.

`protect.profile` is RAM only. `peak_w` and `avg_1m_w` are null when no valid sample exists.
`above_limit_s` and `above_sustained_min` are the longest qualified continuous time at or above each
configured limit. `protect_profile_reset` clears the profile only; it does not clear a lockout or a
safety timer.

## WebSocket

`GET /ws` upgrades to one WebSocket. The server sends:

- `state`: the same document as `GET /api/state`, when the state version changes, at most 4 per
  second, and at least every 5 s.
- `log`: new event entries after `log_seq`.

The server tracks at most three clients. A new client receives a state and a log message first. The
power fields use the same snapshot as HTTP, so a command result and the next state message agree.

## Commands

`POST /api/command` takes `{"cmd":"<name>", ...payload}`. The body must arrive within about 5 s and
must be at most 1 KiB. Every command enters the power owner through one ordered event ring: Touch
ESP-NOW frames, the Touch HTTP fallback and status barrier, web and WebSocket commands, Home Assistant
commands, button commands, explicit duration writes, the OTA request, and the emergency off. Settings
are not events: they live only in the one settings store, and the owner reads that store before it
applies each event and before each safety pass. The owner applies the events in arrival order; there is
no start deadline. The caller waits until the command is applied. A bounded transport wait of about 5 s
limits the reply only: when it expires the command is still queued and may apply, and the reply is
`503`.

| `cmd` | Payload | Result |
|---|---|---|
| `relay_set` | `{"on":true\|false}` required | Switches the relay. `off` does not stop the countdown. `on` clears a latched trip and switches on. |
| `usb1_set` | `{"on":true\|false}` required | Switches USB1. Answers `409` while `usb1_follow` is on. |
| `follow_set` | `{"on":true\|false}` required | Saves `pwr.usb1_follow`. Answers `409` during an OTA. |
| `auto_off_set` | `{"on":true\|false}` required | Saves `pwr.auto_off`, which gates Touch countdown starts. Answers `409` during an OTA. |
| `countdown_start` | `{"seconds":0..4294967295}` optional | Sets the control to 1, resuming without changing the time left. An explicit `seconds`, including `0`, writes the duration and the time left and starts in one event; no other producer can interleave a duration write between the two. A fractional, non-number, or out-of-range `seconds` answers `400`. Answers `409` during an OTA. The HA `start_countdown` button sends no `seconds`, so it never rewrites the stored duration. |
| `countdown_pause` | none | Sets the control to 3 and keeps the time left. |
| `countdown_cancel` | none | Sets the control to 0 and reloads the time left from the duration. It does not change auto power-off. |
| `energy_reset` | none | Commits zero as the energy total. Answers `409` during an OTA and `503` with `persist_failed` when the zero write fails. |
| `protect_trip` | none | Emergency off. Latches P7 like an automatic trip. It is an emergency event at the head of the ring, so the owner applies it before the next queued event; it works during an OTA and with a full ring. |
| `protect_profile_reset` | none | Clears the RAM profile. It works during an OTA. |
| `touch_bind_start` | none | Opens a 20 s Touch bind window. During `binding`, another start restarts the channel sweep and the 20 s timer. `200` means the owner accepted the start, not that pairing succeeded. Answers `409` during an OTA and `503` when the Touch link is not running or is in `hello`. |
| `touch_unbind` | none | Sends one best-effort unbind message to the peer, removes the peers, erases the stored peer record, and releases the radio channel. Answers `200` when the Touch is unbound and no record remains, including when nothing was bound. Answers `503` when the runtime is unbound but the record removal failed, with the text that a restart can restore the old peer. Answers `409` during an OTA. |

`on` must be a boolean. Otherwise the command answers `400` with `on must be true or false`.
`seconds` must be a whole number from 0 to 4294967295. Otherwise the command answers `400` with
`seconds must be a whole number from 0 to 4294967295`. A malformed document answers `400` with
`invalid JSON`. A document without a string `cmd` answers `400` with `missing cmd field`.

HTTP and Home Assistant callers wait until the owner applies the command; there is no fixed waiter
limit and no start deadline. A `503` with the timeout text means the reply wait ended first: the command
stays queued and may still apply. A `503` also reports an owner or transport that is not available, and
`400` reports safe mode. Any unknown name answers `404 {"ok":false,"error":"unknown command"}`.

### Ordering

The one ring carries every producer and the owner is its only consumer. Three consequences are part of the
contract:

- Settings have one copy: the settings store. The owner copies the committed power fields into its read
  cache before each event and before each safety pass, so a command applies with the settings committed
  before it ran. A settings write queues no event of its own, and no second copy exists to fall out of
  step. A settings read never drives an output: only a native `follow_set` command synchronizes USB1,
  and a stored Touch follow flag stays a flag.
- The OTA request is an event in arrival order with its own reserved slot at the tail of the ring. A
  command admitted before the request still applies first, and a full ordinary ring cannot lose the
  request. The owner clears the settings admission only after it applies a release.
- The emergency off is the only event with priority. It is applied before the next queued event, so an
  output command admitted before it cannot switch an output on after it.

The shared commands `restart`, `boot_inactive`, `wifi_scan`, `wifi_retry`, `log_clear`, and
`factory_reset` keep their core behavior. `factory_reset` deletes only the settings record. The
`relay_last`, `energy`, `protect_trip`, and `touch_peer` records survive, so it does not clear a
lockout or the energy total, and the Panda Touch bind stays after a factory reset. An upload or pending restart
blocks `restart`, `boot_inactive`, and `factory_reset` with `409`.

### Statuses

| Status | Body | Meaning |
|---|---|---|
| `200` | `{"ok":true}` | The command completed. |
| `400` | `{"ok":false,"error":"..."}` | Bad input: malformed JSON, a missing `cmd`, a wrong payload type, or a value out of range. Safe mode also answers `400 {"ok":false,"error":"not available in safe mode"}` for a command other than `restart` or `boot_inactive`. |
| `404` | `{"ok":false,"error":"unknown command"}` | Unknown or deferred command name. |
| `409` | `{"ok":false,"error":"..."}` | USB1 follows the relay, an update is running, or a restart conflicts with another restart. A countdown start has no relay or auto power-off refusal. |
| `500` | `{"ok":false,"error":"..."}` | `restart` or `boot_inactive` could not save pending settings. No slot change or restart occurs. |
| `503` | `{"ok":false,"error":"..."}` | The command was not applied, or its durability is not known. The text is one of `the command is queued but the reply wait ended; it still applies`, `a protection trip came first, nothing changed`, `power control is not running`, or `persist_failed: the output changed but the record was not saved, retrying`. |

A `503` with the timeout text does not mean nothing changed: the queued event may still apply, and a
later state message is authoritative. A `503` with `persist_failed` already changed the output; the
record write is retried. Do not retry the other `503` texts.

## Home Assistant

The device uses the shared discovery envelope and the existing MQTT client. All entities belong to
one device.

| Item | Topic |
|---|---|
| Discovery | `homeassistant/device/panda_pwr_<mac12>/config`, retained |
| State | `panda_pwr/<mac12>/state`, retained |
| Availability | `panda_pwr/<mac12>/availability`, retained, `online` or `offline` |
| Restart | `panda_pwr/<mac12>/restart`, payload `PRESS` |

The unique id of a power entity is `panda_pwr_<mac12>_<object id>`. The broker last will publishes
`offline` on the availability topic. The device publishes `online` after a connect.

The power extension publishes 22 components, in this discovery order:

| Object id | Platform | Name | State value | Command topic or availability |
|---|---|---|---|---|
| `relay` | switch | Relay | `power.relay` | `<base>/relay/set` |
| `usb1` | switch | USB1 | `power.usb1` | `<base>/usb1/set`; unavailable while `power.usb1_follow` is true |
| `usb1_follow` | switch, config | USB1 follows relay | `power.usb1_follow` | `<base>/usb1_follow/set` |
| `auto_off` | switch, config | Auto power-off | `power.auto_off` | `<base>/auto_off/set` |
| `voltage` | sensor, measurement | Voltage | `power.meter.voltage_v`, V | Unavailable while the value is null |
| `current` | sensor, measurement | Current | `power.meter.current_a`, A | Unavailable while the value is null |
| `power` | sensor, measurement | Power | `power.meter.power_w`, W | Unavailable while the value is null |
| `frequency` | sensor, measurement | Frequency | `power.meter.frequency_hz`, Hz | Unavailable while the value is null |
| `energy` | sensor, `total_increasing` | Energy | `power.meter.energy_kwh`, kWh, display precision 3 | Unavailable while the value is null (an unreadable record, see "Energy") |
| `countdown_s` | number, config | Countdown duration | `config.countdown_s`, s | `<base>/countdown_s/set`, 0..4294967295 |
| `countdown_left` | sensor | Countdown remaining | `power.countdown_left_s`, s | None |
| `start_countdown` | button | Start countdown | None | `<base>/start_countdown/press` (control 1, no duration write) |
| `pause_countdown` | button | Pause countdown | None | `<base>/pause_countdown/press` (control 3) |
| `cancel_countdown` | button | Cancel countdown | None | `<base>/cancel_countdown/press` (control 0) |
| `energy_reset` | button, config | Reset energy | None | `<base>/energy_reset/press` |
| `limit_w` | number, config | Overpower limit | `config.limit_w`, W | `<base>/limit_w/set`, 10..3000 |
| `sustained_w` | number, config | Sustained-load limit | `config.sustained_w`, W | `<base>/sustained_w/set`, 10..3000 |
| `limit_s` | number, config | Overpower time | `config.limit_s`, s | `<base>/limit_s/set`, 5..600 |
| `sustained_min` | number, config | Sustained-load time | `config.sustained_min`, min | `<base>/sustained_min/set`, 1..240 |
| `protect_tripped` | binary sensor, problem | Protection tripped | `power.protect.lockout` | Attributes: `check`, `value`, `unit`, `uptime_s`, `persist_ok` |
| `protect_alert` | sensor, diagnostic | Protection alert | First of `power.protect.alerts`, or `none` | Options: `none`, `welded_relay`, `meter_fail`, `output_mismatch` |
| `protect_trip` | button | Emergency off | None | `<base>/protect_trip/press` |

`<base>` is `panda_pwr/<mac12>`. Every power entity also uses the device availability topic. The
`usb1` switch adds the condition that `usb1_follow` is false. The voltage, current, power, frequency,
and energy sensors add the condition that their own value is not null. An unavailable entity keeps
its last value in Home Assistant until the state changes again.

The 16 subscribed command topics are exact, with no wildcard:

```
<base>/relay/set
<base>/usb1/set
<base>/usb1_follow/set
<base>/auto_off/set
<base>/countdown_s/set
<base>/limit_w/set
<base>/sustained_w/set
<base>/limit_s/set
<base>/sustained_min/set
<base>/start_countdown/press
<base>/pause_countdown/press
<base>/cancel_countdown/press
<base>/energy_reset/press
<base>/protect_trip/press
<base>/touch_bind_start/press
<base>/touch_unbind/press
```

The core adds `<base>/restart`. No printer, light, identify, or logo topic exists. The two Touch topics
follow `protect_trip/press` and take the payload `PRESS`.

A switch payload is `ON` or `OFF`, with case ignored and surrounding spaces removed. A button
payload is `PRESS`. A number payload is a complete finite decimal with no trailing text. The value
must be in range and whole for an integer entity. Home Assistant cannot disable `limit_w` or
`sustained_w`; `POST /api/settings` with `null` does. Any other payload is logged and ignored; it
changes nothing.

Command messages are not retained. A retained message on a power command topic is ignored by the
core. Home Assistant has no reply channel: the next state message shows the result. A command that
the owner refuses is logged.

Number commands go through the settings admission gate. The settings write is debounced by the
existing 2 s flush. The `usb1_follow` and `auto_off` switch commands also commit to RAM and save
with that flush instead of writing at once; this is timing only. A change to an output setting or
`countdown_s` during an OTA is refused.

### Home Assistant state document

The state topic publishes one document with three members:

```json
{
  "power": {"relay": false, "usb1": false, "usb1_follow": false, "auto_off": false,
            "countdown": "idle", "countdown_ctl": 0, "countdown_ticking": false,
            "countdown_left_s": null,
            "meter": {"valid": false, "age_s": null, "voltage_v": null, "current_a": null,
                      "power_w": null, "energy_kwh": null, "frequency_hz": null},
            "touch": {"state": "disabled", "peer": null, "last_rx_s": null, "channel": null,
                      "wifi_channel": null, "channel_conflict": false, "persist_ok": true,
                      "error": "", "reachable": false, "http_last_s": null},
            "touch_limits": {"bed": null, "nozzle": null},
            "protect": {"lockout": false, "trip": null, "alerts": [], "persist_ok": true,
                        "profile": {"peak_w": null, "above_limit_s": 0,
                                    "above_sustained_min": 0, "avg_1m_w": null}},
            "relay_persist_ok": true},
  "config": {"countdown_s": 60,
             "limit_w": null, "limit_s": 30, "sustained_w": null, "sustained_min": 20},
  "system": {"rssi": -52, "ip": "192.168.1.57", "uptime_s": 1234}
}
```

`power` is the same object as in `GET /api/state`, without the web-only `indicator` member. `config` is HA-only and supplies the number
entities with the stored settings. An unset `limit_w` or `sustained_w` is null, and its number entity
shows the unknown state. `system.rssi` is null while the station is down.

After each broker connection, the PWR publishes its availability and discovery and subscribes to its inbound topics.
When the client refuses one of these items, the PWR tries it again every 5 s while the connection stays up. With
discovery off, the PWR publishes an empty retained payload on the discovery topic, which removes the device from
Home Assistant.

The PWR publishes one retained discovery document (QoS 1) with no removal stubs: every power entity exists
in every mode. Home Assistant removes a component that an updated document omits, so the former
`auto_off_bed_c` and `auto_off_nozzle_c` numbers disappear after the first publish of this version. The
components use the Home Assistant discovery abbreviations (`p`, `uniq_id`, `stat_t`, `cmd_t`, `val_tpl`,
`avty`, and the others of its table), and a component with two or more topics uses the `~` base topic
`panda_pwr/<mac12>`. Home Assistant expands both, so the entities and topics are unchanged.

The 30 components are the 22 above (including the `pause_countdown` button), then four appended Touch link components: `touch_state` (a diagnostic
enum sensor of `power.touch.state`, with the channels, conflict, ages, persistence flag, error, and
`reachable` as attributes), `touch_problem` (a diagnostic problem binary sensor), and the config buttons
`touch_bind_start` and `touch_unbind`. `pause_countdown` sends `PRESS` on
`~/pause_countdown/press` and maps to control 3 like the API `countdown_pause`. Its `start_countdown`
sibling sends control 1 and never resends `countdown_s`, so the number entity and the button are
independent. `touch_problem` is true when `state` is `lost` or
`channel_conflict` is true while `reachable` is false, or when the error text is nonempty, or when
`persist_ok` is false. A working HTTP path therefore keeps the problem sensor off while the ESP-NOW link
is lost or reports a channel conflict. Four read-only Touch limit components follow, in
this order, with no command topic: `touch_bed_limit` (sensor, temperature, °C, "Auto power-off bed limit",
`power.touch_limits.bed.c`), `touch_bed_on` (binary sensor, "Auto power-off bed check",
`power.touch_limits.bed.on`), `touch_nozzle_limit` ("Auto power-off nozzle limit") and `touch_nozzle_on`
("Auto power-off nozzle check"), the same for `power.touch_limits.nozzle`. Each is unavailable while its
`bed` or `nozzle` member is `null`.
The light entities, identify, and printer input do not exist in this build. The restart button and the
shared Wi-Fi signal, IP address, and last-restart diagnostics remain.

## Panda Touch link

The Touch link is an ESP-NOW link on the radio channel of the station. It uses the fixed vendor key of the
stock firmware, which is the one approved exception to the no-encryption rule. Only the discovery
advertisement is plaintext. The link runs in the power owner task and never changes a relay or USB1 output
by itself: a Touch command goes through the same ordered event ring as an API command, with source
`Touch`, its arrival epoch, and the one OTA gate. It has no start deadline: an admitted frame applies
when the ring reaches it, however late that is. Evidence labels below:
**verified** means seen with the clean-room emulator and a real Touch, **observed** means seen in recorded
traffic, **inferred** means a design choice or a static decode. The stock link evidence is in
[`../../docs/hardware-pwr.md`](../../docs/hardware-pwr.md#panda-touch-link). The firmware has run on an ESP32-S3 bench build only, not on a PWR.

### State object

`power.touch` has these members, in this order:

| Member | Type | Meaning |
|---|---|---|
| `state` | string | `disabled`, `binding`, `hello`, `linked`, or `lost`. |
| `peer` | string or null | The selected peer address as lowercase colon-separated hex, for example `aa:bb:cc:dd:ee:ff`. During a replacement bind it keeps the old peer until the candidate is accepted. Kept in `lost`. Null after a runtime unbind. |
| `last_rx_s` | number or null | Age of the last admitted peer frame in seconds, rounded to 0.1. Null before any frame. It updates with each state publication. |
| `channel` | integer or null | The stored or runtime Touch channel. |
| `wifi_channel` | integer or null | The channel of the associated station. Null when it is not associated. |
| `channel_conflict` | bool | True while the station is associated on a channel other than the stored Touch channel, in state `linked` or `hello`. The firmware never moves or drops the station for the Touch link. |
| `persist_ok` | bool | False while the current bind or unbind record operation is not durable. It describes the current request, not proof that no old peer record remains on flash. |
| `error` | string | Empty, or a stable text for a transport failure, a pending record write or erase, a channel conflict, or a lost link. The channel conflict text and the lost text are absent while `reachable` is true. |
| `reachable` | bool | True when `state` is `linked`, or when the last HTTP contact is less than 180 s old. The Touch link pause uses the same value. |
| `http_last_s` | number or null | Age of the last HTTP contact in seconds, rounded to 0.1. Null before the first contact since boot. It updates with each state publication, including the end of the presence window. |

A `POST /cmd` body that is a valid AA frame with a handler result of 0 sets the Touch HTTP address to its client
IPv4 address. That address stays for the boot. A `GET /get_power` request is an HTTP contact only from that
address; a request from any other client changes nothing. The presence window is 180 s, three times the observed
1-minute HTTP cadence, and it ends without a further request. An HTTP contact never changes `state`, `last_rx_s`,
`peer`, or the stored peer record, and it sends no ESP-NOW message. It works with or without a bound peer.

`lost` means no admitted peer frame for 10 s. It is the supervision timer of this firmware, not a measured
Touch offline threshold. The Touch itself shows stale values, not an offline state. The link recovers on
the next admitted frame. `state` and `channel_conflict` describe the ESP-NOW link only: they can show
`lost` or a conflict while `reachable` is true and the Touch works over HTTP.

### Binding and unbinding

- `touch_bind_start`, or the physical two-second hold, opens one bind window of 20 s. The radio visits the
  legal country channels in ascending cyclic order, sets one channel, and sends one advertisement every
  200 ms. Another `touch_bind_start` during `binding` restarts the sweep and the 20 s timer. During
  `hello`, the command returns `503` and leaves the round in progress. The sweep does not pin the station
  to a channel. It stops joins and scans and turns off the setup hotspot, so a browser or Home Assistant
  on the hotspot disconnects and Wi-Fi scans answer busy. The hotspot returns after the window under its
  normal rules. The initial advertisement body is zero; later advertisements carry the deduplicated
  ten-MAC list. A second physical hold in the linked state is a local unbind. No encrypted peer is
  installed during the window, so the reply of an already paired Touch is not dropped. A local unbind
  during a replacement window sends no unbind message.
- If no bind reply arrives within 20 s of the last start, the window closes without automatic rediscovery.
  Without a previous peer, the state becomes `disabled`. Otherwise, the firmware reinstalls the previous
  encrypted peer and reports `lost` because the 10 s supervision timer has expired. It probes the peer
  as soon as it is ready and every 200 ms until the next admitted peer frame restores `linked`.
  Before Wi-Fi resumes, the manager tries once to restore that peer's channel if it is legal and the
  radio is idle. A failed attempt does not delay Wi-Fi or pin the channel.
- An accepted plaintext bind reply ends the sweep and starts a separate 20 s `hello` round. The firmware
  takes the peer address and initial channel from the receive metadata, installs the encrypted peer, and
  sends the hello (`04/04`). If the network driver is still applying the peer record at the deadline, the
  firmware waits for the result. A `hello` timeout disables the link without restoring the previous peer.
  On success, the firmware sends the link-up (`05/05`) and keepalive (`08/05`). The Touch then polls
  about once per second and the firmware answers each poll with the 67-byte status frame.
- The stored channel comes from the peer record. A successful `03/05` refresh updates the channel used
  to restore that peer after a replacement sweep. No new bind window is needed. The firmware does not
  move, pin, or drop the station for the Touch link.
- The peer record is the 110-byte versioned blob `psfw/touch_peer` (a version byte plus the 109-byte record; a legacy 8-byte version 1 blob still decodes). A missing record means unbound. A
  malformed or unreadable record disables the link with a notice and is never erased at boot. If the write
  fails, the candidate stays live in this boot with `persist_ok` false and the write retries every 5 s. If
  the erase fails, the runtime stays unbound, `persist_ok` is false, and a restart can restore the old
  peer until the erase commits.
- `touch_unbind` sends the unbind message (`04/05` with the body `5A A5`) once, then removes the peers.
  Whether the Touch removes its entry after a locally sent unbind is inferred, not observed. An unbind
  from the Touch (same message, exact two-byte body) unbinds the firmware the same way.
- Wi-Fi credentials: the Touch can send a 103-byte record (SSID 33, password 65, two more fields that
  are ignored) as raw `04/04`, raw `03/05`, or a framed command 8. It arrives only on the first bind. The
  firmware saves the network only when no station SSID is stored, in one settings transaction, so it
  never overwrites a network saved by the API. It never sets `setup_done`. The credentials are never
  logged. A stored network gives an event-log notice and nothing else. During OTA, the owner refuses
  credential changes from command 8 without learning an HTTP address. Raw records count for link supervision but cannot
  start or replace a network request. The Touch can retry after the upload.

### Messages and commands

An application message has a 12-byte envelope (type, sender state, recipient magic, sender class, flags,
destination, body length) and a body. The firmware accepts only the envelope shapes in the design, from the
selected peer, with the exact lengths. AA frames are `AA cmd n data CRC-low CRC-high 5A A5` with CRC-16/MODBUS,
low byte first (verified). A rejected message has no effect and does not refresh the link timer. An AA
frame whose command number is above 8 is rejected on both channels; commands 0, 6, and 7 are accepted
and ignored.

| Touch command | Firmware action | Evidence |
|---|---|---|
| 1 poll | Reply with the 67-byte status frame | verified |
| 2 selectors 0, 1, 3, 4 with 0 or 1 | `relay_set`, `auto_off_set`, `usb1_set`, `follow_set` | 0 to 3 verified, 4 inferred |
| 2 selector 2 value 1 | Set control 1: start or resume the one countdown without reloading the time left. Accepted with auto power-off off; the countdown is then frozen but reported as running. | decoded |
| 2 selector 2 value 2 or 3 | Set control 2 or 3. Both are paused and keep the time left; the status byte 42 echoes the raw value. | decoded |
| 2 selector 2 value 0 | Set control 0 and reload the time left from `countdown_s`. It does not clear auto power-off. | decoded |
| 2 selector 2 above 3 | Accepted and ignored | decoded |
| 2 selector 1 value 0 | Auto-off off. It freezes the countdown without changing control or time left. | decoded |
| 3 index 0 or 1 | Bed or nozzle limit: degrees C in bits 1 to 7, and the Touch switch for that limit in bit 0. The firmware keeps the last raw value of each index in RAM only and echoes it unchanged in the status frame, so the Touch reads its switch back. Nothing is saved; the web UI and Home Assistant show them read-only as `power.touch_limits`. Both echo 0 after a restart until the Touch sends cmd 3 again | observed |
| 3 with bit 0 set | The switch next to that temperature on the Touch is on. The echo keeps bit 0; with it cleared, the Touch shows the switch off again | observed 2026-11-15 |
| 4 four-byte duration, 0 to 4294967295 | Sets `pwr.countdown_s` and the stored time left, even for an unchanged value. It never starts a countdown and never changes the control or the tick phase. | decoded |
| 5 | Energy reset. It is not an unbind | observed |
| 8 | Credential record, same policy as above | inferred |

The 60-byte payload is `AA 01 3C`, these bytes, the CRC low byte first, and `5A A5`: exactly 67 bytes.
Byte 0 is the meter status word projection `((m >> 8) & 6) | ((m >> 7) & 1)`; it is not the relay bit.
Bytes 1 to 16 are the current station IPv4 text in a NUL-padded field. While the station is not
connected the field is all zero, not `0.0.0.0` and not the last address. The stock builders kept the last
address after a disconnect, so the Touch showed an address the PWR no longer held; this firmware does not. Bytes 20 to 39 are voltage, current, active power, live energy in kWh, and
mains frequency as little-endian float32. The stock gate zeros voltage, current, power, and energy unless
frequency is 45 to 65 Hz and voltage is at least 10 V; a current below 0.01 A zeros current and power.
A field that is 3 s or older reads 0, the same as a field that was never read. Byte 40 is the live relay GPIO7 level (1 when the level is not 1). Byte 41 is the auto power-off gate.
Byte 42 is the raw stored control 0..3, with no OTA remap. Byte 43 is the live USB1 GPIO18 level (1 when
the level is 1). Byte 44 is the stored follow flag. Bytes 48 and 49 are the raw cmd 3 limits. Bytes 52 to
55 are the duration and bytes 56 to 59 the stored time left, both little-endian u32 seconds. Bytes 17 to
19, 45 to 47, and 50 to 51 are zero. The frame carries no lockout, trip, persistence, or channel conflict
bit. An unavailable or non-finite value is zero in the frame and null in HTTP and Home Assistant. A TX
failure never rolls back a command, and no command acknowledgement exists: the next poll shows the
accepted state.

When the countdown reaches zero, the relay goes off, the control becomes 0, and `pwr.auto_off` is cleared
and saved; the change group `power` shows in the event log, not as an API answer. The countdown unit is
seconds. A duration write from any source sets the duration and the time left; it does not restart,
stop, or pause the control. A repeated start does not reload the time left. An HTTP contact changes no
countdown state.

### Touch HTTP fallback

The Touch sends each command over ESP-NOW and over HTTP, so that it can reach the PWR when its Wi-Fi channel and the
ESP-NOW channel differ. About once per minute it sends `POST /cmd` and then `GET /get_power` (observed 2026-11-15, firmware
0.1.7). One command was received only over HTTP; before these routes the firmware answered `405` and the command was lost.

- `POST /cmd`: the whole request body is read into one zeroed static 4096-byte area, outside the HTTP task
  stack. A body up to 4096 bytes is passed complete; the parser handler length is `(uint8_t)content_len`,
  so a longer body of 265 bytes parses as its low 9 bytes, as the stock decoder does. A body above 4096
  bytes is drained without dispatch. The frame goes to the power owner through the one ordered event ring
  and takes the same path as an ESP-NOW frame: the same action mapping, source `touch`, OTA gate, trip
  lockout, countdown rules, cmd 3 RAM limits, and event-log lines. The reply is `200 text/html` with
  `pwr_ok` only when the stock handler result is 0 after the action was applied. An unchanged accepted setting and an ignored selector above
  4 or countdown above 3 also answer `pwr_ok`. `pwr_failed` is the reply for a malformed frame, a command
  without an HTTP handler (1, 6, 7), an authorized refusal (OTA or trip lockout), an oversize body, or an
  owner that does not run. The reply waits for the owner to apply the action. If the caller's transport
  wait ends first, the reply is `pwr_failed` and the admitted action stays queued. Neither reply carries a cache header. A receive timeout answers the exact stock
  `408 Request Timeout` `text/plain` body `Server closed this connection` and closes the session; any
  other receive failure closes it without a response. A wrong method answers the exact stock `405`
  `text/plain` body `Specified method is invalid for this resource` and closes.
- A command that the other transport applied less than 500 ms before is not applied again. The request
  answers `pwr_ok`, changes nothing, and logs the diagnostic `ignored: duplicate of the other transport`.
  The key is the command number, the declared length, and the two CRC bytes. A status poll is never a
  duplicate, and a frame that the handler refuses is never stored.
- `POST /cmd` and `GET /get_power` work also when the ESP-NOW adapter did not start. `power.touch.state` stays
  `disabled` with the transport error, and the commands, the pause, and `reachable` still work over HTTP.
- An HTTP contact is presence, not an ESP-NOW link. It does not change `power.touch.state`, does not refresh
  `last_rx_s`, does not create or replace the peer, and sends no ESP-NOW message. It keeps `reachable` true for 180 s
  after the last contact. It changes no countdown state. It works with or without a bound peer.
- `GET /get_power`: exactly three headers (`200 OK`, `Content-Type: application/octet-stream`,
  `Content-Length: 67`) and the cmd 1 status frame, with no `Cache-Control`, `Connection`, `Server`, `Date`,
  or chunked encoding. The frame comes from the owner's ordered status barrier, so it includes every Touch
  mutation admitted before the request. Before the owner runs, a zero/default 67-byte frame is served
  rather than an error. A request from the learned Touch HTTP address is also an HTTP contact; it is
  applied before the frame is built.

There is no authentication on these routes, as on every route of this firmware.

### Failure semantics

| Failure | Result |
|---|---|
| ESP-NOW or the peer install fails | `error` is the transport text. Relay and protection are not affected. `touch_bind_start` and `touch_unbind` answer `503`. The HTTP fallback keeps working: `/cmd` and `/get_power` are served, `reachable` follows the HTTP contacts from the learned address, and a Touch countdown runs while a contact is inside the 180 s window. The Touch link makes one start attempt per boot, so a restart of the device makes a new attempt. |
| Receive queue full | The new message is dropped and counted. The owner logs one throttled notice. |
| Unknown or malformed message | No effect. A throttled serial line and at most one event-log notice per class every 5 s. A command number above 8 is a malformed frame and `POST /cmd` answers `pwr_failed`. Raw records and credentials are never printed. |
| Channel conflict | The station stays on its channel. The firmware never repins or drops a connected station for the Touch link. `channel_conflict` is true, the Touch link can become `lost`, and HTTP contacts from the learned address keep the Touch reachable and its countdown running. |
| OTA | Touch output commands and every Touch action that changes a setting, the countdown, a limit, or the energy total are refused. Polls, status replies, and link supervision continue. |

## Energy

The energy value follows one rule: every client reports the one live total.

- `power.meter.energy_kwh` is the live RAM total in kWh, the same value the Touch status frame byte 32
  carries, and only while energy counting is on and the record is readable. The committed total is a
  persistence checkpoint, not a client value.
- The firmware counts with the HLW8110 `Energy_PA` register as a free-running 24-bit counter. The stock
  EMUCON2 value `0x046D` sets `EPA_CA`, so a read does not clear it (datasheet EMUCON2 bit 10; bench
  confirmation still open, gap G16). The first read after every meter init, including a recovery after a
  silent chip, only sets a new baseline and adds nothing. A step of the counter backward by 2^23 or more
  (the chip subtracts reverse or noise pulses with Pmode 00) adds nothing and moves the baseline.
- During startup or recovery, the value is null until the meter initializes and enables counting.
- The energy formula assumes HFConst 0x1000, the chip default. The meter reads register 0x02 at each init.
  Another value turns energy counting off and logs an error; the meter and protection stay in service and
  `energy_kwh` is null.
- When the stored record is unreadable, the value is null. An explicit `energy_reset` repairs the
  record and the live value becomes `0`. The firmware does not silently reset a corrupt record.
- The record is written when at least 60 s passed since the last success and the RAM total is at
  least 10 Wh above the committed total, or when it is above at all and 30 minutes passed. One extra
  write happens before an OTA reboot.
- An explicit reset zeroes the live value at once. A failed reset keeps reporting `persist_failed` and
  retries the zero record.
- A failed checkpoint write keeps the previous stored value and retries on a later check. Clients still
  see the live total. Flash attempts are limited to at most one per minute.

## Relay persistence

The relay state lives in the `psfw` key `relay_last`.

- A missing or unreadable `relay_last` means off. An unreadable record logs a warning.
- A change to off drives the GPIO off first, then commits the off record before the command result.
  A failed write still switches off, sets `power.relay_persist_ok` false, and retries every 5 s. Until
  a retry succeeds, a crash or power cut can restore on (gap G18).
- A change to on drives the GPIO on, then commits the on record after 5 s without a further change.
  A crash inside those 5 s restores off. A failed on write retries every 5 s while the relay is on.
- A later off or a trip cancels a pending on write. A stale completion cannot overwrite a newer value.
- Safe mode and the early output initialization never write the record.
- A stored lockout overrides every `relay_boot` value.

## Lockout

A trip switches the relay off, latches the check, value, unit, and uptime in RAM, increments a trip
generation, discards ON commands admitted before the trip, and cancels the countdown. It then writes
`relay_last` off and the versioned `protect_trip` record. A failed write sets `protect.persist_ok`
false and retries every 5 s for that generation.

At boot, a valid lockout record blocks `relay_boot` `on` and `last`. A missing record means no
lockout. An unreadable, malformed, or unsupported-version record is fail-closed: it blocks the
outputs and reports P4. An explicit on command admitted after the trip from the web API, Home
Assistant, the logical button, or the Touch clears the latch and the record and switches the
relay on. The event log names the source. No automatic path clears a lockout.

Gap G21 remains: a power cut between the relay switching off and the lockout write, or a failed
write, leaves no record. Do not claim that a lockout survives every abrupt power cut.

## OTA gate

`POST /ota` accepts a raw app image with `OTA-Type: ota_fw`. The first 112 bytes must belong to
`panda_pwr_open`, or to the stock project `panda_pwr` or `espnow_example`. The `inactive.is_stock`
member of `/api/info` uses the same two stock names. The image must be for
ESP32-C2, a compatible chip revision, and at most `0x140000` bytes. A refused image answers `400`
before anything is written. A pending restart rejects an upload with `409`. A successful write answers `200 {"ok":true,"restart_ms":1500}` and
restarts into the other slot.

While an upload runs:

- The request applies in arrival order. An output command admitted before `POST /ota` still applies
  first; a command admitted after it answers `409`. The request has its own ring slot, so a full
  ordinary ring does not lose it.
- Every extension command except `protect_trip` and `protect_profile_reset` answers `409`. This
  includes `relay_set`, `usb1_set`, `follow_set`, `auto_off_set`, `countdown_start`,
  `countdown_cancel`, and `energy_reset`. A protection trip and a profile reset still work. A relay
  off request does not pass the gate either; use a protection trip or the emergency button. The
  admission check is the owner's one OTA state, read when the event is applied; Touch actions use
  the same state.
- A settings patch that changes `usb1_follow`, `auto_off`, `countdown_s`, or `relay_boot` answers
  `409` with `ota: output settings cannot change during an update`. A patch that changes only
  protection limits or other settings passes.
- A running countdown pauses with reason `ota` and resumes only if the upload fails. A successful
  upload reboots, and the new boot applies `relay_boot`.
- The start writes `relay_last` and one energy checkpoint. A failed write is logged and does not
  stop the upload.
- A failed or interrupted upload clears the gate, and Wi-Fi and the API answer again.

A protection trip during an upload is subject to the same lockout rules. A trip test on a live load
is not part of phase 3.

## Web UI

`GET /` serves one offline page (about 66 KB gzip at the time of writing; the build fails above 98,304 bytes).
The page guards its routes by `GET /api/info` `features`, never by the product name:

| Feature | Screens |
|---|---|
| `power` true | Power (`#power`), Home Assistant, Settings, and the PWR setup wizard. |
| `touch` true | The Panda Touch group of Settings and the Panda Touch status row of Power. It does not depend on the link state, so a lost link can still be unbound. |
| `light` true | The light Status, Lights, Home Assistant, Settings, and the light setup wizard. A PWR never sends it. |

The page uses only the routes of this document: `GET /api/info`, `/api/state`, `/api/settings`, `/api/log`,
`/api/power/history`, `/api/wifi/scan`, `POST /api/settings`, `POST /api/command`, `POST /ota`, and `GET /ws`.
It sends no light or printer request. A `202` is shown as pending and is never replayed. After a transport
error or a `503` it reads `GET /api/state`, because an output can already have changed.

### Power page

The Power tab opens a page titled **Power** (the title is for screen readers), with the same shell as the light product and no
Beacon. The header stays at the top of the screen and holds **Emergency off** on every screen (see below). The header brand shows
the power icon and a status light dot that mirrors `power.indicator`; a hollow ring shows while the device does not answer, except
on the page that runs a firmware update, which keeps the update light while it uploads and waits for the restart (see `indicator`).
A firmware without `indicator` shows the icon alone. The page opens with the protection notes, then the console (the energy flow
map docked on the hero), then **Auto power-off** and **Usage**, then the status rows. From 900 px Auto power-off and Usage sit in
two columns.

- **Emergency off.** A button in the header on every screen, setup included. The first press arms it for 3 s: it reads **Switch
  off AC output**, a bar drains along its edge, and a screen reader hears the prompt. A second press within 3 s sends `protect_trip`. Blur,
  Escape, or the timeout disarms it. It is disabled while a lockout holds the AC output off. A pending or failed command shows in
  a toast.
- **Energy flow.** **Mains** with the voltage and frequency, the hub with the product name and the status light (with words only for a firmware update and the hotspot without
  Wi-Fi, because the page states the other lights elsewhere), and
  three outputs: **AC output** and **USB1** are switches that show only the reported state; a running command shows a spinner,
  and the node does not change before the next state. Switching the AC output off sends `relay_set` on one press only while
  `power.meter` is valid with `power_w` exactly 0 and the reading, counted from its `age_s` and the arrival of the document, is
  under 3 s old. Otherwise the first press arms the node for 5 s: it reads **Press again**, a line under the map states and
  announces the load, and only a second press sends the command. The timeout, Escape, blur, a press elsewhere, a hidden page, a
  lost connection, or a change of the relay, lockout, or trip disarms it. Unlike Emergency off, this latches no lockout.
  Switching the AC output on during a lockout asks first, and the page sends nothing when the connection, the relay, the lockout,
  or the trip changes while the question is open. During a lockout the AC output branch is red with a broken wire. USB1 reads
  **Follows AC output** and refuses a press while **USB1 follows AC output** is on. **USB2** reads **Always on**. A wire is lit
  while its output is energized; the wires of the AC output flow while it reports a valid load of 1 W or more, because only the
  AC output is metered. The status lines of a pending or failed command sit at the top of the hero.
- **Hero.** A line with the age of the oldest reading while a reading is stale or missing, **AC output on** or **AC output off** (**Protection
  tripped** during a lockout) beside the live power in W, and a load bar against the lowest configured limit when the overpower
  or the sustained-load limit is on. The bar ends at the limit, with the load in percent at its left and the limit in W at its
  right. An overload fills the bar and keeps its percentage. An invalid reading draws no bar. While the device does not answer, the state word reads Last known and the values dim.
- **Auto power-off.** The switch, which saves at once. While it is off and the countdown is idle, only the switch and the Panda
  Touch limits show. Otherwise the countdown shows the state word (Idle, Running, or Paused), the time
  left in tabular digits with a draining bar, the clock time when the AC output switches off while it ticks, and the hint that
  the countdown requires Auto power-off while the gate holds it. A frozen countdown keeps its stored time on screen; it never
  counts down visually, and its digits dim. An idle countdown shows its duration in hours, minutes, and seconds without a bar. The presets **15 min**, **30 min**, **1 h**, and **2 h** save `countdown_s` and work
  only while the countdown is idle. **Start countdown** or **Resume countdown** send `countdown_start` without `seconds`;
  **Pause countdown** and **Cancel countdown** show while one runs or pauses. With the `touch` feature, a row states the
  `power.touch_limits` that the Panda Touch checks before it starts the countdown: each limit as Below N °C, Off, or Unknown
  while it is null.
- **Usage.** **Current**, **Energy**, the 60 s power graph with the peak and the 1-minute average of the profile and a dashed
  limit line when the limit is near the readings, and a small **Reset energy** button with a confirm dialog. An unavailable
  energy total adds a hint that names the reset as the repair.
- **Status rows.** **Protection** (both limits, or Protection tripped during a lockout) and, with the `touch` feature, **Panda
  Touch** (the link state and the age of the last message). Each opens its group in Settings.

### Device settings page

The Settings tab opens **Device settings**. Each group is a collapsible section whose summary shows the group name
and a one-line current value; every group starts collapsed, except a group that holds a waiting change or a visible
error, and a deep link opens its group and moves the focus to the heading. The page reads the settings again every 5 s
while it shows, so a change from Home Assistant or the Touch appears without a reload. The power product shows:

- **Wi-Fi.**
- **Protection.** A scale of the live power with a tick for each enabled limit and the recorded peak, and a line that states
  the power now, the peak, and the 1-minute average. Then **Overpower limit** with the limit in W and the **Overpower time** in
  s, **Sustained-load limit** with the limit in W and the **Sustained-load time** in min, and **Shut off on meter failure**,
  which switches the AC output off after 30 s without valid meter readings. Each row has a hint; the time hints name the longest time above the
  limit. One save line covers the group, with the Changed elsewhere and Reload behavior. Below it sits a small **Reset profile**
  button with its status line.
- **Output behavior.** The **USB1 follows AC output** switch and the **AC output after restart** select with Off, On, and
  **Last state**. Each row keeps its own status line for a pending or failed command.
- **Panda Touch.** Shown while the `touch` feature is on. It reports the link state and the last message, offers **Pair Touch**
  with its 20 s window hint, and **Unpair** with a confirm dialog. There is no channel-priority choice: the radio follows the
  network, and the Touch record's channel is applied once when a bind completes.
- **Hotspot**, **Network name**, **Appearance and language**, **Firmware**, **Settings file**, the event log, and **Restart or
  reset**.

It has no Light data source, no LED strip group, and no Reset lighting button; Factory reset keeps its danger look and its
confirm text names the power settings.

### Setup wizard

The wizard has four stages: language, Wi-Fi, Home Assistant (optional), and finish. It has no printer or light
stage. It saves Wi-Fi with `{"wifi":{...}}` and the broker with `{"ha":{...}}`, never with a `source` member.
**Finish** sends `{"device":{"setup_done":true}}` and waits for the answer. The flag is stored on the device, not
in the browser, so a reload or a restart keeps the setup done. A failed save keeps the wizard on Finish.

`setup_done` decides the hotspot. With `wifi.ap_mode` `auto`, a saved network, and `setup_done` true, the next
boot starts in station mode with no hotspot and joins at once. While `setup_done` is false, the hotspot stays on
and a background join waits until the hotspot has had no client for 30 s. After a join, a completed auto setup
keeps the hotspot while a client is on it and for 30 s after the address, then turns it off. Reconnect to the
station address of the device after that. `ap_mode` `always`, `ap_mode` `off`, no saved network, a running bind
window, and a Touch channel conflict are exceptions. The Touch can save a network on the first bind but never
sets `setup_done`, so the wizard resumes at Home Assistant when the station is already connected.

### Development mock

`python3 ui/devserver.py --product pwr` serves the built page and fakes this API in memory, with the settings
rules, the change groups, the family rejections, and the command statuses 200, 202, 400, 404, 409, and 503.
`--setup` starts a fresh device. `--pwr-scenario` selects a fixture (for example `tripped`, `touch-lost`,
`pending`, or `ota`), and `--pwr-safe-mode` serves the recovery fixture. The fixtures are not API routes. The mock models
the route table and the status semantics only: it does not model the radio, the meter, or any hardware timing.

## Not implemented

- Bench confirmation of the exact Touch countdown timing against a real Touch and of the button level on GPIO10
  (gap G12). The canonical countdown model itself is host-tested. The button has no API: a short press toggles the
  relay, a two-second hold starts the Touch bind window (or unbinds when linked), and a hold over 10 s opens the
  hotspot until restart (DESIGN section 6.6).
- Hardware confirmation of the status LED (gap G1): the pin, bus, and encoding are decoded from the stock image, and the colour order and part are inferred.
- Bench confirmation of energy counting (gap G16): the datasheet says the counter is free-running, but no device has run it.
- USB recovery. The install package has no USB file or procedure.

## Limits and non-guarantees

- Phases 3 and 4 have no hardware result. The relay and USB1 behavior, the meter wiring, and the protection
  timing are unverified on a device.
- The firmware protection is a backup to the breaker, the printer and heater protections, and a
  smoke alarm. It is not a fire-safety certification. It samples once per second and cannot clear a
  short circuit.
- Keep every mains load disconnected until gap G2 passes. G2 checks that the relay stays open
  through power-on, EN reset, software reset, watchdog reset, ROM startup, and early app startup.
