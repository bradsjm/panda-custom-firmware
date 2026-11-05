# Panda PWR replacement firmware — design

Status: implemented through the phase 3 software, not validated on hardware. PWR remains an
experimental product until an implementation passes the acceptance gates in
[Implementation plan](#14-implementation-plan).

Phases 0 to 2 are done. Phase 3 software is implemented in this worktree: packaging, the PWR product
target, the power settings and API, the owner and persistence units, the meter driver, and protection.
Section 14 lists the checks that passed and the ones that did not run. Feasibility gate 1 is pending;
the owner deferred it. No device ran this firmware.

This document describes the target behavior. Where phase 3 defers a function, the text says so.

The hardware and stock-protocol evidence is in [README.md](README.md). The spike reports that this
design relies on are summarized in [Spike results](#15-spike-results).

Evidence labels:

- **Observed**: seen on the owner's unit, in a capture, or in a build output.
- **Decoded**: read from a stock image by disassembly.
- **Inferred**: a conclusion or a design choice that has not been run on the device.

## 1. Goal and scope

Build open firmware for the Panda PWR (ESP32-C2, 4 MB flash) that:

1. Reuses the repository core: boot guard, Wi-Fi and hotspot setup, setup wizard, web UI, OTA,
   settings store, and Home Assistant MQTT. The PWR uses no printer data (D3).
2. Switches the AC relay and USB1, and reports voltage, current, power, energy, and frequency.
3. Stays compatible with the Panda Touch. The Touch must bind, show the PWR data, and control the
   relay, USB1, auto power-off, and countdown.
4. Installs over the network from stock firmware, and returns to stock the same way.

Non-goals:

- Lighting features on PWR. The light API, profiles, and effects do not apply.
- Stock HTTP API compatibility for other clients (`/set`, `/update_ele_data`, `/get_state`).
- Stock MQTT-broker firmware (`pwr_mqtt_broker`) compatibility.
- Panda PWR V2 (FCC ID `2BAS6-PANDAPWRV2`). It is a different board.
- Bootloader or partition-table changes.

## 2. Requirements

| ID | Requirement | Source |
|---|---|---|
| R1 | No unintended energization. The relay is off from the first instruction of the app until `relay_boot` applies. With `relay_boot` `on` or `last`, the load can drop for the boot time before the relay is restored. | Safety |
| R2 | Relay and USB1 commands from the web UI, Home Assistant, the button, and the Touch go through one owner and give one result. | Consistency |
| R3 | The Touch binds by its normal Add Panda PWR flow and shows live data within 2 s of bind. | Compatibility |
| R4 | The Touch can set relay, USB1, USB1 follow, auto power-off, and countdown. | Compatibility |
| R5 | Meter values are null when unknown or stale. Zero means a measured zero. | Correctness |
| R6 | The reported energy total never decreases, also across abrupt power loss, except by an explicit energy reset. NVS energy writes happen at most once per minute, except one write before an OTA reboot and one after an energy reset. | Correctness |
| R7 | Free heap is at least 30 KB at idle, and the minimum free heap stays at least 16 KB with HA connected, the Touch linked, one browser loading the UI, and an OTA running. Measured on an ESP32-C2. | C2 limit |
| R8 | The app image fits the stock 0x140000-byte slot. | Stock layout |
| R9 | Stock NVS records stay intact. The firmware never erases NVS automatically. | Recovery |
| R10 | The firmware installs from stock over HTTP, and the stock image can be installed back over HTTP. | No USB access |
| R11 | Status and Jetpack v2 keep their settings, HA identifiers, and wire contract. The only wire change is an added `features` object in `/api/info`. | Regression |
| R12 | The PWR switches the load off when power or current stays above the configured limits (section 6.7). After a trip, no automatic path switches it back on, also across a power cycle, except in the window of gap G21. Protection is a backup to the breaker, the printer and heater protections, and a smoke alarm. | Fire safety |

## 3. Decisions

| # | Decision | Choice | Status |
|---|---|---|---|
| D1 | Share code with the light products | Extract a shared core from `components/pd_common`. Select one product family at build time: light or power. No plugin registry. | Decided 2026-11-05 |
| D2 | Where PWR code lives | `products/pwr/main/`: power owner, meter driver, Touch link, board pins, indicator. | Decided 2026-11-05 |
| D3 | Printer data on PWR | None. The PWR is a Home Assistant power socket with the controls the Touch has: relay, USB1, USB1 follow, auto power-off, countdown, and power monitoring. Printer-aware automation stays in the Touch or in Home Assistant. See [section 10.3](#103-decision-d3). | Decided 2026-11-05 |
| D4 | Relay state at boot | Setting `relay_boot`: `off`, `on`, or `last`. Default `last`. | Decided 2026-11-05 |
| D5 | Touch Wi-Fi details (step 2 of section 8.1, or cmd 8) | Accept them only when no station network is saved. Otherwise ignore them and show a notice. | Decided 2026-11-05 |
| D6 | Touch HTTP fallback (`/get_power`, `/cmd`, mDNS `pwr_<mac>.local`) | Leave it out of the first version. Add it if hardware tests show ESP-NOW loss. | Decided 2026-11-05 |
| D7 | Stock work mode (LAN or Touch) | Not a mode. The web UI, HA, and the Touch work at the same time. The status frame reports mode 2 while a Touch is bound and mode 1 otherwise. | Decided 2026-11-05 |
| D8 | One UI bundle or two | One bundle with product capability flags. Split per family only if the gzip exceeds 80 KiB. | Decided 2026-11-05 |
| D9 | ESP-NOW encryption | Use the vendor fixed-key CCMP. It is required for compatibility. AGENTS.md has the exception. | Decided 2026-11-05 |

## 4. Hardware contract

| Function | Pin or bus | Detail | Evidence |
|---|---|---|---|
| AC relay | GPIO7 | Active low. Songle SRD-05VDC-SL-B. | Decoded, FCC photo |
| USB1 switch | GPIO18 | Active high | Decoded |
| Button | GPIO6 | Input. Polarity and pull not decoded (gap G12). | Decoded |
| Meter | UART1, TX GPIO2, RX GPIO3 | HLW8110 command set, 9600 8E1 | Decoded |
| Status LED | Unknown | Stock drives an RGB color with five effect modes. No LEDC, RMT, or LED `gpio_config` exists in the stock image. | Gap G1 |
| USB serial | WCH bridge on USB-C | Flashing and recovery | Observed |
| Chip | ESP32-C2 v1.2, 26 MHz crystal, 4 MB DIO 60 MHz | Secure boot and flash encryption off | Observed |

Output safety (R1):

1. The first statements of `app_main`, before `pd_start`, call `gpio_set_level(7, 1)` and then
   configure GPIO7 as output, so the relay is off when the pin becomes an output. GPIO18 gets level 0
   the same way.
2. `relay_boot` applies only after settings load and the power owner starts (section 5.3).
3. Safe mode keeps both outputs off and starts no automation. It does not write the saved relay state.
4. Between reset and step 1, GPIO7 is an input. Its level, and so the relay state, depends on the
   board pull, which is not verified (gap G2). G2 must pass before the firmware is installed on a
   PWR with a mains load.

## 5. Architecture

### 5.1 Core extraction

The current `pd_common` starts the light engine unconditionally, and `pd_settings_t` embeds the
light model. The full module classification is in the RepoArch spike. The design splits the
component as follows.

| Group | Modules | Change |
|---|---|---|
| Core, as-is | `pd_net`, `pd_bootguard*`, `pd_ota_check`, `pd_diag` | Build for C2. `pd_diag` needs a target guard for the USB-Serial-JTAG efuse. |
| Light-only printer modules | `pd_printer`, `pd_bambu*`, `pd_ssdp`, `pd_relay*` (printer-data sharing) | Unchanged. Not built for PWR (D3). |
| Core, split | `pd_app`, `pd.h`, `pd_state`, `pd_settings`, `pd_web`, `pd_ha`, `pd_button` | Move light and printer parts into the light extension. Keep transport, storage, and routing in core. `pd_ha` keeps the broker connection, discovery, and availability; the printer-input topics move to the light extension. |
| Light extension | `pd_light`, `pd_fx`, `pd_ddp*`, `pd_audio*`, `pd_fan`, light parts of the split modules | Built only for the light family. |
| Power extension | `products/pwr/main/` | New. |

The product descriptor gains a family field. Each family provides one statically linked set of
extension functions:

| Function | Purpose |
|---|---|
| `pd_ext_settings_defaults/patch/json/diff` | Codec for the family section of the settings record. No I/O. |
| `pd_ext_start(bool safe_mode)` | Starts family modules. |
| `pd_ext_apply(uint32_t mask)` | Queues reconfiguration after a settings change. |
| `pd_ext_state_json`, `pd_ext_info_json` | Adds the family object to `/api/state`, WebSocket, and `/api/info`. |
| `pd_ext_command` | Handles family commands from `/api/command`. |
| `pd_ext_ha_components`, `pd_ext_ha_command` | Adds HA discovery components and handles their commands. |
| `pd_ext_ota(bool active)` | OTA start and end. See section 6.5. |

New change bits: `PD_CHG_POWER = 1u << 6`, `PD_CHG_TOUCH = 1u << 7`. Existing bits keep their
meaning.

Family selection is a CMake decision:

- Each product `CMakeLists.txt` sets `set(PD_FAMILY light)` or `set(PD_FAMILY power)` before the
  ESP-IDF project include. The `pd_common` component rejects an unset or other value.
- The core sources build for both families. The light sources build only for `light`, and a power
  build embeds no light asset.
- The component exports exactly one PUBLIC definition, `PD_FAMILY_LIGHT=1` or `PD_FAMILY_POWER=1`,
  and a power build adds the product main directory to the include path.
- `pd.h` refuses a build with both or neither definition. The descriptor `family` value is constant
  metadata; `pd_start` refuses a mismatch before any family output can energize.

The core header keeps the core scalar types, lengths, settings, network, HA, and log contracts.
Printer enums, structures, name and discovery APIs, and the printer settings type move to the
light-only `pd_printer.h`, which `pd.h` includes in a light build only. `pd_light.h` stays light-only.
The settings struct keeps `printer` and `light` in their current positions for light and holds only
`pwr` after `ha` for power. The capture structs hold the light records or a power snapshot as the
family requires.

### 5.2 PWR modules

| File | Owner of | Notes |
|---|---|---|
| `app_main.c` | Product descriptor | Family `power`, hostname `pandapwr`, AP prefix `PandaPWR-`, HA id `panda_pwr`, stock project names `panda_pwr` and `espnow_example`. |
| `pwr_board.h` | Pin constants | Section 4. |
| `pwr_control.c`, `pwr_control_logic.c` | Relay, USB1, follow, countdown, auto power-off | One task. Bounded command queue, admitted with a deadline and a completion slot. Single writer of GPIO7 and GPIO18. The logic unit is pure and host-tested. |
| `pwr_meter.c`, `pwr_meter_logic.c` | HLW8110 driver and energy total | No task: polled from `pwr_control` at 1 s, at most one UART transaction between queue and trip checks. The logic unit holds the frame codec, conversions, and energy modes. |
| `pwr_protect.c` | P1, P1b, P2, P4, P5, P7, P8, profile | Pure. Called from the owner loop with an explicit time and settings. |
| `pwr_persist.c` | Record write planning and the ESP adapter | Pure plan, then NVS set and commit. `relay_last`, `protect_trip`, and energy records. |
| `pwr_settings.c` | `pwr` settings codec | Pure. Defaults, patch, JSON, diff, family rejection, and the OTA output gate. |
| `pwr_types.h` | Pure power types | Settings, snapshot, commands, meter samples, protection and persistence state. Never includes `pd.h` or an ESP-IDF header. |
| `pwr_ext.c` | Extension functions of section 5.1 | Startup stages, settings stage calls, OTA gate, button hook. |
| `pwr_web.c` | State and web extension parts | The `power` state object, the `features` flags, and the API commands. |
| `pwr_ha.c` | Home Assistant extension parts | Discovery components, state `config`, command topics, and payload checks. |
| `pwr_touch.c` | ESP-NOW link to the Panda Touch | Phase 4. Not present in phase 3. |
| `pwr_indicator.c` | Status LED | Phase 4 or later, blocked by gap G1. Not present in phase 3. |

`pwr_control` is the only task the power extension adds. The meter poll, the countdown tick, and the
protection check run in it. This keeps the RAM cost to one stack (section 10).

### 5.3 Startup

1. `app_main`: outputs off (section 4), then `pd_start`.
2. Core: NVS init (no erase), boot guard, netif, event loop, state, settings.
3. Safe mode: network, safe web server. Outputs stay off. Stop.
4. Extension: `pwr_control` task, meter init, read the lockout record (section 6.7), apply
   `relay_boot`. Protection runs from the first meter sample after the relay switches on.
5. Core: network, HA, web. Command producers start only after step 4, so every command finds the
   power owner running.
6. Extension: ESP-NOW and the Touch link when a peer is stored. Phase 3 has no Touch link.
7. Boot guard arms after startup, as today.

With `relay_boot: last`, a boot after a crash or a power cut restores the saved relay state.

## 6. Power control

### 6.1 State

| Field | Type | Persisted |
|---|---|---|
| `relay` | bool | Product NVS key `relay_last`, see 6.4 |
| `usb1` | bool | No |
| `usb1_follow` | bool | Setting |
| `auto_off` | bool | Setting |
| `auto_off_bed_c`, `auto_off_nozzle_c` | u8, °C | Setting. Set by the Touch (cmd 3) and the web UI, echoed in the status frame. The PWR does not use them. |
| `countdown_s` | u32 | Setting (the configured duration) |
| `countdown` | `idle`, `running`, `paused` | No |
| `countdown_left_s` | u32 | No |

USB1 follow: when enabled, USB1 equals the relay state, and a direct USB1 command returns 409.
This replaces the stock "follow the printer light" behavior, which needs printer light state.

### 6.2 Commands

All sources submit one command type to the `pwr_control` queue (depth 8). Each command carries its
source and a deadline 400 ms after it was queued. `pwr_control` discards an expired command before it
changes any output. HTTP and HA wait up to 500 ms for the result:

- Completed: the result.
- Expired before it started, or a full queue: 503 `busy`, and nothing changed.
- Started but not complete after 500 ms: 202 `pending`. The output change goes ahead; the WebSocket
  state shows the result.

`pwr_control` handles at most one meter UART transaction between two queue checks. HA has no reply
channel; its state topic shows the result. The Touch and the button do not wait.

| Command | Effect |
|---|---|
| `relay_set(on)` | Sets the relay. `off` cancels a running countdown. |
| `usb1_set(on)` | Sets USB1. Rejected while follow is on. |
| `follow_set(on)`, `auto_off_set(on)` | Saves the setting through the settings store. |
| `countdown_start(seconds)` | Starts or restarts the countdown, 1..86400 s. |
| `countdown_cancel` | Returns to `idle`. |
| `energy_reset` | Sets the reported energy total to 0 and writes it at once. Touch cmd 5, HA button, web UI. |

### 6.3 Auto power-off

The PWR has no printer data, so it never starts a countdown on its own. It runs one countdown, and
the relay switches off at zero. The countdown is started, paused, and cancelled by:

- **The Touch**, which decides from its own printer connection, using its bed and nozzle limits
  (cmd 3) and the duration (cmd 4). It offers no start control without a print job. The message
  that starts the countdown during a print was not observed (gap G22).
- **Home Assistant**, through the start and cancel buttons, for example from a user automation on
  printer state.
- **The web UI.**

`auto_off` and the two limits are stored values. The Touch and Home Assistant set them, and the PWR
reports them in the status frame and in HA. The Touch uses them to decide whether to start a
countdown. The PWR does not act on them.

When the Touch link is lost, a countdown that the Touch started pauses, and it resumes when the link
returns. A paused countdown never switches the relay. The stock behavior on link loss is not known.
A countdown started from HA or the web UI does not depend on the Touch link.

Phase 3 has no Touch producer. The owner keeps the pause reason bits and the source field for phase 4,
but only Home Assistant and the web UI start or cancel a countdown. The API rejects the deferred
Touch command names as unknown.

### 6.4 Relay persistence for `relay_boot: last`

1. A missing or unreadable `relay_last` record means off.
2. A change to off is written before the command result is returned. If the write fails, the relay
   still switches off, the result reports `persist_failed`, and the write is retried every 5 s.
   Until a retry succeeds, a crash or power cut restores on. This is a known limitation of
   `relay_boot: last` (gap G18). The UI shows it while it lasts.
3. A change to on is written after 5 s without further change. A power cut inside these 5 s
   restores off, the safe direction.
4. Safe mode and the boot-time output initialization never write the record.
5. A stored protection lockout (section 6.7) overrides `relay_boot`: the relay stays off.

### 6.5 OTA

OTA overrides every other countdown rule. While an upload runs, no path except a protection trip
(section 6.7) changes an output: `pwr_control` rejects relay, USB1, countdown, and
setting commands that affect outputs (`usb1_follow`, `auto_off`, `relay_boot`) with 409 `ota`, and
suspends both auto power-off drivers. A running countdown pauses with the reason `ota`. At the start
it writes `relay_last` and the energy total; a failed write is logged and does not stop the upload.
A countdown keeps a set of pause reasons (`touch_lost`, `touch_cmd`, `ota`) and runs only when the
set is empty. A Touch reconnect during an upload clears `touch_lost` but not `ota`. After a failed
upload, `ota` is cleared. After the reboot, `relay_boot` applies as on any boot.

### 6.6 Indicator and button

Phase 3 has no indicator and no button input. The descriptor sets `button_gpio` to -1, and the
firmware neither configures nor reads GPIO6. Gap G12 covers the polarity and pull measurement.
The logical button command source and the short-press hook exist for tests and phase 4; no GPIO
producer calls them. Do not claim a working button or indicator in a phase 3 build.

Button (GPIO6), new timings chosen for this firmware. Debounce 50 ms. A gesture acts on release,
and only the longest reached threshold acts. A hold never toggles the relay.

| Gesture | Action |
|---|---|
| Press under 1 s | Toggle relay |
| Hold 3 to 10 s | Touch bind mode for 60 s |
| Hold over 10 s | Hotspot recovery (same as the light products' AP action) |

The stock 8 s factory reset is not copied. Factory reset stays in the web UI.

Indicator states, once gap G1 is closed: off, relay on, bind mode, Touch link error, hotspot, OTA.
A protection trip has its own indicator state.

### 6.7 Protection

The load on the owner's PWR is a printer and a BIQU Panda Breath chamber heater on the same AC
outlet. The Breath has a 300 W PTC heater (330 W operating power), a PTC temperature limit of
105 °C, a 60 °C chamber maximum, its own thermal monitor, and a timed filament drying mode
([BTT wiki](https://global.bttwiki.com/Panda_Breath.html)). All limits apply to the combined load.

Protection is a backup layer. It samples once per second, so it cannot clear a short circuit, and it
stops while the firmware is hung until the watchdog restarts it.

| ID | Check | Trip condition | Default |
|---|---|---|---|
| P1 | Overpower | Power at or above `limit_w` for `limit_s` seconds | `limit_w` unset (check off), `limit_s` 30 |
| P1b | Sustained elevated load | Power at or above `sustained_w` for `sustained_min` minutes | Off until set |
| P2 | Current ceiling | RMS current at or above 8.1 A (the 9 A rated load current of the IEC-C13 output, from the manual, minus 10 %) for 5 s. Not configurable. The 5 s delay is provisional until an inrush measurement of the combined load. A transient of five samples that ends before 5 elapsed seconds does not trip; the check uses elapsed time, not a sample count. | Always on |
| P7 | Emergency off | Command `protect_trip` from HA or the web UI | Available |

The owner's mains is 110 V. There, 8.1 A is about 890 W. The owner saw about 550 W (about 5 A)
while the printer and the Breath warmed up, as reported by the stock firmware. That is the starting
point for profiling: `limit_w` goes above the measured peak with a margin (section 7, gap G5), and
`sustained_w` between the normal printing draw and the warm-up peak.

Timer rules for P1, P1b, P2:

- Only new valid samples count, by their monotonic timestamp. A repeated or stale sample is ignored.
- A valid sample below the threshold resets the timer. An invalid sample neither adds nor resets.
  Unknown power is never treated as zero.
- The relay switching off, the relay switching on, and a change of the check's settings reset its
  timer.
- The duration is measured from the first sample at or above the threshold.

P1b exists because a heater switch that fails on keeps the total at heat-up level indefinitely,
while a normal heat-up ends. Set `sustained_w` above the normal draw while printing with the Breath
holding temperature, and below the heat-up peak. Set `sustained_min` above the longest normal
heat-up. The profiling readout below gives these values. Long continuous Breath draw (cold room,
drying mode) is normal, so a "no cycling" detector is not used.

Trip path. Trips do not use the command queue, so they cannot expire, wait behind routine commands,
or be rejected by the OTA or follow gates:

- An automatic check trips inside the `pwr_control` loop, right after the sample that meets it.
- `protect_trip` sets an atomic pending-trip flag and wakes `pwr_control`. The loop checks this flag
  first in each iteration and after each UART transaction or NVS write.

Every trip, including during an OTA, in this order:

1. Switch the relay off. USB1 follows if `usb1_follow` is on.
2. Latch the trip in RAM: check ID, value, uptime, and a new trip generation number.
3. Discard every queued on command that was admitted before this trip.
4. Cancel a running countdown.
5. Publish the trip to HA and the web UI.
6. Write `relay_last` off and the lockout record (`psfw` key `protect_trip`). A failed write sets
   `persist_ok` false in the state, and the write is retried every 5 s for this generation only.

Lockout (P4):

- The RAM latch and the lockout record keep the relay off. At boot, a lockout record, or a record
  that cannot be read, blocks `relay_boot` `on` and `last`.
- Any explicit on command admitted after the trip, from the Touch, HA, the web UI, or the button,
  clears the latch and the record and switches the relay on. The command result and the event log
  name the source. Clearing ends the pending retries of that generation. If the clearing write
  fails, the relay stays on for this boot, and the next boot keeps it off.
- No automatic path switches the relay on while the latch or the record exists.
- The state shows the trip from the RAM latch, independent of the write result, with `persist_ok`.

The Touch cannot show a trip: the status frame has no field for it, so the Touch shows the relay as
off. HA and the web UI report the reason.

Other checks:

- **P5, welded relay:** the relay is off, and current above 0.05 A continues for 3 s. Raise an alert
  in HA and the web UI. The PWR cannot cut the load in this case.
- **P8, meter failure:** the last valid meter sample is 60 s old while the relay is on. Raise an
  alert. With `meter_fail_off` on, trip when the last valid sample is `meter_fail_min` minutes old.
  The trip does not need a valid sample.

Profiling readout, RAM only, reset from the web UI: peak power, the longest continuous time above
`limit_w` and above `sustained_w`, and the 1-minute average. The web UI shows them next to the limit
settings.

All checks run in the `pwr_control` 1 s loop. No task is added.

## 7. Meter

Driver for the HLW8110 command set on UART1 at 9600 8E1. The register map, commands, and stock
conversion are in [README.md](README.md#power-metering).

1. Init: reset, write-enable, select channel A, write SYSCON, EMUCON, EMUCON2, register 0x1D, IE
   with the stock values, write-protect, read back and verify.
2. Read the factory coefficients RmsIAC, RmsUC, PowerPAC, and EnergyAC once. A failed read or a zero
   coefficient fails the meter, which then reports null values. A coefficient checksum check is
   added only if the checksum register is confirmed (gap G14).
3. Poll once per second: RmsU, RmsIA, PowerPA, Energy_PA, Ufreq. Each UART transaction has a 100 ms
   timeout. Use the stock formulas, including the 0.51 board constant.
4. Validity by age: a value is valid while its last good sample is under 3 s old.
5. Energy: read the 24-bit Energy_PA pulse count and add the difference to the previous reading,
   modulo 2^24, converted with `EnergyAC / 2^29 / 0.51` kWh per pulse. With a running counter the
   driver never clears it, so a failed or repeated read cannot count pulses twice. If the stock
   EMUCON2 value puts the chip in read-clear mode, each read is the difference itself, and a lost
   response loses those pulses (gap G16). Keep the remainder below 1 mWh in RAM.

   The pure unit has three explicit modes: unknown, running 24-bit, and read-clear 24-bit. Host
   tests cover the wrap, repeat, first-baseline, lost-response, remainder, and reset rules. The
   production build stays in unknown until the counter semantics are verified. In that mode the
   meter still reports instantaneous values and protection still runs, but no pulse is added.
6. Energy persistence: the total lives in RAM in mWh. The **reported** total is the last value
   written to NVS key `energy` in `psfw`. A write happens when the last write is at least 60 s old
   and the RAM total is either 10 Wh above the reported total, or above it at all and the last write
   is 30 minutes old. One extra write happens before an OTA reboot. So the reported total never
   decreases (R6). A power loss loses the unwritten part. A failed write keeps the old reported
   total and retries at the next check.
   The reported total is available only while counting is verified and the committed record is
   readable. It is null when the record is unreadable; an explicit reset repairs the record, but the
   value stays null in phase 3 because counting is gated off. Never report the RAM total as if it
   were committed.
7. Expose `meter_valid` and `meter_age_s`. An absent or stale value is null, never zero.

The 0.51 constant, the current scale, and HFConst are taken from stock. Accuracy is checked
against a reference meter in the hardware gate (gap G5).

## 8. Panda Touch link

Phase 3 does not implement this section. A phase 3 build has no ESP-NOW link, no bind procedure, and
no Touch commands or subscriptions. Section 11.1 lists the deferred command names, which answer 404.
The link design stays here for phase 4.

### 8.1 Protocol summary

All facts below are **Decoded** from both stock images and **Observed** in captures. The rows marked
**Verified** were run against the owner's Panda Touch on 2026-11-05 with a clean-room emulator on an
ESP32-S3 (section 15).

| Layer | Detail |
|---|---|
| Transport | ESP-NOW over the STA interface on the current Wi-Fi channel |
| Keys | Fixed vendor PMK and LMK, the same on every PWR and Touch. Values are in the stock images. |
| Envelope | Every ESP-NOW message is a 12-byte header and a body: `type`, `state`, recipient magic (`E0` PWR, `E1` Touch), sender class (`CE` PWR, `D8` Touch), flags (`0F` PWR, `01` Touch), destination MAC (6), body length. **Verified** |
| Advertisement | PWR to broadcast every 2.0 s while unbound, unencrypted: header `01 01 E1 CE 0F FF..FF 4D`, body 77 zero bytes. **Verified** |
| Bind reply | Touch to broadcast, unencrypted: header `00 01 E0 D8 01 <PWR MAC> 00`. The PWR accepts it when the MAC matches its own. **Verified** |
| Peer | After the reply, the PWR removes the broadcast peer and adds the Touch MAC with encryption, channel 0, STA interface. **Verified** |
| Frame | Body of `05 05` messages: `AA cmd len data CRC16 5A A5`. CRC-16/MODBUS over `cmd len data`, **low byte first** (141 of 141 Touch frames). Total `len + 7`. **Verified** |

Message sequence after the bind reply, all encrypted, all PWR headers `.. .. E1 CE 0F <Touch MAC> len`:

| Step | Sender | Header type, state | Body | Status |
|---|---|---|---|---|
| 1 | PWR | `04 04` | none | Hello. **Verified** sent; the Touch answers with step 2 on a first bind. |
| 2 | Touch | `04 04` (or `03`) | 103 bytes: SSID (33), password (65), u32, flag | Wi-Fi details. **Observed** on the first bind only. |
| 3 | PWR | `05 05` | none | Link up. **Verified**: the Touch starts polling within 0.5 s of this message. |
| 4 | PWR | `08 05` | none | Keepalive, then every 5 s. **Verified** accepted. |
| 5 | Touch | `05 05` | cmd 1 frame, every 1 s | Poll. **Verified** |
| 6 | PWR | `05 05` | cmd 1 status frame, 67 bytes | Reply. **Verified**: the Touch shows the values. |
| — | Touch | `08 05` | none | Keepalive, about every 6.7 s. **Verified** |
| — | Touch | `04 05` | 2 bytes `5A A5` | Unbind. **Observed** when the user unbound on the Touch; the Touch stopped polling after it. |

The PWR sends step 3 after step 2 arrives, or 1 s after step 1 when no step 2 arrives. The emulator
waited 3 s and three tries before step 3, which caused the 6.6 s delay before data appeared.

Commands:

| cmd | Direction | Data | PWR action |
|---|---|---|---|
| 1 | Touch → PWR, every 1 s | none | Reply with the status frame (cmd 1, 60 bytes). **Verified** |
| 2 | Touch → PWR | selector, value | 0 relay, 1 auto power-off, 2 work mode, 3 USB1, 4 USB1 follow. **Verified** for 0, 1, 2, 3. The Touch sent selector 2 value 0 together with relay off. |
| 3 | Touch → PWR | index, value | Auto power-off temperature limits. Index 0 bed, index 1 nozzle. Value = °C × 2, low bit a flag (0 in all tests). **Observed**: bed 20 °C sent `00 28`, nozzle 50 °C sent `01 64`. |
| 4 | Touch → PWR | u32 LE seconds | Countdown duration A and B. **Verified** with 60 s. |
| 5 | Touch → PWR | none | Reset energy usage (Touch "RST Usage"). **Observed** 6 s after the user pressed it; matches the stock `reset_usage` command. |
| 8 | Touch → PWR | AA-framed Wi-Fi details | A second path for the step 2 data, used by the Touch Wi-Fi code. Not seen in the test. |

Status frame payload (60 bytes):

| Offset | Content | Source in this firmware |
|---|---|---|
| 0 | Status bits (stock: bits 7, 9, 10 of an internal flag word). The emulator sent bit 0 = relay, and the Touch showed the switch states correctly. | Gap G3 |
| 1..16 | Station IP, ASCIIZ | `pd_net` |
| 17..19 | Zero | — |
| 20..39 | Voltage, current, power, energy, frequency, float32 LE | `pwr_meter`. Unknown values send 0. |
| 40..59 | Stock `pwr_config` block: +0 relay, +1 auto-off, +2 mode, +3 USB1, +4 follow, +5..7 pad, +8 bed limit, +9 nozzle limit (both °C × 2 as in cmd 3), +10..11 pad, +12 countdown u32, +16 countdown u32 | `pwr_control` |

### 8.2 Link states

| State | Behavior |
|---|---|
| `disabled` | No ESP-NOW. Default when no peer is stored. |
| `binding` | Broadcast peer, channel stepping with one advertisement per channel step (section 8.3), for 120 s or until a reply. Entered by the button or the UI. Bind replies are accepted only in this state. On timeout, return to the previous state (`disabled`, or `hello` with the old peer). |
| `hello` | Encrypted peer added. Send step 1. Send step 3 when step 2 arrives or after 1 s. Repeat steps 1 and 3 every 5 s until the first poll. |
| `linked` | Answer cmd 1. Apply cmd 2 to 5 through `pwr_control`. Send the keepalive every 5 s. On the unbind message, delete the peer and go to `disabled`. |
| `lost` | No frame for 10 s. Keep the peer, show a notice in the web UI and HA. Return to `linked` on the next frame. The Touch itself shows no offline state: in a 2-minute silence it kept showing the last values (**Observed**). |

Admission, in two layers:

1. Envelope: the length is at least 12, the body length matches, and the recipient magic is `E0`.
   In `binding`, only a bind reply naming this PWR is accepted, from any sender; its sender becomes
   the candidate peer. In every other state, only messages from the stored or candidate peer are
   accepted. ESP-NOW drops unencrypted frames from an encrypted peer.
2. Body: header-only messages (keepalive), the 2-byte unbind, and the 103-byte Wi-Fi details need no
   further check. An `AA` body must pass the length, head, tail, CRC, and command-number checks.

The stored peer is one product NVS record in `psfw`, key `touch_peer`: the Touch MAC and the channel
of the bind reply, or absent. Bind writes it; unbind (web UI, HA, or the Touch unbind message) deletes
it. It is not part of the settings record. A failed write keeps the link up for this boot and reports
the error. Stock `esp_bind` is not read or written.

After a reboot with a stored peer, the PWR adds the encrypted peer and sends step 1. **Observed**: the
Touch polled 20 ms later, without a new bind or Wi-Fi details.

### 8.3 Channel ownership

ESP-NOW only works on the channel the PWR radio is on, and the PWR has one radio. The Touch uses the
channel of its own access point. Two devices on the same SSID can still use different channels: a
mesh or multi-AP network can place them on different access points, and a roam can change the
channel at any time. The stock firmware has the same limitation.

`pd_net` stays the only owner of the channel. `pwr_touch` asks it for these actions and never sets
the channel itself.

1. **Pairing finds the Touch channel.** In `binding`, `pd_net` steps through the channels allowed
   by the configured country and advertises on each, 3 s per channel, so that a user's accept tap
   reaches the PWR. Station traffic pauses while this runs. The channel of the bind reply is stored
   with the peer. **Observed** with 0.5 s per channel: the bind worked on channel 1, but the user had
   to accept three times, because two replies arrived while the emulator was on other channels.
2. **Prefer an access point on the Touch channel.** After pairing, and at each station connect,
   `pd_net` scans for the saved SSID and connects to an access point on the stored Touch channel when
   one exists.
3. **Report a conflict.** If no access point with the saved SSID is on the Touch channel, Wi-Fi and
   the Touch link cannot both work. The web UI and HA show "Touch on channel Y, Wi-Fi on channel X".
   Setting `touch.link_priority`, default `wifi`, decides which one the PWR keeps. Protection runs
   locally in either case.
4. **Recover after a roam.** When the link is `lost` and Wi-Fi is up, `pd_net` checks whether its
   access point is still on the stored channel. If the PWR roamed, it moves back to an access point on
   the Touch channel. If the Touch moved, the PWR cannot follow without dropping Wi-Fi; it shows
   "Touch link lost" and offers a re-pair, which repeats point 1.
5. **No station network yet (hotspot setup).** The Wi-Fi details from step 2 are saved as the station
   network and the PWR joins it (D5). The password is stored like any station password and never
   logged. The Touch sent them on the first bind only, so they cannot replace the setup wizard.

### 8.4 What is not implemented

- Stock HTTP routes for the Touch fallback (D6).
- Work-mode switching. cmd 2 selector 2 is accepted and ignored.

## 9. Settings

The PWR settings record is the core record plus a `pwr` section, stored as today in `psfw`/`cfg`
as a sparse patch. A light build rejects a root `pwr` member, even when it is null or empty, with
`pwr is not a setting of this product`. A power build rejects `light`, `source`, and `printer` with
`<key> is not a setting of this product`. The before-validation rule is deliberate: a stored record
of the other family falls back through the existing invalid-record handling and is not erased.
Unknown root members are still ignored; the rule covers only the absent family members.

```json
"pwr": {
  "relay_boot": "last",
  "usb1_follow": false,
  "auto_off": false,
  "countdown_s": 60,
  "auto_off_bed_c": 0, "auto_off_nozzle_c": 0,
  "touch": {"link_priority": "wifi"},
  "protect": {
    "limit_w": null, "limit_s": 30,
    "sustained_w": null, "sustained_min": 20,
    "meter_fail_off": false, "meter_fail_min": 10
  }
}
```

| Field | Range | Default |
|---|---|---|
| `relay_boot` | `off`, `on`, `last` | `last` |
| `usb1_follow` | bool | `false` |
| `auto_off` | bool | `false` |
| `countdown_s` | 1..86400 | 60 |
| `auto_off_bed_c`, `auto_off_nozzle_c` | 0..127 | 0 |
| `touch.link_priority` | `wifi`, `touch` | `wifi` |
| `protect.limit_w`, `protect.sustained_w` | null (off), or 10..3000 W | null |
| `protect.limit_s` | 5..600 | 30 |
| `protect.sustained_min` | 1..240 | 20 |
| `protect.meter_fail_off` | bool | false |
| `protect.meter_fail_min` | 1..120 | 10 |

Runtime values (relay, countdown left, meter, link) are state, not settings. `relay_last`,
`energy`, `touch_peer`, and `protect_trip` are separate keys in `psfw`, so the settings record is not
rewritten for runtime changes.

## 10. Printer data and RAM budget

### 10.1 Measurements

The C2Build spike built the shared firmware for ESP32-C2 with the PWR partition table
(**Observed**):

| Item | Value |
|---|---|
| App image | 1,034,272 B of 1,310,720 B (78.9%) |
| Static DIRAM free | 83,940 B, or 103,822 B with reduced Wi-Fi and lwIP buffers |
| Task stacks created at boot | 73,216 B |
| ESP-NOW cost | 2,352 B flash, about 1 KB RAM (Inferred) |

### 10.2 Budget

Inferred from documented ESP-IDF figures. The C2 runtime figures must be measured (gap G4).

| Item | Bytes |
|---|---:|
| Static DIRAM free, reduced buffers | 103,822 |
| Wi-Fi static RX (6) and typical dynamic buffers | −19,200 |
| Core tasks: net, httpd, mDNS (2), lwIP, event, esp_timer, FreeRTOS timer | −30,208 |
| `pwr_control` task | −3,072 |
| HTTP buffers, ESP-NOW | −2,536 |
| **Free before MQTT** | **48,806** |
| HA MQTT client: task, buffer, smaller `ps_ha` task (4 KB) | −11,264 |
| **Free with HA** | **37,542** |
| Direct Bambu: TLS session, MQTT client, `ps_printer`, `ps_bambu` | −35,837 |
| **Free with HA and direct Bambu** | **1,705** |

The main task stack is not counted: ESP-IDF frees it when `app_main` returns. The table excludes
lwIP TCP window peaks (up to 11.5 KB for each active connection) and heap fragmentation, so real
margins are smaller.

Under load the estimate falls below R7. One browser loading the UI and the HA connection can each
hold a full TCP send window. With the default 5,760-byte windows this leaves about 14 KB. The PWR
build therefore halves the lwIP TCP send and receive windows to 2,880 bytes and limits the HTTP
server to 3 sockets, which leaves about 26 KB at that peak. This is the planning basis for R7.

The 103,822-byte static figure also needs Wi-Fi code moved out of IRAM
(`CONFIG_ESP_WIFI_IRAM_OPT` and `CONFIG_ESP_WIFI_RX_IRAM_OPT` off). This lowers Wi-Fi throughput,
which a power switch does not need. The C2Build report lists the full sdkconfig set.

Moving Wi-Fi code out of IRAM also affects flash operations: Wi-Fi interrupts wait while the cache is
off during OTA and NVS writes. The C2Build spike pairs this change with
`CONFIG_SPI_FLASH_AUTO_SUSPEND`. Both are checked in the gates below (gap G17).

Feasibility gates on a real ESP32-C2:

1. End of phase 3, without the Touch link: idle free heap at least 36 KB (30 KB plus a 6 KB
   allowance for ESP-NOW and the Touch link), and minimum free heap at least 22 KB with HA
   connected, a browser loading the UI, and an OTA running. If it fails, the design is revisited
   before phase 4.
2. End of phase 4: R7 in full, with the Touch linked. The Touch link keeps working during an OTA.

Core changes this budget assumes:

1. The PWR build leaves out `pd_printer`, `pd_bambu`, `pd_ssdp`, and `pd_relay` (D3). `ps_dns` runs
   only while the hotspot runs.
2. `ps_web_push` runs as an httpd work item, not as a task.
3. `ps_ha` shrinks from 8 KB to 4 KB after measuring its high-water mark.
4. The light products keep their current task set. These changes are measured on both families.

### 10.3 Decision D3

Decided: the PWR uses no printer data. It exposes the same controls and values as the Touch does,
over Home Assistant MQTT and the web UI. Printer-aware power-off is done by the Touch, or by a Home
Assistant automation that uses the PWR entities.

Direct Bambu MQTT would also not fit: it needs one TLS session with a 16 KB input buffer, and the
budget above leaves about 1.7 KB with it.

Consequences:

- `pd_printer`, `pd_bambu`, `pd_ssdp`, and `pd_relay` are not built for PWR. This removes the
  `ps_printer`, `ps_bambu`, `ps_ssdp`, and `ps_relay` tasks without changes to those modules.
- The PWR settings have no printer source. The printer steps of the setup wizard and the printer
  screens are hidden.
- `pd_ha` does not subscribe to printer-input topics in the PWR build.

## 11. HTTP, WebSocket, and UI

### 11.1 API

The core routes stay: `/`, `/ws`, `/ota`, `/api/settings`, `/api/info`, `/api/state`,
`/api/command`, scans, log, captive probes. Light-only routes and fields are absent in a PWR build.

`/api/info` adds `"light": false, "power": true, "touch": false` to the `features` object in phase 3,
after the core `diagnostics` member. A power build has no `audio`, `logo`, or `ring` member. The
light products send `"light": true, "power": false, "touch": false`. Phase 4 changes the PWR `touch`
value to true when the link exists. Existing keys and their order do not change. This is the only addition to the light wire
contract (R11). The UI treats a missing `features` object as a light product, so older firmware keeps
working with a newer UI.

`/api/state` adds one `power` member:

```json
"power": {
  "relay": false, "usb1": false, "usb1_follow": false, "auto_off": false,
  "countdown": "idle", "countdown_left_s": null,
  "relay_persist_ok": true,
  "meter": {"valid": false, "age_s": null, "voltage_v": null, "current_a": null,
            "power_w": null, "energy_kwh": null, "frequency_hz": null},
  "touch": {"state": "disabled", "peer": null, "last_rx_s": null},
  "protect": {"lockout": false, "trip": null, "alerts": [],
              "persist_ok": true,
              "profile": {"peak_w": null, "above_limit_s": 0, "above_sustained_min": 0, "avg_1m_w": null}}
}
```

`trip` is `{"check": "P1", "value": 1234, "unit": "W", "uptime_s": 5678}` while the trip is latched,
and the last trip stays in the event log after a reset. `persist_ok` is false while the lockout write
is failing. `relay_persist_ok` is false while a failed off write of `relay_last` is retried (G18).
`alerts` lists active `welded_relay` and `meter_fail` alerts. `energy_kwh` is null in phase 3 because
counting is gated off (G16). The full field list is normative in [API.md](API.md).

`/api/command` names in phase 3: `relay_set`, `usb1_set`, `follow_set`, `auto_off_set`,
`countdown_start`, `countdown_cancel`, `energy_reset`, `protect_trip`, `protect_profile_reset`.
`relay_set` with `on` clears a lockout. The deferred `touch_bind_start` and `touch_unbind` answer
404. Errors use `{ok:false,error}`: 400 for bad input, 409 for a follow conflict, a relay-off
countdown start, or a running OTA, 503 when the command expired, the queue is full, or a record
write failed (nothing changed or the output changed but the result is not durable), 202 `pending`
when it started but did not complete within 500 ms, 404 for a command the product does not have.
The exact payloads, errors, and HA mapping are in [API.md](API.md).

### 11.2 UI

Phase 3 has no power page. This section describes the phase 5 UI.

- Keep: setup wizard, Wi-Fi, HA broker, device, OTA, log, language, theme.
- Hide in a PWR build: lights screens, light profiles, strip settings, music, DDP, previews, printer
  setup and printer status, and the printer steps of the setup wizard.
- Add a Power screen: relay and USB1 switches, follow setting, meter values with age, countdown
  start and cancel, auto power-off, Touch bind and unbind with link state.
- Add a Protection panel on the Power screen: limit settings, the profiling readout next to them,
  the trip reason and lockout state, active alerts, emergency off.
- Guard navigation by capability, not only the tab list.
- The mock server gains `--product pwr` with the same rejections as the firmware.

Gate: the UI gzip stays at or below 80 KiB. The current asset is about 65 KiB.

## 12. Home Assistant

Device discovery as today, product id `panda_pwr`. Light components are absent.

| Entity | Platform | Notes |
|---|---|---|
| Relay | switch | Commands are not retained. Retained commands are ignored. |
| USB1 | switch | Unavailable while follow is on |
| USB1 follows relay | switch, config | |
| Auto power-off | switch, config | |
| Voltage, current, power, frequency | sensor, measurement | Unavailable when the meter is not valid |
| Energy | sensor, `total_increasing`, kWh | The committed total. Unavailable in phase 3 because counting is gated off (G16); the value is null, not zero. |
| Countdown duration | number, config, s | |
| Countdown remaining | sensor, s | |
| Start countdown, cancel countdown | button | |
| Reset energy | button, config | Same as the Touch "RST Usage". HA treats the drop as a meter reset. |
| Auto power-off bed limit, nozzle limit | number, config, °C | Stored and echoed in phase 3. Used only by the phase 4 Touch. |
| Overpower limit, sustained-load limit | number, config, W | Empty means off |
| Overpower time, sustained-load time | number, config, s and min | |
| Protection tripped | binary sensor, problem | On while the trip is latched. Attributes: check, value and unit, uptime, `persist_ok`. |
| Protection alert | sensor, diagnostic | `none`, `welded_relay`, or `meter_fail` |
| Emergency off | button | Trips and locks out like P1 |

Phase 3 has no Touch link, so no Touch entity and no link state exist. The link state is shown in the
web UI in phase 4.

The discovery document uses the existing device envelope: `homeassistant/device/panda_pwr_<mac12>/config`.
The state topic is `panda_pwr/<mac12>/state` and the availability topic with the last will is
`panda_pwr/<mac12>/availability`. The exact object ids, command topics, payloads, units, and
availability rules are normative in [API.md](API.md). No printer, light, identify, or Touch entity
exists in the phase 3 PWR build.

## 13. Install, update, and recovery

| Path | Method | Evidence |
|---|---|---|
| Stock to open | POST the open image as the raw body to stock `/setotadata` on `http://<pwr-ip>/`. Stock writes the inactive slot (app0 on the owner's unit), sets it as boot, and replies `update succeed`. Power-cycle the PWR. | Decoded handler, boot spike |
| Open to open | Repository `/ota` with project-name checks | Existing core |
| Open to stock | Upload `panda_pwr-v1.0.0.1.bin` to `/ota`. `pd_ota_check` accepts the stock project names. | Existing core |
| USB recovery | `esptool write-flash` of one app slot through the WCH bridge, plus otadata as needed | Observed port |

Conditions from the boot spike:

- Stock bootloader is IDF 5.1.1 with no secure boot, no flash encryption, and no rollback. It
  honours otadata.
- The image must be built for esp32c2, 4 MB, DIO 60 MHz, 64 KB MMU page, chip revision range
  including v1.2, and must be at most 0x140000 bytes.
- An IDF 5.5.5 app should boot under this bootloader (Inferred). The first bench install proves it.

`tools/install-from-stock.sh pwr <host>` and `tools/restore-stock.sh pwr <host>` follow the
product-local script rules. The first OTA from open firmware overwrites the stock image in the
other slot. The restore path therefore uses the published stock image.

NVS: the 20 KB partition already holds stock namespaces `nvs` and `phy`. This firmware uses `psfw`
and never erases. Free-space check is gap G6.

## 14. Implementation plan

Each phase ends with the stated gate. Device writes need user approval.

| Phase | Work | Gate |
|---|---|---|
| 0 | Approve the AGENTS.md changes of section 16 and the decisions D1 to D9 | Done 2026-11-05 |
| 1 | Extract core and light extension. No behavior change. | Done 2026-11-05: Status and Jetpack v2 build, all host tests pass, settings and payload differential comparison identical. |
| 2 | Let the core build without `pd_printer`, `pd_bambu`, `pd_ssdp`, and `pd_relay`. Run `ps_dns` only with the hotspot. Move web push to httpd work. | Done 2026-11-05: host tests pass, the core links without printer objects, settings and payload comparison identical, Status 0.7.9 checked on hardware. The captive portal on hardware is still to check. |
| 3 | Packaging: let `tools/build.sh` handle an `install/` directory with no extra `.bin` files. PWR target: metadata, partitions, power extension without Touch, meter driver, protection. | Software: `bash test/tools/run.sh` passes; `./tools/build.sh pwr` passes; host tests for the settings codec, control state machine, command deadlines, relay persistence, energy wrap, meter conversion, and each protection check with generated power traces: trip timing, the 5 s inrush delay (including a five-sample transient test), lockout across reboot with each `relay_boot` value, lockout clear by each source, and trip during OTA. The light builds and differentials stay unchanged. Hardware: feasibility gate 1 (section 10.2) is pending; the owner deferred it. |
| 4 | Touch link | Envelope and frame host tests with the observed CRC vector. Bench test with the real Touch: bind with channel stepping, reconnect after reboot, unbind, the access-point policy of section 8.3 on a multi-AP network, and G22. Feasibility gate 2. |
| 5 | UI Power screen and mock | Browser check against the mock. Gzip ≤ 80 KiB. |
| 6 | Hardware gate on the owner's PWR. G2 first, with no mains load. | R1 to R10 and R12 checked. P1 and P2 tripped with a resistive test load, not the printer. |

### Phase 3 software results

The table records the checks that ran in this worktree. It is not a hardware result.

| Check | Observed result |
|---|---|
| Packaging and offline tool tests | `bash test/tools/run.sh`: 745 passed, 0 failed. |
| Power host suites | `pwr_settings` 166, `pwr_control` 5,487, `pwr_meter` 294, `pwr_persist` 185, and `pwr_protect` 290 checks; all pass. |
| Existing host suites | The eight light suites pass: audio, bootguard, ddp, fx, ota, printer, relay, settings. |
| Light builds | `./tools/build.sh status fullclean` and `./tools/build.sh jetpack_v2 fullclean` pass. |
| PWR build | `./tools/build.sh pwr fullclean` passes with no warning. Image 927,376 B of the 1,310,720 B slot (70.7%); DIRAM 89,746 B used, 101,598 B free; flash code 704,088 B, flash data 161,232 B. The ELF has no light, printer, Bambu, SSDP, DDP, audio, or LED-strip symbol. |
| Light settings differential | 397,934 lines byte-identical to commit `0760d60`. The only allowed differences are root `pwr` rejections: 262 API cases and one stored record. |
| Light web and HA differential | HA documents byte-identical. `/api/info` differs only by the three appended `features` members. |
| Feasibility gate 1 | Not run. It needs an authorized device session with no mains load. |
| Hardware checks | None. The relay, USB1 output, HLW8110 UART, and protection timing are unverified on a device. |

## 15. Spike results

| Spike | Result | Report |
|---|---|---|
| Repository architecture | Core and light code are coupled in startup, settings, web, HA, button. Seams of section 5. | `repo-arch.md` |
| C2 build | Builds for esp32c2 after removing light, audio, and a diag efuse use. Fits the slot. RAM is the constraint. | `c2-build.md` |
| Stock PWR decode | Pins, command map, status payload, CRC, bind, OTA handler | `pwr.re.md` |
| Touch decode | Same frame codec. 1 s cmd 1 poll. Printer logic stays in the Touch. HTTP is a fallback. | `touch-re.md` |
| Boot chain | Security features off, otadata honoured, rollback off. An IDF 5.5.5 app should boot in either slot (Inferred: format check, not flashed). | `boot.md` |
| Touch post-bind decode | 12-byte envelope, hello and link-up messages, keepalive. Its high-byte-first CRC reading was wrong; the observed frames are low byte first. | `postbind-touch.md` |
| Touch emulator | Passed on run 4. A clean-room implementation on an ESP32-S3 bound with the real Touch. The Touch showed the emulated meter values, and relay, USB1, auto power-off, and countdown worked from the Touch. | `emulator-test.md` |

Reports are scratch files of the 2026-11-05 session in `/tmp/pwr-spikes/`. They are not part of the
repository.

## 16. Repository rule changes

Approved 2026-11-05. Applied to AGENTS.md in phase 3, including the change from documentation-only
to an experimental target:

| Rule | Change |
|---|---|
| "Do not add authentication, signing, or encryption." | Exception: the vendor fixed-key ESP-NOW CCMP of the Panda Touch link. |
| "Do not extend the lighting API or settings to PWR." | Keep. Add: PWR uses the shared core and its own power API and settings. |
| "Shared light firmware stays in `components/pd_common/`." | The shared core and the light extension stay there. PWR code stays in `products/pwr/main/`. |
| "Do not add a speculative capability system." | Permit the two implemented families, light and power. Keep the ban otherwise. |
| `docs/API.md`, `docs/DESIGN.md` scope | Keep light scope. Add `products/pwr/API.md` for the power contract. |
| Device safety section | Add a PWR section: chip check, slots, otadata at 0xe000, HTTP install path. |
| PWR listed as documentation-only (overview, Key Directories) | Changed to an experimental target in phase 3. |
| UI types and mock aligned with `docs/API.md` | Align the light parts with `docs/API.md` and the power parts with `products/pwr/API.md`. |

## 17. Open gaps

| ID | Gap | Blocks | Next step |
|---|---|---|---|
| G1 | Status LED pin and driver | Indicator | Photograph the board near the module, or probe pins while stock firmware changes color |
| G2 | Relay state during reset and boot ROM | R1 | Bench check with the relay load disconnected |
| G3 | Status byte 0 bit meaning. Bit 0 = relay worked in the test. Bits for other states are not known. | Exact stock parity | Compare against the stock PWR with the Touch |
| G4 | C2 runtime heap | R7 | Phase 3 feasibility gate, on an ESP32-C2 development board or the PWR with approval |
| G5 | Meter accuracy | R5 | Compare with a reference meter |
| G6 | NVS free space with stock records | R9 | Read-only NVS page statistics from the existing dump method |
| G7 | Resolved 2026-11-05: the Touch shows no offline state; it kept the last values during a 2-minute silence. The PWR-per-Touch limit stays unknown and does not block. | — | — |
| G8 | IDF 5.5.5 app boot under the stock bootloader | R10 | First bench install |
| G9 | Resolved 2026-11-05: cmd 5 is reset energy usage. Unbind is a separate message (`04 05`, body `5A A5`). | — | — |
| G10 | Resolved 2026-11-05: after a reboot, re-adding the stored peer and sending step 1 restored polling in 20 ms. | — | — |
| G11 | Partly resolved 2026-11-05: channel stepping found the Touch on channel 1. The dwell per channel must allow for the user's accept delay (section 8.3). Bind from hotspot mode is not tested separately. | Pairing UX | Phase 4 bench test with 3 s per channel |
| G12 | Button polarity and pull on GPIO6 | Button driver | Read the pin level with the stock firmware, pressed and released |
| G13 | Resolved 2026-11-05: cmd 3 carries the bed (index 0) and nozzle (index 1) limits as °C × 2. The low bit was always 0; its meaning is unknown. | — | — |
| G14 | HLW8110 coefficient checksum register | Meter self-check | Datasheet or stock decode |
| G15 | Station behavior while `pd_net` steps channels for binding, and the access-point selection of section 8.3 on a multi-AP network | Pairing, link after roam | Phase 4 bench test |
| G16 | Energy_PA counter mode (read-clear or running) under the stock EMUCON2 value, and its width. In read-clear mode, a lost UART response loses pulses; the accepted loss must be decided, or EMUCON2 changed to a running counter. Phase 3 implements the three explicit modes and host-tests them, but the production build stays in unknown. No pulse is added, so `energy_kwh` is null and the HA energy sensor is unavailable. | Energy correctness | Datasheet, or read the register twice on the bench without clearing |
| G17 | Wi-Fi responsiveness during OTA and NVS writes with Wi-Fi code out of IRAM | R7 configuration | Feasibility gates 1 and 2 |
| G18 | A failed off write with `relay_boot: last` can restore on after a crash. Phase 3 implements the immediate off, the off record before the command result, `power.relay_persist_ok`, and the 5 s retry. The restore-on risk remains. | R1 with `last` | Decide whether a second record or a different default is needed after bench tests of NVS write failures |
| G19 | Resolved 2026-11-05: the manual (v1.01) rates the IEC-C13 output at 9 A load current. The 3 A in the FCC report is not the load rating. | — | — |
| G20 | HLW8110 hardware overcurrent or overpower interrupt: stock writes register 0x1D and an interrupt enable value. Whether the interrupt pin reaches a GPIO is not known. | Faster trip than 1 s polling (optional) | Board inspection, or decode stock register meanings |
| G21 | Trip-to-flash window: a power cut between the relay switching off and the lockout write (milliseconds), or a failed write, leaves no record. With `relay_boot` `on`, or `last` with the saved state still on, the next boot switches the relay on. Phase 3 implements the latch, the versioned record, generation invalidation, and the retries. The window remains; no session marker was added. | R12 | Decide after bench tests whether to write a "relay on" session marker before switching on, so that a boot without a clean off record needs an explicit on |
| G22 | The Touch message that starts or pauses the countdown during a print job | Touch-driven auto power-off | Emulator session during a real print with auto power-off on |
