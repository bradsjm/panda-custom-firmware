# Panda Breath probe API

**Scope.** This is the wire contract of the `breath` product: an ESP32-C3 Panda Breath chamber heater and filter
that runs the probe firmware. The probe reports hardware facts and runs bounded manual output tests. It is not a
thermostat, it has no printer link, and it has no Home Assistant heater entity. This document is not a support claim
for chamber-heater control. Hardware evidence, with its labels, is in
[`../../docs/hardware-breath.md`](../../docs/hardware-breath.md).

The product directory and this contract describe the probe build only. They do not extend the light or power
contracts to the device. The light contract is [`../../docs/API.md`](../../docs/API.md) and the power contract is
[`../pwr/API.md`](../pwr/API.md).

The probe document in this file is the behavior of the current probe build. The native heater contract at the end of
this file freezes the interface that the full firmware slices implement; it is not a claim about the probe build.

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
| Probe schema | `GET /api/probe`, `schema_version` 1 |

All output pins start low at application entry, before any request. The heater active level is `1` and is labeled
`inferred` in the report. GPIO18 as the heater output is also inferred. Verify both with the external mains cut-off
available, as described in [`install/INSTALL.md`](install/INSTALL.md).

## HTTP endpoints

The normal server registers these routes. The method and path are exact.

| Method and path | Purpose |
|---|---|
| `GET /` | The shared gzip web UI with the Device page and the heater setup flow. No probe measurement or output control is on the page. |
| `GET /ws` | Shared WebSocket. The probe has no product messages on it. |
| `POST /ota` | Raw app image with `OTA-Type: ota_fw`. |
| `GET /api/info` | Core identity plus the heater feature and field additions below. |
| `GET /api/settings` | Core settings document, without product settings. |
| `POST /api/settings` | Core settings patch. Heater product members are rejected. |
| `POST /api/command` | One probe output command, or a shared command. |
| `GET /api/probe` | The read-only probe report. Registered in the heater build only. |
| `GET /api/log` | Shared event log. |
| Captive probes | The shared captive redirects while the hotspot is on. |

The heater build registers no thermostat, diagnostics, audio, or light route. Safe mode keeps the shared restricted
route table and leaves the outputs off.

### `GET /api/info`

The document holds the usual core members (`product`, `version`, `project`, `build`, `idf`, `mac`, `chip`, `running`,
`safe_mode`, `inactive`, and `web`) and the heater additions.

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
    "heater": true,
    "probe": true
  },
  "family": "heater",
  "probe_schema_version": 1,
  "probe_api": "/api/probe",
  "app_slot_bytes": 1966080
}
```

`project` is `panda_breath_open`. The install scripts check `project`, `chip`, `version`, and `build` against the
local image. `inactive.is_stock` is true when the other app slot holds `panda_breath`.

## `GET /api/probe`

Return `Content-Type: application/json` and `Cache-Control: no-store`. The following is the normative typed document.
`T?` means `T | null`. Counts and times are nonnegative JSON integers within exact JSON-number range.

```text
{
  schema_version: 1,
  product: "Panda Breath",
  family: "heater",
  project: "panda_breath_open",
  uptime_ms: integer,
  snapshot_seq: integer,
  ready: boolean,
  ota_active: boolean,

  boot: {
    reset_reason: string,
    gpio18: {
      input_enabled_at_entry: boolean,
      raw_input_bit_at_entry: 0 | 1,
      input_level_before_output_setup: 0 | 1 | null,
      configured_off_level: 0,
      active_level: 1,
      active_level_evidence: "inferred"
    },
    bootloader: {
      offset: 0,
      length: 24,
      raw_hex: string | null,
      encoding: "plain" | "encrypted" | "unknown",
      magic: integer | null,
      chip_id: integer | null,
      min_revision: integer | null,
      max_revision: integer | null,
      error: string | null
    },
    security: {
      secure_boot: boolean,
      flash_encryption: boolean,
      dis_download_mode: boolean,
      security_download_enabled: boolean
    },
    running_slot: string | null,
    boot_slot: string | null,
    next_update_slot: string | null,
    running_ota_state: string | null,
    app_rollback_enabled: false,
    bootloader_rollback: "unknown",
    otadata: {
      error: string | null,
      entries: [
        {
          index: 0 | 1,
          raw_hex: string | null,
          sequence: integer | null,
          state: integer | null,
          valid: boolean | null,
          error: string | null
        }
      ]
    },
    partition_table: {
      offset: 32768,
      length: 4096,
      raw_hex: string | null,
      matches_expected: boolean | null,
      error: string | null,
      entries: [
        {
          label: string,
          type: integer,
          subtype: integer,
          offset: integer,
          size: integer,
          encrypted: boolean
        }
      ]
    }
  },

  stock_nvs: {
    partition: "nvs",
    namespace: "app_nvs",
    error: string | null,
    truncated: boolean,
    records: [
      {
        key: string,
        type: string,
        size_bytes: integer | null,
        value_hex: string | null,
        value_policy: "hex" | "length_only",
        error: string | null
      }
    ]
  },

  strap: {
    gpio: 19,
    pull_up_levels: [0 | 1, 0 | 1, 0 | 1],
    pull_down_levels: [0 | 1, 0 | 1, 0 | 1],
    classification: "low" | "high" | "floating" | "unstable",
    inferred_reference_ohm: 33000 | 82000 | null,
    error: string | null
  },

  buttons: [
    {
      gpio: 2 | 8 | 9 | 10,
      level: 0 | 1,
      active_low: true,
      rising_edges: integer,
      falling_edges: integer,
      counter_overflow: boolean,
      last_edge_age_ms: integer | null
    }
  ],

  adc: {
    unit: 1,
    bit_width: 12,
    attenuation_db: 12,
    supply_mv_assumed: 3300,
    sample_period_ms: 20,
    conversion_model: "dragonbreath_table_estimate",
    channels: [
      {
        channel: 0 | 1,
        gpio: 0 | 1,
        role: "chamber" | "element",
        role_evidence: "observed",
        raw: integer | null,
        mv: integer | null,
        calibration: "curve_fitting" | "unavailable",
        age_ms: integer | null,
        fault: "none" | "open" | "short" | "read_error" |
               "calibration_error" | "conversion_error" | "stale",
        resistance_33000_ohm: number | null,
        resistance_82000_ohm: number | null,
        temperature_33000_c: number | null,
        temperature_82000_c: number | null,
        conservative_temperature_c: number | null,
        table_range: "within" | "cold_bound" | "hot_bound" | null
      }
    ]
  },

  zero_cross: {
    gpio: 7,
    edge: "rising",
    raw_edges: integer,
    raw_periods: integer,
    raw_min_period_us: integer | null,
    raw_max_period_us: integer | null,
    raw_mean_period_us: number | null,
    raw_edge_frequency_hz: number | null,
    accepted_edges: integer,
    rejected_close_edges: integer,
    accepted_min_period_us: integer | null,
    accepted_max_period_us: integer | null,
    accepted_mean_period_us: number | null,
    accepted_edge_frequency_hz: number | null,
    mains_frequency_hz_assuming_two_edges: number | null,
    last_edge_age_ms: integer | null,
    counter_overflow: boolean
  },

  outputs: {
    state: "idle" | "led" | "blower" | "heater_prerun" |
           "heater_pulse" | "heater_postrun" | "locked",
    heater_commanded_on: boolean,
    blower_commanded_on: boolean,
    led_gpio: 4 | 5 | 6 | 21 | null,
    heater_pulse_consumed: boolean,
    heater_admission_ready: boolean,
    heater_inhibit_reason: string | null,
    heater_remaining_ms: integer,
    blower_remaining_ms: integer,
    test_sequence: integer,
    last_stop_reason: string | null,
    last_test: {
      kind: "led" | "blower" | "heater",
      requested_ms: integer,
      started_ms: integer,
      heater_on_ms: integer,
      heater_off_ms: integer | null,
      ended_ms: integer | null,
      outcome: "running" | "complete" | "aborted",
      stop_reason: string | null,
      element_peak_estimate_c: number | null
    } | null
  },

  errors: [
    { section: string, code: string }
  ]
}
```

### Report rules

- Always return both ADC channels and all four button records.
- Use `null` for unavailable measurements, never a fabricated zero.
- Do not serialize NaN or infinity.
- Saturate the edge counters and set `counter_overflow`.
- The first zero-cross edge creates no period.
- Compute the mean period as interval sum divided by interval count.
- Frequency is `1000000 / mean_period_us`.
- Raw statistics include bounce and gaps. Do not discard long gaps from raw statistics.
- Accepted statistics reject intervals below 4000 µs. Report `rejected_close_edges`, because the stock interval rule
  differs (decoded, `docs/hardware-breath.md`).
- Label the mains frequency as assuming two rising edges per cycle.

### Boot inventory

- Read the 24-byte bootloader image header at flash zero.
- Read the partition-table sector at `0x8000`.
- Read both actual otadata entries through the discovered partition.
- Capture this evidence once before output admission. Do not repeat flash or NVS reads while an output test runs.
- Use the runtime partition API for the running, boot, and next-update slots.
- Report the raw bytes, the decode state, and error fields separately. A failed decode does not prove corrupt flash
  data while flash encryption is on.

### Stock NVS

- Open namespace `app_nvs` read-only.
- Enumerate up to 32 keys.
- Query blob and string lengths without reading their contents.
- Scalar sizes are their stored type widths. A string length includes the terminating NUL.
- Read a hex value only for the four established 4-byte records `sign`, `ntc_bit`, `ui_info`, and `hotspot_ip`, and
  only at their expected size.
- Report every other record by type and length only. In particular, never read the values of `wifi_info`,
  `bambu_mqtt_info`, or `ha_mqtt_info`.
- Report `panda_breath`, `moonraker_info`, and unknown future keys by length only.

### Strap and sensors

- Apply pull-up, wait 2 ms, and take three samples 1 ms apart. Repeat with pull-down.
- Stable `(0,0)` means low, stable `(1,1)` means high, and stable `(1,0)` means floating. Any inconsistent set means
  unstable.
- Restore no pull.
- Report low as 82 kΩ, high as 33 kΩ, and any other classification as `null`.
- Convert each channel with `R = Rref × mv / (3300 − mv)` and the 114-entry DragonBreath table (12 to 125 °C, linear
  interpolation). Report both resistance candidates and both temperatures. Set `conservative_temperature_c` to the
  estimate of the strap reference when the strap reads low or high, and to the hotter estimate otherwise (0.2.0).
- Channel 0 is the element and channel 1 the chamber (observed 2026-11-21, 0.1.1). The ADC table is inferred evidence.

### Buffers and failure

- Use static inventory and snapshot storage.
- Use a static 24 KiB report buffer and a pure bounded JSON writer.
- Send HTTP only after a complete successful render.
- Report overflow as `503`, never partial JSON.
- A `GET` performs no ADC conversion, flash read, output write, or wait for a test.

## Probe commands

Send one command with the shared `cmd` root field to `POST /api/command`.

| Command | Arguments | Behavior |
|---|---|---|
| `probe_led` | `gpio`: 4, 5, 6, or 21. `duration_ms`: integer 1 to 5000, default 1000. | One timed LED. |
| `probe_blower` | `on`: boolean. When true, `duration_ms`: integer 1 to 30000, default 5000. | Timed blower on, or an ordinary blower off. |
| `probe_heater_pulse` | `duration_ms`: integer 1 to 120000, required. `target_c`: integer 30 to 75, optional. | One pulse, with forced blower pre-run and post-run. The pulse ends early when the hotter conservative estimate reaches `target_c`. |
| `probe_stop` | None. | Stop the heater and the LEDs. A required heater post-run continues. |

Reject duplicate fields, unknown arguments, wrong types, non-finite values, fractions, and out-of-range values.

The API does not expose an active-level selection, a direct GPIO18 write, a reference-resistor override, a
temperature-cutoff override, a pulse-allowance reset, or a run-all command.

A heater pulse turns the blower on 500 ms before the pulse. After the heater turns off, the blower runs for at least
30 s and at most 300 s, and stops after the minimum once both conservative estimates are at or below 40 °C. A pulse
that ends at `target_c` reports stop reason `target` and outcome `complete`. It aborts when the conservative estimate of either thermistor reaches 80 °C or when either thermistor reports a fault or a stale
sample. One pulse is allowed per boot. A rejected request does not consume it. The owner consumes it immediately
before the first heater-on write, and an aborted pulse stays consumed. There is no API reset.

### Status mapping

| Status | Meaning |
|---|---|
| `200` | A completed stop or off action, including one that was already off. |
| `202` | A timed test started. |
| `400` | Malformed arguments. |
| `404` | Unknown command. |
| `409` | Active test, forced heater post-run, consumed pulse, sensor inhibit, locked state, or OTA admission closed. |
| `503` | Owner unavailable, queue or completion pool full, expired request, failed deadline setup, failed watchdog subscription, or driver failure. |

A known command returns `true` from the command hook, including when it fails. The error text is a fixed, concise
explanation in `error[96]`.

Response bodies keep the shared form:

- `200`: `{"ok":true}`
- `202`: `{"ok":true,"pending":true}`
- failure: `{"ok":false,"error":"..."}`

## Settings

The settings document holds `version`, `device`, `wifi`, `source` (`bambu` or `none`), `printer`, `ha`, and `heater`
(see the native contract below). A `POST /api/settings` patch that holds `light`, `pwr`, `power`, `touch`, or `probe`, or a
`source` other than `bambu` or `none`, is rejected and changes nothing.

Wi-Fi, host name, and the language are the shared core settings. Set them in the setup flow or with
`POST /api/settings`.

## Home Assistant

The probe publishes no heater entity, no discovery message, no state topic, and no command topic. `pd_ext_ha_*`
returns success without product additions, ignores availability and up messages, and returns `false` for commands.
MQTT remains the shared core transport, so the device can join a broker; it exposes no heating control there.

## Physical buttons

GPIO2, GPIO8, GPIO9, and GPIO10 are measurement inputs. The firmware counts their edges and reports them in the
probe document. It starts no button task and assigns no gesture. The pins are active low with internal pull-ups
(inferred from the pin map). GPIO9 is also the ROM download strapping pin; see the hardware file.

## Safety boundary

No firmware path guarantees cooling through power loss, CPU lockup, a welded SSR, or an incorrect active-level
inference. The external Panda PWR relay at `panda-pwr-red.iot` is the manual mains cut-off. That relay also supplies
the printer. This firmware and the scripts never contact, query, or operate it.

# Native heater contract

This section freezes the interface of the full Breath firmware. It is the contract that the controller, persistence,
compatibility, web, and UI slices implement. The probe section above remains the behavior of the current probe build.
Names, enum strings, and JSON member names in this section are frozen: a later slice must not rename them without a
new interface change.

## Native state document

`GET /api/state` returns one object. The shared core writes the core members. The Breath extension adds one object
member `heater` and one object member `printer`. The light and power families do not publish either member.

```json
{
  "heater": {
    "mode": "auto", "selected": "auto", "enabled": true,
    "op": "heating", "reason": "rising", "inhibit": null,
    "target": {"eff_c": 45, "src": "class", "shared_c": 55, "class_c": 45},
    "chamber": {"c": 41.2, "raw_c": 41.8, "valid": true, "age_ms": 40, "fault": null},
    "element": {"c": 66.0, "raw_c": 66.4, "valid": true, "age_ms": 40, "fault": null},
    "heater_on": true, "blower_on": true, "foldback": false,
    "dry": {"preset": "pla", "target_c": 55, "hours": 12, "running": false, "left_s": null, "total_s": null},
    "session_left_s": null,
    "purge_left_s": null, "cool_s": null,
    "material": {"name": "ABS", "cls": "abs", "heat": true, "cls_target_c": 45,
                 "job": ["abs"], "job_lock": false, "meta": "ok"},
    "filter": {"used_h": 12.4, "left_h": 287.6, "life_h": 300, "due": false, "persist_ok": true},
    "fault": {"code": null, "seq": null, "persist_ok": false,
              "clear": {"ready": false, "block": null, "wait_s": null, "ack": false}},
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
| `selected` | string | `auto`, `on`, or `dry`, kept in RAM while off. |
| `enabled` | boolean | Operator enabled state. Not persisted. |
| `op` | string | One operating state code, table below. |
| `reason` | string | One reason code, table below. |
| `inhibit` | string or null | First inhibit code, table below. |
| `target.eff_c` | number or null | Effective target in °C. |
| `target.src` | string | `shared`, `class`, `dry`, or `none`. |
| `target.shared_c`, `target.class_c` | number or null | Inputs of the effective target. |
| `chamber`, `element` | object | `c` calibrated °C, `raw_c` unadjusted °C, `valid`, `age_ms`, `fault` (`open`, `short`, `adc`, `bound`, or null). |
| `heater_on`, `blower_on` | boolean | Applied output, not requested output. |
| `foldback` | boolean | Always false. Kept for the UI shape; the element foldback was removed because the self-limiting PTC and the bonded thermal cutoff cover it. |
| `dry` | object | Preset `pla`, `petg`, or `custom`, `target_c`, `hours`, `running`, `left_s`, `total_s`. |
| `session_left_s` | number or null | Always null. Kept for the UI shape; the forced-heating session cap was removed. |
| `purge_left_s` | number or null | Purge seconds left. |
| `cool_s` | number or null | Cooldown seconds elapsed. |
| `material.name` | string | Resolved material, empty when unknown. |
| `material.cls` | string | One material class code, table below. |
| `material.heat`, `material.cls_target_c` | boolean, number | Class policy. |
| `material.job` | array of strings | Classes observed in this job. |
| `material.job_lock` | boolean | A filter-only class was seen in this job. |
| `material.meta` | string | `ok`, `none`, `unknown`, `unconfirmed`, `old_relay`, or `missing`. |
| `filter` | object | `used_h`, `left_h`, `life_h`, `due`, `persist_ok`. Null hours mean unknown. |
| `fault.code` | string or null | Latest latched fault code from the table below. The latch is in RAM only. |
| `fault.seq` | number or null | Fault sequence. |
| `fault.persist_ok` | boolean | Always false: a fault is never written to NVS. |
| `fault.clear` | object | Fixed `{"ready":false,"block":null,"wait_s":null,"ack":false}`. Kept for the UI shape; Off clears the fault. |
| `leds` | object | `auto`, `on`, `dry`, `power`, each `off`, `on`, `blink1`, or `blink2`. |
| `boot_id` | number | Boot identifier. A change resets graph history. |
| `seq` | number | Sequence of `point.s`. |
| `point` | object | `s`, `c`, `e`, `t`, `f`. Temperatures are °C, null for a gap. `f` bit 0 heater applied, bit 1 blower applied. |

`printer` members are the light printer members (`link`, `phase`, `stage_text`, `bed`, `bed_target`, `nozzle`,
`nozzle_target`, `error`, `warning`, `print_error`, `job`, `age_s`, `name`, `model`, `serial`, `ip`, `relay`,
`relay_ip`, `relay_rssi`, `rssi_smooth`) plus:

| Member | Type | Rule |
|---|---|---|
| `tray` | object | `kind` `ams`, `ext`, or `none`; `ams` and `slot` numbers or null. |
| `material` | string | Resolved active material, empty when unknown. |
| `chamber` | number or null | Printer-reported chamber temperature. Comparison only; never a safety input. |
| `relay_rev` | number or null | Peer protocol revision; null when this device is direct. |
| `fields` | object | `phase`, `bed`, `tray`, `material`; each `state` (`fresh`, `stale`, `missing`, `unconfirmed`) and `age_s`. |

## Commands and results

`POST /api/command` takes one JSON object with `cmd`.

| `cmd` | Arguments | Admission |
|---|---|---|
| `heater_mode` | `mode`: `auto`, `on`, `dry`; optional `rearm: true` | 409 during OTA, with a latched fault, or when the mode is not implemented. |
| `heater_enable` | `on`: boolean | On enables the selected mode. Off is the Off path: heater off, lease cancelled, `enabled` false, Dry cancelled, RAM fault cleared, and `selected` kept. |
| `drying_start` | none | Requires Dry mode, a nonzero custom time for `custom`, and no latched fault. Repeated start is idempotent. |
| `drying_stop` | none | Cancels the timer and starts cooldown. |
| `filter_reset` | none | Commits a new replacement baseline. |
| `fault_clear` | optional `ack` boolean | Alias for Off with the same order and result. `ack` is accepted and ignored. |
| `printer_scan` | none | Uses the shared printer owner. |
| `printer_refresh` | none | Requests one full report, subject to its rate limit. |
| `printer_disconnect` | none | Removes the binding through `POST /api/settings {"printer":{"source":"none"}}`. |

Probe command names (`led`, `blower`, `heater`, `stop`) are removed from the full firmware. They return 404 with the
error text "command is not available in this firmware". They do not control an output beside the thermostat.

After the actual heater-off time the blower keeps running for a fixed 60 s, then stops unless filter demand keeps it
on longer. A sensor, staleness, lease, OTA, or readiness stop starts the same postrun. Temperatures do not change the
deadline.

Result conventions are unchanged from the probe section: 200 complete, 202 pending, 400 invalid, 409 inhibited,
conflict, or OTA, 503 unavailable. Failure bodies keep `{"ok":false,"error":"..."}`.

## Graph history

`GET /api/heater/history?after=<seq>&limit=<n>` returns one complete document or an error, never partial JSON.
`limit` is 1 to 120. The interval is one second.

```json
{"boot_id":17,"interval_s":1,"next":1234,"lost":false,
 "points":[{"s":1200,"c":41.2,"e":66.0,"t":45,"f":3}]}
```

`next` is the cursor after the newest returned point. `lost` is true when older points were overwritten before the
requested cursor. A `null` temperature is an invalid or missed second; the ring stores gaps, not repeated readings.
The response buffer is static and bounded.

## Fault history

`GET /api/heater/faults` returns the newest 10 records, newest first.

```json
{"boot_id":17,"persist_ok":false,
 "faults":[{"seq":42,"code":"sensor_open","boot":16,"up_s":5421,"mode":"auto",
            "target_c":45,"ch_c":38.1,"el_c":71.9,"ch_ok":true,"el_ok":true,
            "heat":false,"air":true,"m":{}}]}
```

The last 10 records and the live latch live in RAM only; they clear at restart and nothing is written to NVS. Members
per entry: `seq`, `code`, `boot`, `up_s`, `mode`, `target_c`, `ch_c`, `el_c`, `ch_ok`, `el_ok`, `heat`, `air`, and
`m`. `m` is the fixed empty object `{}`. `persist_ok` is always false. There is no invented wall-clock timestamp.

## Frozen enum strings

Operating state (`heater.op`): `off`, `auto_wait`, `filter`, `prerun`, `heating`, `hold`, `purge`, `cooldown`,
`fault`, `update`.

Reason (`heater.reason`): `none`, `user`, `update_failed`, `no_printer`, `link`, `reconnect`, `idle`, `bed_low`,
`rearm`, `cap`, `below_heat`, `material_off`, `material_unknown`, `old_relay`, `unconfirmed`, `job_lock`,
`target_zero`, `prerun`, `rising`, `at_target`, `foldback`, `pause`, `stale`, `error`, `unbound`, `dry_ready`,
`dry_done`, `purge`, `cooldown`, `update`.

Inhibit (`heater.inhibit`): `not_ready`, `sensor`, `strap`, `timer`, `watchdog`, `foldback`, `prerun`, `link`,
`stale`, `reconnect`, `pause`, `error`, `rearm`, `cap`, `dry_done`, `update`, `reboot`, `material_off`,
`material_unknown`, `old_relay`, `unconfirmed`, `job_lock`, `target_zero`, `no_printer`.

Fault (`heater.fault.code`): `cutoff`, `overtemp`, `sensor_open`, `sensor_short`, `sensor_adc`, `stale`, `lease`,
`driver`, `failed_heater`, `not_warming`, `welded`, `latch_unreadable`, `owner`. Only `sensor_open`, `sensor_short`,
`sensor_adc`, `stale`, `lease`, `driver`, and `owner` are generated now. The other values keep their numbers for old
records and clients and are never generated.

Material class: `pla`, `petg`, `tpu`, `abs`, `asa`, `pc`, `pa`, `other`.

The firmware names, the native document, the stock legacy mapping, and the UI use these exact strings. A host test
checks the firmware name arrays against this list.

## Native settings member

`GET /api/settings` and `POST /api/settings` carry one `heater` object and the existing printer section.

| Member | Type and range | Default |
|---|---|---|
| `heater.target_c` | integer 0-60 °C | 55 |
| `heater.filter_trig_c` | integer 0-120 °C | 30 |
| `heater.heat_trig_c` | integer 0-120 °C | 70 |
| `heater.dry.preset` | `pla`, `petg`, `custom` | `pla` |
| `heater.dry.custom_c` | integer 40-60 °C | 55 |
| `heater.dry.custom_h` | integer 0-99 h | 12 |
| `heater.classes.<cls>` | object `{heat:boolean, target_c:30-60}` for the eight class names | table of system contract 2.2 |
| `heater.purge_s` | integer 0-1800 s | 300 |
| `heater.session_h` | integer 1-24 h, stored for old records | 8 |
| `heater.filter_life_h` | integer 1-5000 h | 300 |
| `heater.off_chamber_c` | number -5 to +5 °C | 0 |
| `heater.off_element_c` | number -5 to +5 °C | 0 |

`heater.session_h` stays in the stored record and in the document so an old record loads, but it is never used. A
stored record that contains `session_h` still loads. Only a native patch that changes it is refused with 400 and the
error `session_h is not supported`; an unchanged value or an absent member is accepted.

The shared `printer` section accepts the source `bambu` or `none` only. A patch with `source` `ha` or `ddp` is
rejected. The heater record limit is 3072 bytes; the HTTP body limit stays 4096 bytes. Active mode, enable state,
levels, timers, graph samples, and the material cache are never persisted. Changing the Dry preset or custom values
while drying runs returns 409.

# Integrated heater routes and transports

The integrated heater build keeps the probe routes above and adds the native heater routes. All responses are
`application/json` with `Cache-Control: no-store`. The existing conventions apply: 200 complete, 202 pending,
400 invalid, 409 inhibited or during OTA (amendment U13), 503 unavailable.

## GET /api/heater/history?after=&limit=

Returns one graph page. `after` is the last sequence the client has (default 0). `limit` is 1 to 120 (default 120);
a larger value is a 400.

```json
{"boot_id":7,"interval_s":1,"next":124,"lost":false,
 "points":[{"s":123,"c":381,"e":512,"t":550,"f":3}]}
```

Temperatures are deci-degrees; `-32768` is a gap. `f` bit 0 is the applied heater and bit 1 the applied blower.
A complete document is sent, or an error; never a partial page. A missing owner adapter is a 503.

## GET /api/heater/faults

Returns the RAM-only last-10 fault list of the native Fault history section. The document is `{"boot_id",
"persist_ok", "faults"}`, `persist_ok` is always false, and each entry carries `m: {}`.

## Commands

| Name | Arguments | Mapping |
|---|---|---|
| `heater_mode` | `mode`: `auto`, `on`, `dry`, `off`; optional `rearm` boolean | `breath_control_request` with `BREATH_CMD_MODE` |
| `heater_enable` | `on`: boolean | `BREATH_CMD_ENABLE` |
| `drying_start` | none | `BREATH_CMD_DRYING_START` |
| `drying_stop` | none | `BREATH_CMD_DRYING_STOP` |
| `filter_reset` | none | `BREATH_CMD_FILTER_RESET` |
| `fault_clear` | optional `ack` boolean | `BREATH_CMD_FAULT_CLEAR` as the Off alias; `ack` is ignored |

Every command rejects unknown and duplicate members and malformed types with 400. OTA admission returns 409.

## Legacy `/ws` scope (amendment L1)

A socket with no subprotocol starts native. A `chat` subprotocol, or the first valid stock root, switches it to the
legacy format permanently. Legacy sockets receive the `settings` snapshot on connect, a 1 Hz settings push, and the
in-scope settings writes:

| Key | Mapping |
|---|---|
| `set_temp` | `heater.target_c` |
| `isrunning` | `drying_start` / `drying_stop`; valid in Dry |
| `work_mode` | mode request 1 Auto, 2 On, 3 Dry |
| `work_on` | enable request |

`work_mode` and `work_on` become one mode request. The mode is `work_mode` when present, else the current selected
mode. The enabled state is `work_on` when present, else the current enabled state, so a mode write never turns heat
on by itself. A frame with `work_on:false` and `isrunning:1` is refused before any side effect with the unsupported
response below.

These stock writes are refused without a side effect and answer `{"response":{"type":"settings","ok":false}}`:
`filtertemp`, `hotbedtemp`, `filament_temp`, `filament_timer`, `filament_drying_mode`, `language`, `printer_type`,
`reset`, and `factory_reset`. Their values are not validated first. The `wifi`, `sta`, `ap`, `printer`, and `ha` roots
are out of scope and answer the same envelope with their own root name.

The snapshot keeps the read-only keys, adds `language` and the running app version as `fw_version` (G-E3), and keeps
`ptc_heater_status` only while a heater fault is latched (G-E5).

## Home Assistant topics

The shared MQTT client publishes `panda_breath/<MAC12>/state`, `/command`, and `/availability` with an uppercase
MAC. State keeps the stock flat keys (`work_on`, `mode`, `filament_drying_mode`, `target_temp`, `filter_temp`,
`heater_temp`, `custom_temp`, `custom_timer`, `drying_running`, `chamber_temp`, `drying_remaining_min`,
`printer_sn`, `printer_bind`, `printer_ip`, `printer_name`) and adds a nested `heater` object. Discovery uses the
stock paths `homeassistant/<component>/panda_breath_<MAC12>/<state key>/config` and the added entities under the
same device. The device-based discovery document is suppressed for the heater family. No directly writable heater
or blower switch is published, and retained commands are ignored.

Deferred: HA switch payloads, HA settings commands, the missing HA entities, stock HA printer fields,
chat-on-connect, and the firmware-level light regression proof.
