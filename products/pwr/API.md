# Panda PWR phase 3 API

**Scope.** This is the wire contract of the experimental `pwr` product: an ESP32-C2 Panda PWR with
the shared core and the power extension. It covers the HTTP routes, the settings document, the state
document, the WebSocket messages, the commands, and the Home Assistant entities.

This contract does not apply to `status` or `jetpack_v2`. Their contract is
[`../../docs/API.md`](../../docs/API.md). Do not send light or printer settings to a PWR, and do not
send `pwr` settings to a light product.

Phase 3 has an API and a Home Assistant interface only. It has no settings page, no setup wizard, no
Panda Touch link, no button input, no indicator light, and no power page. The root page is a
maintenance page. The firmware has not run on a PWR. See [`README.md`](README.md) for the source map
and the phase status, and [`DESIGN.md`](DESIGN.md) for the design and the safety gaps.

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
"features": {"light": false, "power": true, "touch": false}
```

Phase 3 sends `touch` false. Phase 4 changes it to true when the Touch link exists. The light
products send `light` true and the other two false.

## HTTP endpoints

The normal server registers these routes. The method and path are exact.

| Method and path | Purpose |
|---|---|
| `GET /` | Maintenance page: product, version, running slot, firmware upload, restart, and boot the other slot. It does not serve the light UI. |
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

`GET /` answers a maintenance page. It is not the light UI and it embeds no UI asset. It offers a
firmware upload, **Restart**, and **Boot other slot**, and it says that Wi-Fi, Home Assistant, and the
power settings use this API.

### Safe mode

Safe mode keeps its existing restricted route table:

| Method and path | Safe-mode behavior |
|---|---|
| `GET /` | The small recovery page, with the safe-mode reason. |
| `GET /api/info` | The normal document with `"safe_mode":true`. |
| `POST /ota` | Same contract as in normal mode. |
| `POST /api/command` | Only `restart` and `boot_inactive` work. Every other name answers `400 {"ok":false,"error":"not available in safe mode"}`. |
| Captive probes | Same redirects as in normal mode. |

Every other path, including `/api/state`, `/api/settings`, and `/ws`, answers JSON `404`. The power
owner does not start in safe mode. The outputs stay as the early initialization left them: relay off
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

`pwr.touch.link_priority` is stored and echoed for phase 4. Phase 3 has no Touch radio action, and the
Touch command names answer `404`.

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
    "touch": {"state": "disabled", "peer": null, "last_rx_s": null},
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
A pause reason is `ota` in phase 3; `touch_lost` and `touch_cmd` exist for phase 4. Relay-off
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

`on` must be a boolean. Otherwise the command answers `400` with `on must be true or false`.
`seconds` must be a whole number from 1 to 86400. Otherwise the command answers `400` with
`seconds must be a whole number from 1 to 86400`. A malformed document answers `400` with
`invalid JSON`. A document without a string `cmd` answers `400` with `missing cmd field`.

The deferred Touch names `touch_bind_start` and `touch_unbind` answer `404` in phase 3. Any unknown
name also answers `404 {"ok":false,"error":"unknown command"}`.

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
| `energy` | sensor, `total_increasing` | Energy | `power.meter.energy_kwh`, kWh | Unavailable while the value is null; it is null in phase 3 (G16) |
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

The 15 subscribed command topics are exact, with no wildcard:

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
```

The core adds `<base>/restart`. No printer, light, identify, logo, or Touch topic exists.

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
            "touch": {"state": "disabled", "peer": null, "last_rx_s": null},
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
mode, so the stub pass adds nothing and the second pass carries all 23 components.

The light entities, identify, printer input, and the Touch link do not exist in this build. The
restart button and the shared Wi-Fi signal, IP address, and last-restart diagnostics remain.

## Energy

The energy value follows one rule: report only a committed total that is readable and verified.

- `power.meter.energy_kwh` is the last successful commit of the `energy` record, in kWh, and only
  while energy counting is verified. It is never the RAM total.
- Phase 3 keeps the counter mode unknown (gap G16). No pulse is added, so `energy_kwh` is always
  `null` and the HA energy sensor is unavailable. Instantaneous values and protection still work.
- When the stored record is unreadable, the value is null. An explicit `energy_reset` repairs the
  record, but the value stays null in phase 3 because counting is off. The firmware does not
  silently reset a corrupt record.
- The record is written when at least 60 s passed since the last success and the RAM total is at
  least 10 Wh above the committed total, or when it is above at all and 30 minutes passed. One extra
  write happens before an OTA reboot.
- An explicit reset commits zero before it reports zero. A failed reset keeps the old value and
  reports `persist_failed`. With counting off, the reported value remains null after either result.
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
Assistant, the logical button, or the phase 4 Touch clears the latch and the record and switches the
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

## Not in phase 3

- Panda Touch link, bind, unbind, status frame, and the `touch_*` commands.
- Physical button input on GPIO6. The descriptor sets `button_gpio` to -1, and no code configures or
  reads the pin. The logical button source exists for tests and phase 4.
- Indicator light. Gap G1 is open.
- Power page, setup wizard, and embedded light UI. The root page is a maintenance page.
- Verified energy counting. Gap G16 gates it off.
- USB recovery. The install package has no USB file or procedure.
- Hardware validation of any kind. Feasibility gate 1 has not run.

## Limits and non-guarantees

- Phase 3 has no hardware result. The relay and USB1 behavior, the meter wiring, and the protection
  timing are unverified on a device.
- The firmware protection is a backup to the breaker, the printer and heater protections, and a
  smoke alarm. It is not a fire-safety certification. It samples once per second and cannot clear a
  short circuit.
- Keep every mains load disconnected until gap G2 passes. G2 checks that the relay stays open
  through power-on, EN reset, software reset, watchdog reset, ROM startup, and early app startup.
