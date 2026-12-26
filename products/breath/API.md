# Panda Breath API

**Scope.** This is the wire contract of the `breath` product: an ESP32-C3 Panda Breath chamber heater and filter
controller. It runs Auto, On, and Dry modes, follows a Bambu Lab printer, publishes Home Assistant entities, and
answers stock `chat` WebSocket clients. The hardware evidence, with its labels, is in
[`../../docs/hardware-breath.md`](../../docs/hardware-breath.md). This document is not a support claim for another
device.

The product directory and this contract describe the heater build only. They do not extend the light or power
contracts to the device. The light contract is [`../../docs/API.md`](../../docs/API.md) and the power contract is
[`../pwr/API.md`](../pwr/API.md).

## Product identity

| Item | Value |
|---|---|
| ESP-IDF project | `panda_breath_open` |
| Stock project | `panda_breath` |
| Family | `heater` (`PD_FAMILY_HEATER=1`, `PD_FAMILY_ID_HEATER` 2) |
| Chip | ESP32-C3 |
| Firmware version | `PROJECT_VER` in `products/breath/CMakeLists.txt`, the only version source |
| Host name | `pandabreath` |
| Setup hotspot prefix | `PandaBreath-` |
| Default host for the scripts | `panda-breath-red.iot` |
| HA id | `panda_breath` |
| App slot | `0x1E0000`, 1966080 bytes |

All output pins start off at application entry, before any request. GPIO18 is the heater output and its active level
is 1, as observed on 2026-11-21 ([`../../docs/hardware-breath.md`](../../docs/hardware-breath.md)). Use the external
mains cut-off described in [`install/INSTALL.md`](install/INSTALL.md) when you work on the heater.

## Conventions

- Responses are `application/json` with `Cache-Control: no-store`, except the WebSocket and OTA routes.
- Status codes: 200 complete, 202 pending, 400 invalid, 404 unknown command, 409 inhibited, conflicting, or during
  OTA, 500 internal error, 503 unavailable.
- An upload or pending restart blocks `restart`, `boot_inactive`, and `factory_reset` with 409. A pending restart
  also blocks `POST /ota` with 409. If `restart` or `boot_inactive` cannot save pending settings, it returns 500
  without changing the boot slot or restarting.
- A failure body is `{"ok":false,"error":"..."}`. A success command body is `{"ok":true}`.
- Unknown and duplicate members, and wrong member types, are refused before any side effect.
- The settings codec is the only range validator. A command parser checks only the type and the enum word.
- Faults are RAM only. A restart clears the latch and the fault list.
- A restart keeps the operating state: `selected`, `enabled`, and a running drying timer. The owner saves it in NVS
  namespace `breath`, key `state`, within 1 s of a change from any source (web, Home Assistant, stock `/ws`, panel
  keys), and saves the drying time left every 600 s. It saves nothing while an update runs, so the restart after an
  update restores the state from before it. A failed update leaves the unit Off, as before, and that Off is saved like
  any other state, so a later restart does not turn the unit on. A missing or unreadable record starts in Auto, enabled.

## HTTP endpoints

The shared core routes behave as in the shared table in
[`../../docs/API.md`](../../docs/API.md#http-endpoints): `/`, `/ws`, `/ota`, `/api/info`, `/api/state`,
`/api/settings`, `/api/command`, `/api/wifi/scan`, `/api/printers`, `/api/log`, and the five captive
probes. The heater build registers no diagnostics, audio, or light route.

The heater extension adds these routes. The method and path are exact.

| Method and path | Purpose |
|---|---|
| `GET /api/heater/history` | Graph history page. |
| `GET /api/heater/faults` | RAM-only fault list. |

On `/ws`, a client that requests the `chat` subprotocol receives the stock format.

Safe mode keeps the shared restricted route table ([safe mode](../../docs/API.md#safe-mode)) and leaves the outputs off.

## `GET /api/info`

The document holds the usual core members (`product`, `version`, `project`, `build`, `idf`, `elf_sha256`, `mac`, `chip`, `running`,
`safe_mode`, `inactive`, `web`, and `heap`) and the heater additions.

```json
{
  "features": {
    "audio": false,
    "logo": false,
    "ring": false,
    "diagnostics": false,
    "light": false,
    "power": false,
    "touch": false,
    "heater": true
  },
  "family": "heater"
}
```

`project` is `panda_breath_open`. The install scripts check `project`, `chip`, `version`, and `build` against the local
image. `inactive.is_stock` is true when the other app slot holds `panda_breath`.

## State document

`GET /api/state` returns one object. The shared core writes the core members, including `cfg_seq`, a number that
changes on every committed settings change and resets on restart. The Breath extension adds one object
member `heater` and one object member `printer`. Every configuration value in the document comes from the settings
record; every runtime value comes from the one applied owner snapshot.

```json
{
  "heater": {
    "mode": "auto", "selected": "auto", "enabled": true,
    "op": "heating", "reason": "rising", "inhibit": null,
    "target": {"eff_c": 45, "src": "class", "shared_c": 55, "class_c": 45},
    "chamber": {"c": 41.2, "raw_c": 41.8, "valid": true, "age_ms": 40, "fault": null},
    "element": {"c": 66.0, "raw_c": 66.4, "valid": true, "age_ms": 40, "fault": null},
    "element_gpio": 0,
    "heater_on": true, "blower_on": true,
    "dry": {"preset": "pla", "target_c": 55, "hours": 12, "running": false, "left_s": null, "total_s": null},
    "purge_left_s": null, "cool_left_s": null,
    "material": {"name": "ABS", "cls": "abs", "heat": true, "cls_target_c": 45,
                 "job": ["abs"], "job_lock": false, "meta": "ok"},
    "filter": {"used_h": 12.4, "left_h": 287.6, "life_h": 300, "due": false, "persist_ok": true},
    "fault": {"code": null, "seq": null},
    "leds": {"auto": "on", "on": "off", "dry": "off", "power": "blink2"},
    "boot_id": 17, "seq": 1234,
    "point": {"s": 1234, "c": 41.2, "e": 66.0, "t": 45, "f": 3}
  },
  "printer": {
    "link": "live", "phase": "printing", "stage_text": "Printing",
    "bed": 71.5, "bed_target": 70, "nozzle": 230.1, "nozzle_target": 230,
    "error": false, "warning": false, "print_error": 0,
    "job": "bracket.3mf", "age_s": 2, "name": "X1C", "model": "BL-P001",
    "serial": "01P00A3B1234567", "ip": "192.168.1.42",
    "tray": {"kind": "ams", "ams": 0, "slot": 2},
    "material": "ABS", "chamber": 38.5,
    "relay": "follow", "relay_ip": "192.168.1.50", "relay_rssi": -54, "rssi_smooth": -55,
    "relay_rev": 4,
    "fields": {
      "phase": {"state": "fresh", "age_s": 2},
      "bed": {"state": "fresh", "age_s": 2},
      "tray": {"state": "fresh", "age_s": 2},
      "material": {"state": "fresh", "age_s": 2}
    }
  }
}
```

`heater` members:

| Member | Type | Rule |
|---|---|---|
| `mode` | string | `auto`, `on`, `dry`, `off`. `off` while disabled. |
| `selected` | string | `auto`, `on`, or `dry`, kept while off and across a restart. |
| `enabled` | boolean | Operator enabled state, kept across a restart. |
| `op` | string | One operating state code, table below. |
| `reason` | string | One reason code, table below. |
| `inhibit` | string or null | First inhibit code, table below. |
| `target.eff_c` | number or null | Effective target in °C. |
| `target.src` | string | `shared`, `class`, `dry`, or `none`. |
| `target.shared_c` | number | The On target from settings (`heater.target_c`). Auto does not use it. |
| `target.class_c` | number or null | The configured target of the active material class. |
| `chamber`, `element` | object | `c` calibrated °C, `raw_c` unadjusted °C, both rounded to 0.1, `valid`, `age_ms`, `fault` (`open`, `short`, `adc`, `bound`, or null). |
| `element_gpio` | number or null | Element thermistor GPIO (0 or 1). The chamber uses the other pin. A missing record defaults to 0. An unreadable or invalid record returns null and blocks heating. |
| `heater_on`, `blower_on` | boolean | Applied output, not requested output. |
| `dry.preset` | string | `pla`, `petg`, or `custom` from settings. |
| `dry.target_c` | number | Drying target in °C. |
| `dry.hours` | number | Duration from `breath_dry_hours`: 12 for `pla` and `petg`, else `dry.custom_h`. |
| `dry.running` | boolean | The drying timer runs. |
| `dry.left_s`, `dry.total_s` | number or null | Seconds left and total duration. |
| `purge_left_s` | number or null | Purge seconds left. |
| `cool_left_s` | number or null | Seconds until the fixed 60 s cooldown fan run after a heater stop ends. Null when no cooldown runs. |
| `material.name` | string | Resolved material, empty when unknown. |
| `material.cls` | string | One material class code, table below. |
| `material.heat`, `material.cls_target_c` | boolean, number | Heat switch and configured target of the active class. Auto heats to the lowest class target seen in the job. |
| `material.job` | array of strings | Classes observed in this job. |
| `material.job_lock` | boolean | A filter-only class was seen in this job. |
| `material.meta` | string | `ok`, `missing`, `unconfirmed`, `old_relay`, or `unknown`. |
| `filter.used_h`, `filter.left_h` | number or null | Used and remaining hours, rounded to 0.1. |
| `filter.life_h` | number | Filter life from settings. |
| `filter.due` | boolean | Used at or above the life. |
| `filter.persist_ok` | boolean | The latest filter record load or save succeeded. |
| `fault.code` | string or null | Latest latched fault code from the table below. |
| `fault.seq` | number or null | Fault sequence. |
| `leds` | object | `auto`, `on`, `dry`, `power`, each `off`, `on`, `blink1`, or `blink2`. |
| `boot_id` | number | Boot identifier. A change resets graph history. |
| `seq` | number | Sequence of `point.s`. |
| `point` | object | `s`, `c`, `e`, `t`, `f`. Temperatures are °C, null for a gap. `f` bit 0 heater applied, bit 1 blower applied. |

The compatibility members of the removed features are absent: the element limit flag, the forced-session remaining
time, the fault-persistence flag, and the fault-clear object. `heater_enable` with `on:false` is the Off path that
clears the RAM latch, and the forced-heating session limit no longer exists.

`printer` members are the light printer members (`link`, `phase`, `stage`, `stage_text`, `bed`, `bed_target`, `nozzle`,
`nozzle_target`, `error`, `warning`, `print_error`, `job`, `age_s`, `full_wait_s`, `name`, `model`, `serial`, `ip`, `relay`,
`relay_ip`, `relay_rssi`, `rssi_smooth`) plus:

| Member | Type | Rule |
|---|---|---|
| `tray` | object | `kind` `ams`, `ext`, or `none`; `ams` and `slot` numbers or null. |
| `material` | string | Resolved active material, empty when unknown. |
| `chamber` | number or null | Printer-reported chamber temperature in °C, rounded to 0.1. Comparison only; never a safety input. |
| `relay_rev` | number or null | Peer protocol revision; null when this device is direct. |
| `fields` | object | `phase`, `bed`, `tray`, `material`; each `state` (`fresh`, `stale`, `missing`, `unconfirmed`) and `age_s`. |

`stage` is `null` when the stage is unknown (never `-1`). `full_wait_s` is the seconds until another
full report may be requested, `0` when allowed now.

Auto heat requires a confirmed bed measurement less than 60 s old, including relay lag. A report that omits the
bed sets `fields.bed.state` to `missing` and keeps the displayed temperature without renewing that time. An equal
measurement renews it. A null clears the measurement. A new session requires a new confirmation.

Revision 4 relay field 20 (`MATERIAL`) uses flag `0x10` for a retained measurement. Its bed age plus the
report age gives the measurement age at receipt. The follower keeps `fields.bed.state` as `missing` for a
retained measurement. A peer that sends `0xFFFF` for a missing bed supplies no confirmation, even if the
displayed temperature matches the previous packet.

## Commands

`POST /api/command` takes one JSON object with `cmd`. The native parser rejects an unknown or duplicate member and a
wrong type with 400.

| `cmd` | Arguments | Admission |
|---|---|---|
| `heater_mode` | `mode`: `auto`, `on`, `dry`, `off`; optional `rearm: true` | `auto`, `on`, and `dry` select the mode and enable it. `off` only disables. 409 during OTA. A latched fault keeps heat off until the Off path. |
| `heater_enable` | `on`: boolean | On enables the selected mode; a latched fault keeps heat off until the Off path. Off is the Off path: heater off, lease cancelled, `enabled` false, Dry cancelled, RAM fault cleared, and `selected` kept. A driver or owner fault stays latched until reboot. |
| `drying_start` | none | Requires Dry mode switched on and a nonzero custom time for `custom`. A repeated start while running keeps the deadlines. |
| `drying_stop` | none | Cancels the timer and starts cooldown. |
| `heater_sensor_map` | `element_gpio`: 0 or 1 | [Assigns the element sensor](install/INSTALL.md#set-the-thermistor-mapping). Returns 409 unless the unit is Off, both outputs and cooldown have stopped, and no update is running. Returns 503 if the save fails. |
| `filter_reset` | none | Commits a new replacement baseline. 503 while the blower, the heater, or the postrun runs. |

The removed guarded fault-clear command, and the old printer refresh and disconnect commands, return 404. The
printer scan is `{"cmd":"printer_scan"}` and the full-report request is `{"cmd":"refresh"}` from the shared command
set. Both are available on this build.

### Write order

Every protocol uses `breath_control_change` in `products/breath/main/breath_control.c`:

1. Parse the frame into one `breath_change_t`. A malformed frame changes nothing.
2. Validate the whole change. A refused combination, such as `work_on:false` with a drying start or `filter_reset`
   with any other member, changes nothing.
3. Validate the settings object on a copy of the record. A settings failure changes nothing. `ESP_ERR_INVALID_STATE`
   maps to 409; every other settings failure maps to 400.
4. Send one owner request that carries the whole change. The owner checks every runtime action on a scratch copy of
   its state. A refused action returns its 400 or 409 and applies neither the settings nor any action.
5. On success the owner commits the settings in RAM and then the checked runtime state. The caller saves the record
   to flash when the change is persistent; a failed save returns 503 `settings applied but not saved to flash`.
6. Return 200 `completed`, or the owner result. Record one activity event.

The owner never waits for the settings writer. A change that meets a settings save in progress is refused with 409
`settings are being saved; send the change again` and applies nothing, including its runtime actions. Send the change
again.

`filter_reset` is a standalone change. It carries no settings and no other runtime action, because a filter baseline
cannot be part of a change that the owner might refuse.

`heater_sensor_map` is a standalone native command. The owner saves the pin in NVS namespace `breath`, key
`element_gpio`, then samples both sensors before it completes the command. Offsets stay with the named roles.
Calibration survives `factory_reset` and does not transfer with settings. Older firmware ignores it and uses GPIO0
for the element. Do not use that firmware on a unit that needs GPIO1.

A Dry preset or custom value changed during a run applies at once. The running end time stays. There is no 409 for a
settings change during drying. Switching from Dry to On or Auto cancels the timer. Returning to Dry requires a new
`drying_start`.

The blower keeps running for a fixed 60 s after the actual heater-off time, then stops unless filter demand keeps it
on longer. A sensor, staleness, lease, OTA, or readiness stop starts the same postrun. Temperatures do not change the
deadline.

## Native settings member

`GET /api/settings` and `POST /api/settings` carry one `heater` object and the existing printer section.

| Member | Type and range | Default |
|---|---|---|
| `heater.target_c` | integer 0-60 °C, the On target. Auto does not use it. | 55 |
| `heater.filter_trig_c` | integer 0-120 °C | 30 |
| `heater.heat_trig_c` | integer 0-120 °C | 70 |
| `heater.dry.preset` | `pla`, `petg`, `custom` | `pla` |
| `heater.dry.custom_c` | integer 40-60 °C | 55 |
| `heater.dry.custom_h` | integer 0-99 h | 12 |
| `heater.classes.<cls>` | object `{heat:boolean, target_c:30-60}` for the eight class names | policy table |
| `heater.purge_s` | integer 0-1800 s | 300 |
| `heater.filter_life_h` | integer 1-5000 h | 300 |
| `heater.off_chamber_c` | number -5 to +5 °C | 0 |
| `heater.off_element_c` | number -5 to +5 °C | 0 |

The old session-limit member is removed. A stored record that still contains it loads, and the member is skipped
without an error. A native patch that contains it is an unknown member and is refused with 400. The settings document
does not contain it.

The shared `printer` section accepts the source `bambu` or `none` only. A patch with `source` `ha` or `ddp` is
rejected. The heater record limit is 3072 bytes; the HTTP body limit stays 4096 bytes. The settings record does not
hold the operating state (see Conventions). Output levels, the purge and cooldown timers, graph samples, and the
material cache are never persisted.

## Graph history

`GET /api/heater/history?after=<seq>&limit=<n>` returns one complete document or an error, never partial JSON.
`after` is 0 to 4294967295 (default 0). `limit` is 1 to 120 (default 120). The interval is one second.
Use each parameter at most once, in either order, with 1 to 10 decimal digits. Invalid values, empty fields,
duplicate parameters, and unknown parameters return 400.

```json
{"boot_id":17,"interval_s":1,"next":1234,"lost":false,
 "points":[{"s":1200,"c":41.2,"e":66.0,"t":45,"f":3}]}
```

`next` is the cursor after the newest returned point. `lost` is true when older points were overwritten before the
requested cursor. Temperatures are °C and null for an invalid or missed second. The ring stores gaps, not repeated
readings. `f` bit 0 is the applied heater and bit 1 the applied blower. The response buffer is static and bounded. When the
heater state is unavailable, the route answers 503 with the JSON error document.

## Fault history

`GET /api/heater/faults` returns the newest 10 records, newest first.

```json
{"boot_id":17,
 "faults":[{"seq":42,"code":"sensor_open","boot":16,"up_s":5421,"mode":"auto",
            "target_c":45,"ch_c":38.1,"el_c":71.9,"ch_ok":true,"el_ok":true,
            "heat":false,"air":true}]}
```

The last 10 records and the live latch live in RAM only; they clear at restart and nothing is written to NVS. Members
per entry: `seq`, `code`, `boot`, `up_s`, `mode`, `target_c`, `ch_c`, `el_c`, `ch_ok`, `el_ok`, `heat`, and `air`.
The removed `persist_ok` and `m` members are absent. There is no invented wall-clock timestamp. When the heater
state is unavailable, the route answers 503 with the JSON error document.

## Stock `/ws` scope

Every socket receives the stock `settings` snapshot on connect and a 1 Hz stock settings push, as on stock firmware.
A stock reader that sends no frame and no subprotocol therefore still receives `settings.warehouse_temper`.

A socket with no subprotocol starts native: it also receives the native state and log documents. The native UI
ignores frames without a `type` member. A client that requests the `chat` subprotocol during the handshake is a
legacy client from connect: it receives no native state or log document. The first valid stock root also switches a
native socket to the legacy format permanently. Stock settings writes map to the
same settings record and the same owner requests:

| Key | Mapping |
|---|---|
| `set_temp` | `heater.target_c` |
| `filtertemp` | `heater.filter_trig_c` |
| `hotbedtemp` | `heater.heat_trig_c` |
| `filament_temp` | `heater.dry.custom_c` |
| `filament_timer` | `heater.dry.custom_h` |
| `filament_drying_mode` | 1 `pla`, 2 `petg`, 3 `custom` |
| `work_mode` | 1 Auto, 2 On, 3 Dry |
| `work_on` | enable request |
| `isrunning` | `drying_start` / `drying_stop` |

`work_mode` keeps the current enabled state; only `work_on` turns heat on or off. A frame with `work_on:false` and
`isrunning:1` is refused before any side effect with the unsupported response below.

The read-only keys `custom_temp`, `custom_timer`, `filament_button`, `fw_version`, `ptc_heater_status`,
`ptc_sensor_status`, `warehouse_sensor_status`, `remaining_seconds`, and `warehouse_temper` are ignored. These stock
writes are refused without a side effect and answer `{"response":{"type":"settings","ok":false}}`: `language`,
`printer_type`, `reset`, and `factory_reset`. The `wifi`, `sta`, `ap`, `printer`, and `ha` roots are out of scope and
answer the same envelope with their own root name.

The snapshot keeps the read-only keys, adds `language` and the running app version as `fw_version`, and keeps
`ptc_heater_status` only while a heater fault is latched.

## Home Assistant

The shared MQTT client publishes `panda_breath/<MAC12>/state`, `/command`, and `/availability` with an uppercase MAC.
The state document keeps the stock flat keys and adds the nested `heater` object and the `printer` object.

Flat state keys: `work_on`, `mode`, `filament_drying_mode`, `target_temp`, `filter_temp`, `heater_temp`, `custom_temp`,
`custom_timer`, `drying_running`, `drying_remaining_min`, `chamber_temp` (null when invalid), `printer_sn`,
`printer_bind` (1 only when the source is Bambu and a serial, an IP, and an access code are stored), `printer_ip`,
`printer_name`, `filter_life_h`, and `purge_s`.

Discovery publishes one device document on `homeassistant/device/panda_breath_<MAC12>/config`, retained with QoS 1.
The device block carries the name, `BTT` as the manufacturer, `Panda Breath` as the model, and the firmware version.
The core adds the `restart` button and the diagnostics entities; the keys below are the heater components. Every
entity keeps the unique id `panda_breath_<MAC12>_<key>`, and the device block replaces the per-entity availability
topic. Commands go to `<base>/command` with a `command_template`, except `restart`, which uses `<base>/restart` with
payload `PRESS`.

Earlier firmware published one retained topic per entity on
`homeassistant/<component>/panda_breath_<MAC12>/<key>/config`. On the first connection after an update, the firmware
sends `{"migrate_discovery":true}` without retain to those 36 topics and then an empty retained payload to each, and it
records the completion in NVS key `ha_mig`. After any failed publish, the migration runs again with the next discovery
attempt.

After each broker connection, the firmware publishes its availability and discovery and subscribes to its inbound
topics. When the client refuses one of these items, the firmware tries it again every 5 s while the connection stays
up. With discovery off, the firmware publishes an empty retained payload on the device discovery topic, which removes
the device document. The retired per-entity topics of earlier firmware stay until the migration completes with
discovery on.

| Key | Component | Name | Value | Command |
|---|---|---|---|---|
| `chamber_temp` | sensor | Chamber Temperature | `chamber_temp`, °C, rounded to 0.1 | none |
| `work_on` | switch | Work On | `work_on` | `{"work_on":"{{ value }}"}`, ON/OFF |
| `mode` | select | Working Mode | `mode` | `{"mode":"{{ value }}"}`: `auto mode`, `power on`, `filament drying` |
| `filament_drying_mode` | select | Filament Drying Mode | `filament_drying_mode` | `{"filament_drying_mode":"{{ value }}"}`: `pla`, `petg`, `custom` |
| `target_temp` | number | Target Temperature | `target_temp` | `{"target_temp":{{ value |int }}}`, 0-60 °C |
| `filter_temp` | number | Filter Trigger Temperature | `filter_temp` | `{"filter_temp":{{ value |int }}}`, 0-120 °C |
| `heater_temp` | number | Heater Trigger Temperature | `heater_temp` | `{"heater_temp":{{ value |int }}}`, 0-120 °C |
| `custom_temp` | number | Custom Temperature | `custom_temp` | `{"custom_temp":{{ value |int }}}`, 40-60 °C |
| `custom_timer` | number | Custom Timer | `custom_timer` | `{"custom_timer":{{ value |int }}}`, 0-99 h |
| `drying_remaining_min` | sensor | Drying Remaining Time | `drying_remaining_min`, min | none |
| `drying_running` | switch | Drying Timer Running | `drying_running` | `{"drying_running":"{{ value }}"}` |
| `printer_sn` | sensor | Printer SN | `printer_sn` | none |
| `printer_bind` | sensor | Printer Bind Status | `printer_bind` | none |
| `printer_ip` | sensor | Printer IP | `printer_ip` | none |
| `printer_name` | sensor | Printer Name | `printer_name` | none |
| `element_temp` | sensor | Heater temperature | `heater.element.c` | none |
| `effective_target` | sensor | Effective chamber target | `heater.target.eff_c` | none |
| `operating_state` | sensor | Operating state | `heater.op` | none |
| `inhibit_reason` | sensor | Inhibit reason | `heater.inhibit or 'none'` | none |
| `active_material` | sensor | Active material | `heater.material.name` | none |
| `material_class` | sensor | Material class | `heater.material.cls` | none |
| `filter_used` | sensor | Filter used hours | `heater.filter.used_h`, h | none |
| `filter_left` | sensor | Filter remaining hours | `heater.filter.left_h`, h | none |
| `purge_left` | sensor | Purge time remaining | `heater.purge_left_s`, s | none |
| `latest_fault` | sensor | Latest fault | `heater.fault.code or 'none'` | none |
| `heater_active` | binary_sensor | Heater active | `heater.heater_on` | none |
| `blower_active` | binary_sensor | Filter fan active | `heater.blower_on` | none |
| `filter_due` | binary_sensor | Filter replacement due | `heater.filter.due` | none |
| `heater_fault` | binary_sensor | Heater fault | `heater.fault.code is not none` | none |
| `printer_link_problem` | binary_sensor | Printer link problem | `printer.link != 'live'` | none |
| `sensor_problem` | binary_sensor | Sensor problem | `not (heater.chamber.valid and heater.element.valid)` | none |
| `persist_problem` | binary_sensor | Persistence problem | `not heater.filter.persist_ok` | none |
| `filter_life` | number | Filter life | `filter_life_h`, h | `{"filter_life_h":{{ value |int }}}`, 1-5000 h |
| `purge_duration` | number | Purge duration | `purge_s`, s | `{"purge_s":{{ value |int }}}`, 0-1800 s |
| `filter_reset` | button | Reset filter | none | payload `{"filter_reset":true}` |
| `restart` | button | Restart | none | `<base>/restart`, `PRESS` |

The command parser accepts only these members: `work_on` and `drying_running` (string `ON`/`OFF` or a boolean),
`mode` (`auto mode`, `power on`, `filament drying`), `filament_drying_mode` (`pla`, `petg`, `custom`), the numbers
`target_temp`, `filter_temp`, `heater_temp`, `custom_temp`, `custom_timer`, `filter_life_h`, and `purge_s`, and
`filter_reset` (`true`). Any other member, an unknown mode word, or a wrong type refuses the whole frame. A refused
frame is logged and changes nothing. A settings command is applied without a flash write, then the shared flush writes
the record about 2 s later.

## Frozen enum strings

Operating state (`heater.op`): `off`, `auto_wait`, `filter`, `heating`, `hold`, `purge`, `cooldown`, `fault`,
`update`.

Reason (`heater.reason`): `none`, `user`, `no_printer`, `link`, `reconnect`, `idle`, `bed_low`, `rearm`, `below_heat`,
`material_off`, `material_unknown`, `old_relay`, `unconfirmed`, `job_lock`, `target_zero`, `rising`, `pause`, `stale`,
`error`, `dry_ready`, `dry_done`, `purge`, `cooldown`, `update`.

Inhibit (`heater.inhibit`): `not_ready`, `sensor`, `strap`, `timer`, `link`, `stale`, `reconnect`, `pause`, `error`,
`rearm`, `dry_done`, `update`, `material_off`, `material_unknown`, `old_relay`, `unconfirmed`, `job_lock`,
`target_zero`, `no_printer`.

Fault (`heater.fault.code`): `sensor_open`, `sensor_short`, `sensor_adc`, `stale`, `lease`, `driver`, `owner`.

Material class: `pla`, `petg`, `tpu`, `abs`, `asa`, `pc`, `pa`, `other`.

The firmware name arrays, the native document, the stock mapping, and the UI use these exact strings. A host test
checks the firmware name arrays against this list.

## Physical buttons

GPIO2, GPIO8, GPIO9, and GPIO10 are the Dry, Auto, Power, and On buttons. They are active low with internal pull-ups.
The panel logic debounces each press, maps a short release to the matching mode or to the Power toggle, and opens the
hotspot on a 5 s Power hold. GPIO9 is also the ROM download strapping pin; see the hardware file.

## Safety boundary

No firmware path guarantees cooling through power loss, CPU lockup, a welded SSR, or an incorrect active level. The
external Panda PWR relay at `panda-pwr-red.iot` is the manual mains cut-off. That relay also supplies the printer.
This firmware and the scripts never contact, query, or operate it.
