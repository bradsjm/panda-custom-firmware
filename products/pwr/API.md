# Panda PWR API

**Scope.** This is the wire contract of the experimental `pwr` product: an ESP32-C2 Panda PWR with
the shared core and the power extension. It covers the HTTP routes, the settings document, the state
document, the WebSocket messages, the commands, and the Home Assistant entities.

This contract does not apply to `status` or `jetpack_v2`. Their contract is
[`../../docs/API.md`](../../docs/API.md). Do not send light or printer settings to a PWR, and do not
send `pwr` settings to a light product.

Phase 4 adds the Panda Touch ESP-NOW link to the phase 3 API and Home Assistant interface. Phase 5 serves
the shared web UI at `/` in normal mode: a Power page with the protection settings, the shared Wi-Fi, Home
Assistant, and device settings, and a PWR setup wizard. The API itself is unchanged. The firmware has no
a button on GPIO10 and the status LED, which have no API. The built firmware has not run on a PWR. See [`README.md`](README.md)
for the source map and the phase status, and [`DESIGN.md`](DESIGN.md) for the design and the safety gaps.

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

The normal server registers these routes. The method and path are exact.

| Method and path | Purpose |
|---|---|
| `GET /` | The shared gzip web UI (`Content-Encoding: gzip`), the same file that the light products serve. In safe mode: the small recovery page. |
| `GET /ws` | WebSocket. Sends `state` and `log` messages. |
| `POST /ota` | Raw app image with `OTA-Type: ota_fw`. See "OTA gate". |
| `GET /api/info` | Product, version, project, build, chip, running slot, inactive slot, web counters, and the features object. |
| `GET /api/state` | State document. |
| `GET /api/settings` | Settings document without credentials. `?credentials=1` includes the secret fields. |
| `POST /api/settings` | Sparse settings patch. |
| `POST /api/command` | One power or shared command. |
| `GET /api/wifi/scan` | `{"busy":false,"networks":[{"ssid":"...","rssi":-52,"secure":true}]}` |
| `GET /api/log` | The shared event log. |
| `GET /generate_204`, `/gen_204`, `/hotspot-detect.html`, `/connecttest.txt`, `/ncsi.txt` | `302` to `/` while the hotspot is on. |
| `GET /api/*`, other unknown paths | JSON `404` for an `/api/` path; the captive redirect or HTML `404` otherwise. |

These routes are absent and answer JSON `404 {"ok":false,"error":"unknown API path"}`:
`/api/printers`, `/api/audio`, `/api/diagnostics`, and `/api/diagnostics/flash`. These stock routes
are absent too: `/set`, `/get_power`, `/cmd`, `/update_ele_data`, `/get_state`, `/getaplist`, and
`/config`. There is no stock fallback.

`GET /` serves the one gzip UI bundle that the light products embed too. The page reads `GET /api/info` and
shows the screens that `features` allows: with `power` true it shows Power, Home Assistant, and Settings, with
no light, printer, music, or strip screen. See "Web UI". The page needs no other asset and no network access.

### Safe mode

Safe mode keeps its existing restricted route table:

| Method and path | Safe-mode behavior |
|---|---|
| `GET /` | The small recovery page, with the safe-mode reason. |
| `GET /api/info` | The normal document with `"safe_mode":true`. |
| `POST /ota` | Same contract as in normal mode. |
| `POST /api/command` | Only `restart` and `boot_inactive` work. Every other name answers `400 {"ok":false,"error":"not available in safe mode"}`. |
| Captive probes | Same redirects as in normal mode. |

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
    "auto_off_bed_c": 0,
    "auto_off_nozzle_c": 0,
    "touch": { "link_priority": "wifi" },
    "protect": {
      "limit_w": null,
      "limit_s": 30,
      "sustained_w": null,
      "sustained_min": 20,
      "meter_fail_off": false,
      "meter_fail_min": 10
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
| `pwr.countdown_s` | integer 1..86400 | `60` |
| `pwr.auto_off_bed_c`, `pwr.auto_off_nozzle_c` | integer 0..127 | `0` |
| `pwr.touch.link_priority` | `"wifi"`, `"touch"` | `"wifi"` |
| `pwr.protect.limit_w`, `pwr.protect.sustained_w` | `null` (off), or a finite number 10..3000 | `null` |
| `pwr.protect.limit_s` | integer 5..600 | `30` |
| `pwr.protect.sustained_min` | integer 1..240 | `20` |
| `pwr.protect.meter_fail_off` | bool | `false` |
| `pwr.protect.meter_fail_min` | integer 1..120 | `10` |

Reject wrong types, a fraction for an integer field, NaN, infinity, an unknown enum value, and a
malformed section. The whole patch is atomic: a rejected patch changes no setting and no output.

`pwr.touch.link_priority` decides what happens when the saved Wi-Fi network and the Touch link need
different radio channels. A bound Touch peer keeps its stored channel. With `wifi`, a station on another
channel stays connected, the conflict is reported, and the Touch link can be lost. With `touch`, the
station does not join an access point off the Touch channel, and the radio stays on that channel. The
setup hotspot shares the held channel. A change of the setting takes effect at once and keeps the peer.
It never erases the saved network or forces the hotspot on.

`pwr.auto_off` and the two `auto_off_*_c` limits are stored and echoed. The PWR does not act on them.
They do not start a countdown. A countdown starts only from an explicit command.

### Change groups

`POST /api/settings` answers `200 {"ok":true,"changed":[...]}`. The power groups are `device`,
`wifi`, `ha`, `power`, and `touch`. `power` covers every `pwr` field except the Touch preference.
`touch` covers only `pwr.touch.link_priority`. Light group names do not appear.

### Family rejection

A power build rejects a root `light`, `source`, or `printer` member, even when the value is null or
empty:

```json
{"ok":false,"error":"light is not a setting of this product"}
```

The status is `400`, and the patch changes nothing. The message uses the rejected key. Unknown root
members other than these are ignored, as in the shared codec.

A stored record with a light member is rejected at load and falls back to the defaults without
erasing the record. A light build rejects `pwr` in the same way; see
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
shared `uptime_s`, `wifi`, `ha`, `setup_done`, `log_seq`, and `power` members. It has no `printer` or
`light` member.

```json
{
  "uptime_s": 1234,
  "power": {
    "relay": false,
    "usb1": false,
    "usb1_follow": false,
    "auto_off": false,
    "countdown": "idle",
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
      "error": ""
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
    "relay_persist_ok": true
  },
  "wifi": {"configured": false, "connected": false, "ssid": "", "ip": "", "rssi": 0,
           "since_s": null, "error": "", "ap_on": true, "ap_ip": "192.168.254.1",
           "ap_ssid": "PandaPWR-XXXX"},
  "ha": {"enabled": false, "connected": false, "error": "", "base": "panda_pwr/<mac12>"},
  "setup_done": false,
  "log_seq": 4
}
```

### Power fields

| Field | Meaning |
|---|---|
| `relay`, `usb1` | Current output levels. `false` is off. |
| `usb1_follow` | The stored follow setting. When true, USB1 equals the relay and a direct USB1 command answers `409`. |
| `auto_off` | The stored auto power-off setting. It is an echo only. |
| `countdown` | `idle`, `running`, or `paused`. |
| `countdown_left_s` | Whole seconds left, rounded up, while running or paused. `null` when idle. |
| `relay_persist_ok` | Last member of the `power` object. `false` while a failed off write of `relay_last` is still being retried. See "Relay persistence". |
| `protect.persist_ok` | `false` while a lockout write or delete is still being retried. |
| `protect.lockout` | `true` while a trip is latched. |
| `protect.trip` | `null`, or `{"check":"P1","value":1234,"unit":"W","uptime_s":5678}`. |
| `protect.alerts` | `[]`, `["welded_relay"]`, or `["meter_fail"]`. These alerts cannot be active together in phase 3. |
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
| `energy_kwh` | Committed energy total in kWh, or `null`. See "Energy". |

A value is fresh for less than 3 s after its last good read. The aggregate `valid` is false when any
of the four is stale. A measured zero is reported as `0`, not `null`. A malformed frame, a checksum
error, or a failed read invalidates the affected values; it does not produce zero.

### Countdown

`countdown_start` sets `running`. The remaining time decreases only while no pause reason is active.
A pause reason is `ota`, `touch_lost`, or `touch_cmd`. The two Touch reasons pause only a countdown that
the Touch started. The Touch starts, pauses, resumes, and cancels its own countdown with cmd 2 selector 2 (see "Panda
Touch link", gap G22). A countdown from the API or Home Assistant ignores both Touch reasons. Relay-off
cancels a running countdown. An explicit countdown cancel returns to `idle`. A countdown that reaches
zero switches the relay off and reports `idle` with `countdown_left_s` null.

### Trip and profile

`protect.trip.check` is `P1`, `P1b`, `P2`, `P4`, `P7`, or `P8`. `unit` is `W`, `A`, `s`, or `none`.
A P4 record that cannot be read is a lockout with `value` null and `unit` `none`; the cause is unknown. A P7 trip has `value` null and `unit` `none`.
The trip stays in the state while it is latched. An explicit relay-on command clears it and reports
the clearing source in the event log.

Numbers are rounded for the wire: voltage 0.1 V, current 0.001 A, power 0.1 W, frequency
0.01 Hz, energy 0.000001 kWh, and age 0.1 s. The profile rounds peak 0.1 W, `above_limit_s` 0.1 s,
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
must be at most 1 KiB. The command is admitted to the power owner with a 400 ms start deadline. HTTP
waits at most 500 ms for a result.

| `cmd` | Payload | Result |
|---|---|---|
| `relay_set` | `{"on":true\|false}` required | Switches the relay. `off` cancels a running countdown. `on` clears a latched trip and switches on. |
| `usb1_set` | `{"on":true\|false}` required | Switches USB1. Answers `409` while `usb1_follow` is on. |
| `follow_set` | `{"on":true\|false}` required | Saves `pwr.usb1_follow`. Answers `409` during an OTA. |
| `auto_off_set` | `{"on":true\|false}` required | Saves `pwr.auto_off`. The value is stored only. Answers `409` during an OTA. |
| `countdown_start` | `{"seconds":1..86400}` required | Starts or restarts the countdown. A missing, fractional, non-number, or out-of-range `seconds` answers `400`. Answers `409` while the relay is off or an OTA runs. The HA `start_countdown` button uses `pwr.countdown_s`. |
| `countdown_cancel` | none | Returns the countdown to `idle`. |
| `energy_reset` | none | Commits zero as the energy total. Answers `409` during an OTA and `503` with `persist_failed` when the zero write fails. |
| `protect_trip` | none | Emergency off. Latches P7 like an automatic trip. It bypasses the queue, so it works during an OTA and with a full queue. |
| `protect_profile_reset` | none | Clears the RAM profile. It works during an OTA. |
| `touch_bind_start` | none | Opens the Touch bind window (120 s when the station is up and kept on its channel, 15 s per legal channel when it is not, 195 s for 13 channels) and answers `200` when the owner accepts it, not when pairing succeeds. A window that is already open stays as it is and answers `200` without a longer deadline. Answers `409` during an OTA and `503` when the Touch link is not running or a peer install is in flight. |
| `touch_unbind` | none | Sends one best-effort unbind message to the peer, removes the peers, erases the stored peer record, and releases the radio channel. Answers `200` when the Touch is unbound and no record remains, including when nothing was bound. Answers `503` when the runtime is unbound but the record removal failed, with the text that a restart can restore the old peer. Answers `409` during an OTA. |

`on` must be a boolean. Otherwise the command answers `400` with `on must be true or false`.
`seconds` must be a whole number from 1 to 86400. Otherwise the command answers `400` with
`seconds must be a whole number from 1 to 86400`. A malformed document answers `400` with
`invalid JSON`. A document without a string `cmd` answers `400` with `missing cmd field`.

A Touch command answers `202` only when the owner still executes it after 500 ms, `503` for an owner or
transport that is not available, a full queue, or an expired request, and `400` in safe mode. Any
unknown name answers `404 {"ok":false,"error":"unknown command"}`.

The shared commands `restart`, `boot_inactive`, `wifi_scan`, `wifi_retry`, `log_clear`, and
`factory_reset` keep their core behavior. `factory_reset` deletes only the settings record. The
`relay_last`, `energy`, and `protect_trip` records survive, so it does not clear a lockout or the
energy total. A factory reset during an OTA answers `409`.

### Statuses

| Status | Body | Meaning |
|---|---|---|
| `200` | `{"ok":true}` | The command completed. |
| `202` | `{"ok":true,"pending":true}` | The command started but did not complete within 500 ms. It continues. A later state message shows the result. |
| `400` | `{"ok":false,"error":"..."}` | Bad input: malformed JSON, a missing `cmd`, a wrong payload type, or a value out of range. Safe mode also answers `400 {"ok":false,"error":"not available in safe mode"}` for a command other than `restart` or `boot_inactive`. |
| `404` | `{"ok":false,"error":"unknown command"}` | Unknown or deferred command name. |
| `409` | `{"ok":false,"error":"..."}` | A conflict: `USB1 follows the relay (usb1_follow is on)`, `a firmware update is running`, or `the relay is off` for a countdown start. |
| `503` | `{"ok":false,"error":"..."}` | Nothing changed or the result is not durable. The text is one of `busy, nothing changed`, `busy, the command expired before it started, nothing changed`, `a protection trip came first, nothing changed`, `power control is not running`, or `persist_failed: the output changed but the record was not saved, retrying`. |

`202` is not a failure. Do not retry it. A `503` with `busy` or `expired` changed nothing; a later
state message is authoritative. A `503` with `persist_failed` already changed the output; the record
write is retried.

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

The power extension publishes 23 components, in this discovery order:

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
| `energy` | sensor, `total_increasing` | Energy | `power.meter.energy_kwh`, kWh | Unavailable while the value is null (an unreadable record, see "Energy") |
| `countdown_s` | number, config | Countdown duration | `config.countdown_s`, s | `<base>/countdown_s/set`, 1..86400 |
| `countdown_left` | sensor | Countdown remaining | `power.countdown_left_s`, s | None |
| `start_countdown` | button | Start countdown | None | `<base>/start_countdown/press` |
| `cancel_countdown` | button | Cancel countdown | None | `<base>/cancel_countdown/press` |
| `energy_reset` | button, config | Reset energy | None | `<base>/energy_reset/press` |
| `auto_off_bed_c` | number, config | Auto power-off bed limit | `config.auto_off_bed_c`, °C | `<base>/auto_off_bed_c/set`, 0..127 |
| `auto_off_nozzle_c` | number, config | Auto power-off nozzle limit | `config.auto_off_nozzle_c`, °C | `<base>/auto_off_nozzle_c/set`, 0..127 |
| `limit_w` | number, config | Overpower limit | `config.limit_w`, W | `<base>/limit_w/set`, 10..3000, or empty to disable |
| `sustained_w` | number, config | Sustained-load limit | `config.sustained_w`, W | `<base>/sustained_w/set`, 10..3000, or empty to disable |
| `limit_s` | number, config | Overpower time | `config.limit_s`, s | `<base>/limit_s/set`, 5..600 |
| `sustained_min` | number, config | Sustained-load time | `config.sustained_min`, min | `<base>/sustained_min/set`, 1..240 |
| `protect_tripped` | binary sensor, problem | Protection tripped | `power.protect.lockout` | Attributes: `check`, `value`, `unit`, `uptime_s`, `persist_ok` |
| `protect_alert` | sensor, diagnostic | Protection alert | First of `power.protect.alerts`, or `none` | Options: `none`, `welded_relay`, `meter_fail` |
| `protect_trip` | button | Emergency off | None | `<base>/protect_trip/press` |

`<base>` is `panda_pwr/<mac12>`. Every power entity also uses the device availability topic. The
`usb1` switch adds the condition that `usb1_follow` is false. The voltage, current, power, frequency,
and energy sensors add the condition that their own value is not null. An unavailable entity keeps
its last value in Home Assistant until the state changes again.

The 17 subscribed command topics are exact, with no wildcard:

```
<base>/relay/set
<base>/usb1/set
<base>/usb1_follow/set
<base>/auto_off/set
<base>/countdown_s/set
<base>/auto_off_bed_c/set
<base>/auto_off_nozzle_c/set
<base>/limit_w/set
<base>/sustained_w/set
<base>/limit_s/set
<base>/sustained_min/set
<base>/start_countdown/press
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
must be in range and whole for an integer entity. `limit_w` and `sustained_w` accept an empty payload
to disable the check (null). Any other payload is logged and ignored; it changes nothing.

Command messages are not retained. A retained message on a power command topic is ignored by the
core. Home Assistant has no reply channel: the next state message shows the result. A command that
the owner refuses is logged.

Number commands go through the settings admission gate. The settings write is debounced by the
existing 2 s flush. A change to an output setting during an OTA is refused.

### Home Assistant state document

The state topic publishes one document with three members:

```json
{
  "power": {"relay": false, "usb1": false, "usb1_follow": false, "auto_off": false,
            "countdown": "idle", "countdown_left_s": null,
            "meter": {"valid": false, "age_s": null, "voltage_v": null, "current_a": null,
                      "power_w": null, "energy_kwh": null, "frequency_hz": null},
            "touch": {"state": "disabled", "peer": null, "last_rx_s": null, "channel": null,
                      "wifi_channel": null, "channel_conflict": false, "persist_ok": true,
                      "error": ""},
            "protect": {"lockout": false, "trip": null, "alerts": [], "persist_ok": true,
                        "profile": {"peak_w": null, "above_limit_s": 0,
                                    "above_sustained_min": 0, "avg_1m_w": null}},
            "relay_persist_ok": true},
  "config": {"countdown_s": 60, "auto_off_bed_c": 0, "auto_off_nozzle_c": 0,
             "limit_w": null, "limit_s": 30, "sustained_w": null, "sustained_min": 20},
  "system": {"rssi": -52, "ip": "192.168.1.57", "uptime_s": 1234}
}
```

`power` is the same object as in `GET /api/state`. `config` is HA-only and supplies the number
entities with the stored settings. An unset `limit_w` or `sustained_w` is null, and its number entity
shows the unknown state. `system.rssi` is null while the station is down.

The discovery document has no removal stubs: every power entity exists in every source and every
mode, so the stub pass adds nothing and the second pass carries all 27 components.

The 27 components are the 23 of phase 3, then four appended Touch components: `touch_state` (a diagnostic
enum sensor of `power.touch.state`, with the channels, conflict, age, persistence flag, and error as
attributes), `touch_problem` (a diagnostic problem binary sensor, true for `lost`, a channel conflict, a
nonempty error, or a failed persistence), and the config buttons `touch_bind_start` and `touch_unbind`.
The light entities, identify, and printer input do not exist in this build. The restart button and the
shared Wi-Fi signal, IP address, and last-restart diagnostics remain.

## Panda Touch link

The Touch link is an ESP-NOW link on the radio channel of the station. It uses the fixed vendor key of the
stock firmware, which is the one approved exception to the no-encryption rule. Only the discovery
advertisement is plaintext. The link runs in the power owner task and never changes a relay or USB1 output
by itself: a Touch command goes through the same owner admission as an API command, with source `Touch`,
a 400 ms deadline from the message arrival, the trip epoch, and the OTA gate. Evidence labels below:
**verified** means seen with the clean-room emulator and a real Touch, **observed** means seen in recorded
traffic, **inferred** means a design choice or a static decode. The firmware has run on an ESP32-S3 bench build only, not on a PWR.

### State object

`power.touch` has these members, in this order:

| Member | Type | Meaning |
|---|---|---|
| `state` | string | `disabled`, `binding`, `hello`, `linked`, or `lost`. |
| `peer` | string or null | The selected peer address as lowercase colon-separated hex, for example `aa:bb:cc:dd:ee:ff`. During a replacement bind it keeps the old peer until the candidate is accepted. Kept in `lost`. Null after a runtime unbind. |
| `last_rx_s` | number or null | Age of the last admitted peer frame in seconds, rounded to 0.1. Null before any frame. It updates with each state publication. |
| `channel` | integer or null | The stored or runtime Touch channel. |
| `wifi_channel` | integer or null | The channel of the associated station. Null when it is not associated. |
| `channel_conflict` | bool | The Wi-Fi network and the Touch channel differ and cannot coexist. |
| `persist_ok` | bool | False while the current bind or unbind record operation is not durable. It describes the current request, not proof that no old peer record remains on flash. |
| `error` | string | Empty, or a stable text for a transport failure, a pending record write or erase, a channel conflict, or a lost link. |

`lost` means no admitted peer frame for 10 s. It is the supervision timer of this firmware, not a measured
Touch offline threshold. The Touch itself shows stale values, not an offline state. The link recovers on
the next admitted frame.

### Binding and unbinding

- `touch_bind_start` opens a bind window with one of two modes. If the station is up when it starts, the
  station stays connected, the radio does not change channel, and the firmware advertises on the station
  channel every 2 s for 120 s. Otherwise the radio steps through the legal channels of the country in
  the order 1, 6, 11, then the rest ascending. It dwells 15 s on each channel after the network manager
  confirmed it and advertises every 2 s. The window is the number of legal channels times 15 s (195 s for
  13). Stepping stops joins and scans, the setup hotspot follows the channel, so a browser or Home
  Assistant can disconnect, and Wi-Fi scans answer busy. These values replace the earlier 3 s dwell and
  120 s window, which failed on the bench: a person needs 10 s or more to accept the prompt on the Touch.
  Every message received while binding is logged at INFO with the admission result. No encrypted peer is
  installed during the window, so the reply of an already paired Touch is not dropped; a window that ends without
  a reply installs the previous peer again. A local unbind during a replacement window sends no unbind message.
  The first plaintext bind reply from a unicast peer on a legal channel is accepted. The peer address comes
  from the receive metadata. The stored channel is the channel of the reply.
- After the reply the firmware installs the encrypted peer, sends the hello (`04/04`), then the link-up
  pair (`05/05`, `08/05`) after the credentials or after 1 s, and persists the record. The Touch then polls
  about once per second and the firmware answers each poll with the 67-byte status frame. A window that
  ends without a reply restores the previous peer, or `disabled` without one. No automatic rediscovery
  follows. Moving the Touch to another channel needs a new bind window.
- The peer record is the eight-byte versioned blob `psfw/touch_peer`. A missing record means unbound. A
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
  logged. A stored network gives an event-log notice and nothing else.

### Messages and commands

An application message has a 12-byte envelope (type, sender state, recipient magic, sender class, flags,
destination, body length) and a body. The firmware accepts only the envelope shapes in the design, from the
selected peer, with the exact lengths. AA frames are `AA cmd n data CRC-low CRC-high 5A A5` with CRC-16/MODBUS,
low byte first (verified). A rejected message has no effect and does not refresh the link timer.

| Touch command | Firmware action | Evidence |
|---|---|---|
| 1 poll | Reply with the 67-byte status frame | verified |
| 2 selectors 0, 1, 3, 4 with 0 or 1 | `relay_set`, `auto_off_set`, `usb1_set`, `follow_set` | 0 to 3 verified, 4 inferred |
| 2 selector 2 value 1 | Start or resume a Touch-owned countdown of `countdown_s`. Needs `auto_off` on, else it is refused and logged. A running Touch countdown is not restarted, and an API or Home Assistant countdown stays untouched. | decoded, bench pending (G22) |
| 2 selector 2 value 3 | Pause the Touch-owned countdown (reason `touch_cmd`), keeping the remaining time | decoded, bench pending |
| 2 selector 2 value 0 or 2 | Cancel the Touch-owned countdown | decoded, bench pending |
| 2 selector 2 above 3 | Accepted and ignored | decoded |
| 2 selector 1 value 0 | Auto-off off. It also ends a Touch-owned countdown. | decoded |
| 3 index 0 or 1 | Bed or nozzle limit in degrees C: bits 1 to 7 of the value (the value shifted right by one) | observed |
| 3 with bit 0 set | Same as bit 0 clear: the limit is bits 1 to 7. Bit 0 is a per-channel flag of unknown use; it is ignored and stored nowhere, and the status frame echoes the limit with bit 0 clear | decoded |
| 4 four-byte duration, 1 to 86400 | Saves `pwr.countdown_s`. It never starts a countdown | verified examples |
| 5 | Energy reset. It is not an unbind | observed |
| 8 | Credential record, same policy as above | inferred |

The status frame holds the relay in bit 0 of byte 0, the station IPv4 text (`0.0.0.0` while the station is
down), voltage, current, power, energy, and frequency as little-endian float32, the relay, auto-off, mode,
USB1, and follow bytes, the two limits multiplied by 2, and the duration twice. Mode is 2 while a peer is
bound. An unavailable or non-finite value is zero in the frame and null in HTTP and Home Assistant. Energy
is the committed total in the frame, and zero while it is null. The frame carries no lockout, trip, persistence, or
channel conflict bit: the Touch cannot show them. An explicit Touch relay on after a trip clears the
lockout under the same rules as the API. A TX failure never rolls back a command, and no command
acknowledgement exists: the next poll shows the accepted state.

The Touch countdown control is decoded from the stock image and has no bench confirmation (gap G22). When a Touch-owned
countdown reaches zero, the relay goes off and `pwr.auto_off` is cleared and saved (stock parity); the change group
`power` shows in the event log, not as an API answer. The countdown unit is seconds here, while the stock counts 0.1 s
ticks, so the stock unit is an open bench item. The status frame is unchanged: it carries the duration twice and mode 2
while a peer is bound, and it does not show a running Touch countdown. The link loss pause (`touch_lost`) applies only to
a countdown that the Touch started.

### Failure semantics

| Failure | Result |
|---|---|
| ESP-NOW or the peer install fails | `error` is the transport text. Relay and protection are not affected. Commands answer `503`. |
| Receive queue full | The new message is dropped and counted. The owner logs one throttled notice. |
| Unknown or malformed message | No effect. A throttled serial line and at most one event-log notice per class every 5 s. Raw records and credentials are never printed. |
| Channel conflict, priority `wifi` | The station stays on its channel. `channel_conflict` is true and the Touch link can become `lost`. |
| Channel conflict, priority `touch` | The station does not join. The radio stays on the Touch channel. |
| OTA | Output commands from the Touch are refused. Polls, status replies, and link supervision continue. |

## Energy

The energy value follows one rule: report only a committed total that is readable and verified.

- `power.meter.energy_kwh` is the last successful commit of the `energy` record, in kWh, and only
  while energy counting is on and the record is readable. It is never the RAM total. A device with no
  record reports `0`.
- The firmware counts with the HLW8110 `Energy_PA` register as a free-running 24-bit counter. The stock
  EMUCON2 value `0x046D` sets `EPA_CA`, so a read does not clear it (datasheet EMUCON2 bit 10; bench
  confirmation still open, gap G16). The first read after every meter init, including a recovery after a
  silent chip, only sets a new baseline and adds nothing. A step of the counter backward by 2^23 or more
  (the chip subtracts reverse or noise pulses with Pmode 00) adds nothing and moves the baseline.
- The energy formula assumes HFConst 0x1000, the chip default. The meter reads register 0x02 at each init.
  Another value turns energy counting off and logs an error; the meter and protection stay in service and
  `energy_kwh` stays at the last committed total.
- When the stored record is unreadable, the value is null. An explicit `energy_reset` repairs the
  record and the value becomes `0`. The firmware does not silently reset a corrupt record.
- The record is written when at least 60 s passed since the last success and the RAM total is at
  least 10 Wh above the committed total, or when it is above at all and 30 minutes passed. One extra
  write happens before an OTA reboot.
- An explicit reset commits zero before it reports zero. A failed reset keeps the old value and
  reports `persist_failed`.
- A failed write keeps the old reported value and retries on a later check. Flash attempts are
  limited to at most one per minute.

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
before anything is written. A successful write answers `200 {"ok":true,"restart_ms":1500}` and
restarts into the other slot.

While an upload runs:

- Every extension command except `protect_trip` and `protect_profile_reset` answers `409`. This
  includes `relay_set`, `usb1_set`, `follow_set`, `auto_off_set`, `countdown_start`,
  `countdown_cancel`, and `energy_reset`. A protection trip and a profile reset still work. A relay
  off request does not pass the gate either; use a protection trip or the emergency button.
- A settings patch that changes `usb1_follow`, `auto_off`, or `relay_boot` answers `409` with
  `ota: output settings cannot change during an update`. A patch that changes only protection limits
  or other settings passes.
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
| `touch` true | The Touch panel inside Power. It does not depend on the link state, so a lost link can still be unbound. |
| `light` true | The light Status, Lights, Home Assistant, Settings, and the light setup wizard. A PWR never sends it. |

The page uses only the routes of this document: `GET /api/info`, `/api/state`, `/api/settings`, `/api/log`,
`/api/wifi/scan`, `POST /api/settings`, `POST /api/command`, `POST /ota`, and `GET /ws`. It sends no light or
printer request. A `202` is shown as pending and is never replayed. After a transport error or a `503` it
reads `GET /api/state`, because an output can already have changed.

### Power page

The Power tab opens a page titled **Power**, with the same shell as the light product and no Beacon. Its panels
come in this order: **Outputs**, **Meter**, **Countdown**, **Auto power-off**, **Protection**, then **Panda Touch**
when the device reports the `touch` feature.

- **Outputs.** A **Relay** switch, a **USB1** switch that is disabled while **USB1 follows relay** is on, the
  **USB1 follows relay** switch, and a **Relay after restart** select with Off, On, and **Last state**. Each row keeps
  its own status line for a pending or failed command.
- **Meter.** The live power reading with its freshness and the age of the oldest reading, then **Voltage**,
  **Current**, **Frequency**, and **Energy** facts and a small **Reset energy** button with a confirm dialog. An
  unavailable energy total adds a hint that names the reset as the repair.
- **Countdown.** The state line (Idle, Running, or Paused) with the time left while one runs, a **Duration** field in
  seconds with its error under it, **Start countdown** or **Restart countdown**, **Cancel countdown** while one runs,
  and **Save as default**. The hint under the state names what switches the relay off.
- **Auto power-off.** The switch, then the **Bed limit** and **Hotend limit** fields in °C. The fields and the switch
  use one save line: a primary **Save**, disabled until a field differs from the saved value, a **Discard** that shows
  only with a change, and the hint **Unsaved changes**. When the saved values change elsewhere during an edit, the
  hint reads **Changed elsewhere** in the warning color and **Reload** replaces Discard.
- **Protection.** **Overpower limit** with the limit in W and the **Overpower time** in s, **Sustained-load limit**
  with the limit in W and the **Sustained-load time** in min, and **Off on meter failure** with the meter failure time
  in min. Each row has a hint; the limit hints name the recorded peak and the longest time above the limit. One save
  line covers the group, with the same Changed elsewhere and Reload behavior. Below it sit a small **Reset profile**
  button and a danger **Emergency off** button, each with its own confirm dialog and status line.
- **Panda Touch.** Shown while the `touch` feature is on. It reports the link state and the last message, offers
  **Pair Touch** with its 195 s window hint, **Unpair** with a confirm dialog, and a **Channel priority** choice
  between Wi-Fi and Touch with the matching hint.

### Device settings page

The Settings tab opens **Device settings**. Each group is a collapsible section whose summary shows the group name
and a one-line current value; every group starts collapsed, except a group that holds a waiting change or a visible
error, and a deep link opens its group and moves the focus to the heading. The power product shows Wi-Fi, Hotspot, Network name, Appearance and language, Firmware, Settings file,
the event log under Advanced, and Restart or reset. It has no Light data source, no LED strip group, and no Reset
lighting button; Factory reset keeps its danger look and its confirm text names the power settings.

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

- Bench confirmation of the Touch countdown control (gap G22) and of the button level on GPIO10 (gap G12). The button
  has no API: a short press toggles the relay, a hold of 3 to 10 s opens the Touch bind window, and a hold over 10 s opens
  the hotspot until restart (DESIGN section 6.6).
- Hardware confirmation of the status LED (gap G1): the pin, bus, and encoding are decoded from the stock image, and the colour order and part are inferred.
- Bench confirmation of energy counting (gap G16): the datasheet says the counter is free-running, but no device has run it.
- USB recovery. The install package has no USB file or procedure.
- Hardware validation of any kind. Feasibility gate 1 has not run.

## Limits and non-guarantees

- Phases 3 and 4 have no hardware result. The relay and USB1 behavior, the meter wiring, and the protection
  timing are unverified on a device.
- The firmware protection is a backup to the breaker, the printer and heater protections, and a
  smoke alarm. It is not a fire-safety certification. It samples once per second and cannot clear a
  short circuit.
- Keep every mains load disconnected until gap G2 passes. G2 checks that the relay stays open
  through power-on, EN reset, software reset, watchdog reset, ROM startup, and early app startup.
