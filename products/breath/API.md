# Panda Breath probe API

**Scope.** This is the wire contract of the `breath` product: an ESP32-C3 Panda Breath chamber heater and filter
that runs the probe firmware. The probe reports hardware facts and runs bounded manual output tests. It is not a
thermostat, it has no printer link, and it has no Home Assistant heater entity. This document is not a support claim
for chamber-heater control. Hardware evidence, with its labels, is in
[`../../docs/hardware-breath.md`](../../docs/hardware-breath.md).

The product directory and this contract describe the probe build only. They do not extend the light or power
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

The probe has no product settings. Defaults, JSON, diff, migrate, and reset add nothing. A `POST /api/settings` patch
that holds `light`, `source`, `printer`, `pwr`, `power`, `touch`, `heater`, or `probe` is rejected and changes nothing.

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
