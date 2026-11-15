# Panda PWR replacement firmware — design

Status: implemented through the phase 5 software, not validated on hardware. PWR remains an
experimental product until an implementation passes the acceptance gates in
[Implementation plan](#14-implementation-plan).

Phases 0 to 2 are done. Phase 3 software is implemented in this worktree: packaging, the PWR product
target, the power settings and API, the owner and persistence units, the meter driver, and protection.
Section 14 lists the checks that passed and the ones that did not run. Feasibility gate 1 is pending;
the owner deferred it. No device ran this firmware.

Phase 4 software is implemented in this worktree: the Panda Touch ESP-NOW link, the power-only
channel and access-point policy of `pd_net`, the Touch state, commands, and Home Assistant entities, and
the atomic credential save. Gate 2 is deferred: no ESP32-C2 board exists, and an ESP32-S3 result cannot
satisfy the C2 heap, flash-cache, OTA coexistence, or output-safety gates. The integrated firmware ran on an ESP32-S3
bench build only (section 14, Phase 4 S3 bench evidence); it has not run on a PWR or an ESP32-C2. Gap G22 is decoded from the stock image and implemented, with bench confirmation pending (section 6.3).

Phase 5 software is implemented in this worktree: the shared gzip web UI served at `/` in normal mode, the Power
page with the Protection panel and the Touch panel, the PWR setup wizard (which saves `setup_done`), and the
`--product pwr` mock. It adds no firmware logic beyond the meter energy follow-ups of section 7 (running counter mode, re-init rebase, backward-step rule, and an HFConst check) and the status LED of section 6.6. No browser, build, or host result is a hardware result.

This document describes the target behavior. Where a phase defers a function, the text says so.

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
- Stock HTTP API compatibility for other clients (`/set`, `/get_state`). Exception: `GET /update_ele_data`, which the
  owner's monitoring tool polls, is served read-only.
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
| D6 | Touch HTTP fallback (`/get_power`, `/cmd`, mDNS `pwr_<mac>.local`) | Leave it out of the first version. Add it if hardware tests show ESP-NOW loss. Revised 2026-11-15: `POST /cmd` and `GET /get_power` are added (mDNS is not). A request log on the owner's PWR (0.1.7) showed the Touch (10.10.20.106) sends every command over both ESP-NOW and HTTP, about once per minute, and one "auto power-off on" came only over HTTP and was lost with a `405`. An HTTP frame takes the ESP-NOW command path but is not link presence. | Decided 2026-11-05, revised 2026-11-15 |
| D7 | Stock work mode (LAN or Touch) | Not a mode. The web UI, HA, and the Touch work at the same time. The status frame byte that the stock firmware calls the mode reports the countdown state (gap G22). | Decided 2026-11-05 |
| D8 | One UI bundle or two | One bundle with product capability flags. Split per family only if the gzip exceeds 96 KiB. The gate was 80 KiB until the light UI redesign joined the power UI at about 89 KiB. | Decided 2026-11-05, gate raised 2026-11-06 |
| D9 | ESP-NOW encryption | Use the vendor fixed-key CCMP. It is required for compatibility. AGENTS.md has the exception. | Decided 2026-11-05 |

## 4. Hardware contract

| Function | Pin or bus | Detail | Evidence |
|---|---|---|---|
| AC relay | GPIO7 | Active low. Songle SRD-05VDC-SL-B. | Decoded, FCC photo |
| USB1 switch | GPIO18 | Active high | Decoded |
| Button | GPIO10 | Input with the internal pull-up, active low, sampled every 1 ms by the stock firmware (hold marks 0.8, 2, 5, 8 s). The pressed level is decoded, not measured (gap G12). | Decoded |
| GPIO6 | Not the button | The stock firmware writes the relay (GPIO7) only after a level change on GPIO6 with mains in range (45 to 65 Hz, at least 10 V). Probably a mains zero-cross or feedback input (inferred). The stock relay write is therefore synchronized to GPIO6 edges; this firmware switches GPIO7 directly and does not configure or read GPIO6. | Decoded, role inferred |
| Meter | UART1, TX GPIO2, RX GPIO3 | HLW8110 command set, 9600 8E1 | Decoded |
| Status LED | GPIO4, one WS2812-style RGB pixel through SPI2 (MOSI only, 6 MHz, one SPI byte per LED bit: `0xF0` for one, `0xC0` for zero), colour order G, R, B | Decoded from the stock colour hook (it sends the channels green, red, blue). The part is inferred. Gap G1 |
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
| Core, as-is | `pd_net`, `pd_bootguard*`, `pd_ota_check`, `pd_diag` | Build for C2. `pd_diag` needs a target guard for the USB-Serial-JTAG efuse. The C2 has no RTC memory, so the boot guard state uses `.noinit` RAM there (gap G23). |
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
| `pd_ext_touch_cmd`, `pd_ext_touch_get_power` | Power family only. The handlers of `POST /cmd` and `GET /get_power` (Touch HTTP fallback, D6). `/cmd` queues the frame to the owner, which runs the ESP-NOW command path without link presence. |

New change bits: `PD_CHG_POWER = 1u << 6`, `PD_CHG_TOUCH = 1u << 7`. Existing bits keep their
meaning.

Family selection is a CMake decision:

- Each product `CMakeLists.txt` sets `set(PD_FAMILY light)` or `set(PD_FAMILY power)` before the
  ESP-IDF project include. The `pd_common` component rejects an unset or other value.
- The core sources build for both families. The light sources build only for `light`. Both families
  embed the one shared gzip UI (`www/index.html.gz`), and `build.sh` builds it for every product.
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
| `pwr_touch.c`, `pwr_touch.h` | ESP-NOW adapter of the Touch link | Phase 4. ESP-NOW registration, the vendor keys (the only place), peers, receive and send copying, and the `psfw/touch_peer` record. Creates no task. |
| `pwr_touch_logic.c`, `pwr_touch_logic.h` | Pure Touch link logic | Phase 4. Envelope and AA codecs, admission rules, command decoding, the status payload, the link state machine, bind timeline, and record codec. No ESP-IDF call. |
| `pwr_indicator.c`, `pwr_indicator_logic.c` | Status LED | Phase 5. The driver (SPI2 polling, no task, called from the owner iteration) and the pure state priority, colour pattern, and WS2812 encoding. |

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
6. Extension: after NETWORK_READY the extension only sets a flag and wakes the owner. The owner then starts
   the Touch adapter: it reads the stored peer record, and it starts ESP-NOW only for a stored peer or a
   bind request.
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
| Touch bed and nozzle limit | u8, °C | RAM only, in the Touch link state; no setting. Set by cmd 3, echoed in status frame bytes 48 and 49, 0 after a restart until the Touch sends cmd 3 again. The PWR does not use them. A per-index seen flag (RAM) marks that cmd 3 arrived; the web state and Home Assistant show the values read-only as `power.touch_limits` (`null` until seen), and a cmd 3 that changes a value or sets a flag publishes the state. |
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
  (cmd 3) and the duration (cmd 4). The control is cmd 2 selector 2, decoded from the stock image (gap G22; a
  bench confirmation with a real print job is pending): value 1 starts or resumes a Touch-owned countdown of
  `countdown_s`, value 3 pauses it with the remaining time kept (pause reason `touch_cmd`), and values 0 and 2
  cancel it. A start needs `auto_off` on; without it the command is refused and logged. A start with the relay off
  is refused, a running Touch countdown is not restarted, and a countdown of the API or Home Assistant is left
  alone. Cmd 2 selector 1 value 0 (auto-off off) also ends a Touch countdown. When a Touch countdown reaches zero,
  the relay goes off and `auto_off` is cleared and saved as that one field (stock parity: the Touch then shows
  auto-off off). The stock firmware counts 0.1 s ticks and the Touch sends 60, so the stock duration unit is
  unresolved; this firmware uses seconds (bench item).
- **Home Assistant**, through the start and cancel buttons, for example from a user automation on
  printer state.
- **The web UI.**

`auto_off` is a stored value. The Touch and Home Assistant set it, and the PWR reports it in the status frame
and in HA. The PWR does not act on it.

When the Touch link is lost, a countdown that the Touch started pauses, and it resumes when the link
returns. A paused countdown never switches the relay. The stock behavior on link loss is not known.
A countdown started from HA or the web UI does not depend on the Touch link.

The Touch link is a producer of relay, USB1, follow, auto-off, limit, duration, energy-reset, and countdown
commands (start or resume, pause, cancel). The owner sets `touch_lost` while a Touch-owned countdown has no
linked peer. Home Assistant and the web UI start and cancel their own countdowns, and the Touch cannot stop those.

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

The status LED and the button are implemented (below). Neither has run on a device: do not claim a verified button or
indicator in any build.

Button (GPIO10, gap G12), new timings chosen for this firmware. The pin is an input with the internal pull-up and is
active low, as the stock firmware configures it; the pressed level is decoded, not measured. The owner task polls it
(a both-edge GPIO interrupt only wakes the owner), and the button creates no task. The descriptor `button_gpio` is 10 and
the core starts no button task for the power family. Debounce 50 ms (the press length excludes it). A gesture acts on
release, and only the press length decides. A hold never toggles the relay. A press that is already held at boot is
ignored until it is released. GPIO6 is not configured.

| Gesture | Action |
|---|---|
| Press under 1 s | Toggle relay: the owner command `relay_toggle` (source `BUTTON`) takes the opposite of the owner state at execution time, so an earlier Touch command or a trip in the same iteration cannot make it switch to the wrong level. It keeps the `relay_set` gates (OTA, deadline, and the trip epoch for the on direction); an explicit on clears a lockout, as every producer |
| Press 1 s to under 3 s | Nothing |
| Hold 3 to 10 s | Touch bind window (the standard window of section 8.3, not 60 s) |
| Hold over 10 s | Hotspot opened until restart (same as the light products' AP action) |

The stock 8 s factory reset is not copied. Factory reset stays in the web UI.

Indicator (gap G1, decoded and implemented, unverified on hardware). One dim RGB pixel on GPIO4, driven from the
owner iteration at most every 100 ms and only when the colour changes. The highest state in this order shows:

| State | Pattern | Condition |
|---|---|---|
| Trip | steady red | A protection lockout is latched. |
| Alert | red blink, 1 Hz | A meter failure or welded-relay alert is active. |
| OTA | blue pulse, 1.5 s | A firmware update runs. |
| Bind | blue blink, 2 Hz | The Touch bind window is open. |
| Hotspot | white slow blink, 2 s | The hotspot runs and the station has no IP (setup open or network lost). |
| Link error | steady amber | The Touch link is lost, or Wi-Fi and the Touch channel conflict. |
| Relay on | steady green | The relay is on. |
| Off | dark | None of the above. |

The brightest channel is 40 of 255. A lit higher state hides the relay state by design; read the API for the output. The
stock `GPIO4` colour order is G, R, B in the encoder and is one constant in `pwr_indicator_logic.c`. Safe mode starts no
owner: it sends one dark frame, so no colour from before the restart stays lit, then releases the pin and the bus. The LED
never changes an output, and a failed bus start only leaves the LED unlit. The SPI master interrupt handler is kept out
of IRAM (`CONFIG_SPI_MASTER_ISR_IN_IRAM=n`) because only polling transfers run.

### 6.7 Protection

The load on the owner's PWR is a printer and a BIQU Panda Breath chamber heater on the same AC
outlet. The Breath has a 300 W PTC heater (330 W operating power), a PTC temperature limit of
105 °C, a 60 °C chamber maximum, its own thermal monitor, and a timed filament drying mode
([BTT wiki](https://global.bttwiki.com/Panda_Breath.html)). All limits apply to the combined load.

Protection is a backup layer. It samples once per second, so it cannot clear a short circuit, and it
stops while the firmware is hung until the watchdog restarts it. The task watchdog (5 s) watches the
`pwr_control` owner task as well as the idle task.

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
- An interval of up to 5 s between two valid samples counts, so up to four failed polls in a row do not stop a
  timer. A longer interval adds nothing and keeps the time already accrued. The same rule applies to P5 and the
  profiling readout.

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
   modulo 2^24, converted with `EnergyAC / 2^29 / 0.51` kWh per pulse. The stock EMUCON2 value
   `0x046D` sets `EPA_CA` (datasheet EMUCON2 bit 10), so the counter is free-running and the driver
   never clears it: a failed or repeated read cannot count pulses twice (gap G16, resolved by the
   datasheet; bench confirmation open). Keep the remainder below 1 mWh in RAM.

   The pure unit has three explicit modes: unknown, running 24-bit, and read-clear 24-bit. Production
   runs the running mode. Three rules guard it:
   - **Re-init rebase.** A chip reset zeroes `Energy_PA`. After every successful init (boot or dead-cycle
     recovery) the baseline is discarded, so the first read adds nothing and no jump of 2^24 pulses occurs.
   - **Backward step.** With the stock `Pmode` 00 the unsigned counter can step backward on reverse or noise
     pulses. A modulo delta of 2^23 or more adds nothing and moves the baseline; a real forward wrap adds.
   - **HFConst.** The formula has no HFConst term and assumes the chip default 0x1000. Init reads register
     0x02. Another value turns energy counting off (mode unknown) and logs an error; the meter and protection
     stay in service, because an energy mismatch must not blind the protection.
   Host tests cover the wrap, repeat, first-baseline, rebase, backward step, HFConst, remainder, and reset rules.
   Datasheet frame examples are golden vectors. The coefficient checksum 0x6F stays unused (gap G14).
6. Energy persistence: the total lives in RAM in mWh. The **reported** total is the last value
   written to NVS key `energy` in `psfw`. A write happens when the last write is at least 60 s old
   and the RAM total is either 10 Wh above the reported total, or above it at all and the last write
   is 30 minutes old. One extra write happens before an OTA reboot. So the reported total never
   decreases (R6). A power loss loses the unwritten part. A failed write keeps the old reported
   total and retries at the next check.
   The reported total is available only while the committed record is readable (a device with no
   record reports 0). It is null when the record is unreadable; an explicit reset repairs the record
   and the value becomes 0. Never report the RAM total as if it
   were committed.
7. Expose `meter_valid` and `meter_age_s`. An absent or stale value is null, never zero.

The 0.51 constant, the current scale, and HFConst are taken from stock. Accuracy is checked
against a reference meter in the hardware gate (gap G5).

## 8. Panda Touch link

Phase 4 implements this section in software (`pwr_touch.c`, `pwr_touch_logic.c`, and the power-only seam
of `pd_net`). It is not validated on a PWR or an ESP32-C2. The pure logic has more than 92,000 host checks. The adapter,
the network manager integration, and the owner integration ran on an ESP32-S3 bench build (section 14). The bind window lengths of section 8.3
(120 s with the station kept, 15 s per legal channel otherwise) take precedence over the older 60 s button description. The button (GPIO10, section 6.6) opens that standard window.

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
| 2 | Touch → PWR | selector, value | 0 relay, 1 auto power-off, 2 countdown control, 3 USB1, 4 USB1 follow. **Verified** for 0, 1, 2, 3. The Touch sent selector 2 value 0 together with relay off. Selector 2 is **decoded** from the stock image (setter at 0x42007b10): value 1 starts or resumes the countdown, 3 pauses it keeping the remaining value, and 0 and 2 stop it and reload the duration. Bench confirmation pending (G22). |
| 3 | Touch → PWR | index, value | Auto power-off temperature limits. Index 0 bed, index 1 nozzle. Value = °C × 2 plus a per-channel flag in bit 0: the Touch builds `(limit << 1) | flag` and its default push sends flag 1 for the nozzle (decoded). The flag is the Touch switch next to that temperature (**observed** 2026-11-15: with the flag dropped from the echo, both switches fell back to off). The PWR keeps the raw value in RAM and echoes it unchanged, flag included. The limits are RAM only: they are kept in the Touch link state, never saved, shown read-only as `power.touch_limits`, and read 0 after a restart until the Touch sends cmd 3 again. **Observed**: bed 20 °C sent `00 28`, nozzle 50 °C sent `01 64`. |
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
| 40..59 | Stock `pwr_config` block: +0 relay, +1 auto-off, +2 countdown state (1 running, 3 paused, 0 idle), +3 USB1, +4 follow, +5..7 pad, +8 bed limit, +9 nozzle limit (both °C × 2 as in cmd 3), +10..11 pad, +12 duration u32, +16 time left u32 (the duration while idle) | `pwr_control` for the switches and countdown; `pwr_touch_logic` for the two limits |

### 8.2 Link states

| State | Behavior |
|---|---|
| `disabled` | No ESP-NOW. Default when no peer is stored. |
| `binding` | Broadcast peer and advertisements every 2 s (section 8.3), for 120 s when the station is up and kept on its channel, or for 15 s per legal channel (195 s for 13 channels) when the station is not up, or until a reply. Entered by the button or the UI. Bind replies are accepted only in this state. On timeout, return to the previous state (`disabled`, or `hello` with the old peer). |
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

1. **Pairing finds the Touch channel.** The bind window has two modes, chosen when it starts.
   - *Station up.* The station is not disconnected and the radio does not change channel. The window
     advertises on the station channel every 2 s for 120 s. `pwr_touch` sends `pd_net` a release request
     (no constraint), so joins and scans continue as usual. The Touch normally sits on the access
     point channel, so the reply arrives on it.
   - *Station not up.* `pwr_touch` steps through the channels allowed by the configured country in the
     order 1, 6, 11, then the remaining legal channels ascending. It dwells 15 s on each channel after
     `pd_net` confirmed it and advertises every 2 s inside the dwell. The window is the number of legal
     channels times 15 s (195 s for 13). Station joins and scans are stopped while it runs.
   While the window waits for a plaintext reply no encrypted ESP-NOW peer is installed: ESP-NOW drops a plaintext
   frame from the address of an installed encrypted peer. A bind that replaces a linked Touch therefore removes
   its encrypted peer when the window opens, and installs it again if the window ends without a reply. The adapter
   also removes every encrypted peer found in the driver when it adds the broadcast peer.
   The channel of the bind reply is stored with the peer. **Observed** with 0.5 s per channel on the
   emulator: the bind worked on channel 1, but the user had to accept three times, because two replies
   arrived while the emulator was on other channels. **Observed** on the S3 bench build with 3 s per
   channel: the user accepted three times and nothing bound, because a person needs 10 s or more to
   accept and the radio had left the channel. The 15 s dwell and the keep mode replace the 3 s dwell
   after that bench failure. The new values are not yet bench-tested. Every message received while
   binding is logged at INFO with its admission result, the receive channel, and the last two source bytes.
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
   `setup_done` stays false after a Touch credential save (the wizard of phase 5 sets it), so the background join
   gate of `pd_net` ignores it in the power family: after a restart a saved network is joined when no client is on the hotspot and it was
   quiet for 30 s. A bench restart with a stored peer and an always-on hotspot never rejoined before this fix.

### 8.4 What is not implemented

- The mDNS name `pwr_<mac>.local` of the stock Touch fallback (D6). The HTTP routes `/cmd` and `/get_power` exist.
- Work-mode switching. cmd 2 selector 2 is the countdown control, not a work mode.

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
  "touch": {"link_priority": "wifi"},
  "protect": {
    "limit_w": null, "limit_s": 30,
    "sustained_w": null, "sustained_min": 20,
    "meter_fail_off": true, "meter_fail_min": 10
  }
}
```

| Field | Range | Default |
|---|---|---|
| `relay_boot` | `off`, `on`, `last` | `last` |
| `usb1_follow` | bool | `false` |
| `auto_off` | bool | `false` |
| `countdown_s` | 1..86400 | 60 |
| `touch.link_priority` | `wifi`, `touch` | `wifi` |
| `protect.limit_w`, `protect.sustained_w` | null (off), or 10..3000 W | null |
| `protect.limit_s` | 5..600 | 30 |
| `protect.sustained_min` | 1..240 | 20 |
| `protect.meter_fail_off` | bool | true |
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
| HA MQTT client: task, buffer, smaller `ps_ha` task (4 KB planned, 7 KB measured need) | −11,264 |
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
3. `ps_ha` shrinks from 8 KB to 7 KB. 4 KB overflowed on the first state publish on the PWR, and 6 KB left 572 B free.
4. The light products keep their current task set. These changes are measured on both families.

Measured on the PWR (0.1.5, Home Assistant connected, UI, three WebSocket clients, commands, and an update): the
MQTT task stack is 4 KB, `esp_timer` 2 KB, and mDNS 3 KB, and the MQTT TLS and WebSocket transports are off. The
PWR publishes the discovery document once with abbreviated keys. The lowest free heap after boot rose from
25,456 B (0.1.4 build with default stacks) to 30,080 B. The lowest free task stack is 1,232 B (`ps_net`).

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

`/api/info` adds `"light": false, "power": true, "touch": true` to the `features` object in phase 4,
after the core `diagnostics` member. `touch` is a capability flag, not a link state. A power build has no `audio`, `logo`, or `ring` member. The
light products send `"light": true, "power": false, "touch": false`. Existing keys and their order do not change. This is the only addition to the light wire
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
`alerts` lists active `welded_relay` and `meter_fail` alerts. `energy_kwh` is the committed total (`0` with
no record), and null only while the stored record is unreadable. The full field list is normative in [API.md](API.md).

`/api/command` names in phase 3: `relay_set`, `usb1_set`, `follow_set`, `auto_off_set`,
`countdown_start`, `countdown_cancel`, `energy_reset`, `protect_trip`, `protect_profile_reset`,
`touch_bind_start`, `touch_unbind`. `relay_set` with `on` clears a lockout. Errors use `{ok:false,error}`: 400 for bad input, 409 for a follow conflict, a relay-off
countdown start, or a running OTA, 503 when the command expired, the queue is full, or a record
write failed (nothing changed or the output changed but the result is not durable), 202 `pending`
when it started but did not complete within 500 ms, 404 for a command the product does not have.
The exact payloads, errors, and HA mapping are in [API.md](API.md).

### 11.2 UI

Phase 5 implements this section: one shared bundle, guarded by `/api/info.features`.

- Keep: setup wizard, Wi-Fi, HA broker, device, OTA, log, language, theme.
- Hide in a PWR build: lights screens, light profiles, strip settings, music, DDP, previews, printer
  setup and printer status, and the printer steps of the setup wizard.
- Add a Power screen: relay and USB1 switches, follow setting, meter values with age, countdown
  start and cancel, auto power-off, Touch bind and unbind with link state.
- Add a Protection panel on the Power screen: limit settings, the profiling readout next to them,
  the trip reason and lockout state, active alerts, emergency off.
- Guard navigation by capability, not only the tab list.
- The mock server gains `--product pwr` with the same rejections as the firmware.

Gate: the UI gzip stays at or below 96 KiB (98,304 B). `ui/pack.cjs` fails the build above it.

## 12. Home Assistant

Device discovery as today, product id `panda_pwr`. Light components are absent.

| Entity | Platform | Notes |
|---|---|---|
| Relay | switch | Commands are not retained. Retained commands are ignored. |
| USB1 | switch | Unavailable while follow is on |
| USB1 follows relay | switch, config | |
| Auto power-off | switch, config | |
| Voltage, current, power, frequency | sensor, measurement | Unavailable when the meter is not valid |
| Energy | sensor, `total_increasing`, kWh | The committed total. Unavailable (null, not zero) only while the stored record is unreadable. |
| Countdown duration | number, config, s | |
| Countdown remaining | sensor, s | |
| Start countdown, cancel countdown | button | |
| Reset energy | button, config | Same as the Touch "RST Usage". HA treats the drop as a meter reset. |
| Overpower limit, sustained-load limit | number, config, W | Empty means off |
| Overpower time, sustained-load time | number, config, s and min | |
| Protection tripped | binary sensor, problem | On while the trip is latched. Attributes: check, value and unit, uptime, `persist_ok`. |
| Protection alert | sensor, diagnostic | `none`, `welded_relay`, or `meter_fail` |
| Emergency off | button | Trips and locks out like P1 |

Phase 4 appends four Touch components after the 23: `touch_state` (diagnostic enum sensor with the channels,
conflict, age, persistence flag, and error as attributes), `touch_problem` (diagnostic problem binary sensor),
and the config buttons `touch_bind_start` and `touch_unbind`. Four read-only components then show the Touch auto power-off limits:
`touch_bed_limit`, `touch_bed_on`, `touch_nozzle_limit`, and `touch_nozzle_on` (29 components in all, no command topics). The web UI link state is part of phase 5.

The discovery document uses the existing device envelope: `homeassistant/device/panda_pwr_<mac12>/config`.
The state topic is `panda_pwr/<mac12>/state` and the availability topic with the last will is
`panda_pwr/<mac12>/availability`. The exact object ids, command topics, payloads, units, and
availability rules are normative in [API.md](API.md). No printer, light, or identify entity
exists in the PWR build.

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
| 4 | Touch link. Software done in this worktree; bench and gate 2 are not run. | Envelope and frame host tests with the observed CRC vector. Bench test with the real Touch: bind with channel stepping, reconnect after reboot, unbind, the access-point policy of section 8.3 on a multi-AP network, and G22. Feasibility gate 2. |
| 5 | UI Power screen and mock. Software done in this worktree. | Browser check against the mock. Gzip ≤ 96 KiB. Results: Phase 5 software results below. |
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

### Phase 4 software results

The table records the checks that ran in this worktree. It is not a hardware result.

| Check | Observed result |
|---|---|
| Host suites | All 16 suites pass. New in phase 4: `pwr_touch` (92,307 checks), `pwr_netpolicy` (2,616), and `pwr_credentials` (29). `pwr_control` grew to 5,526 checks. |
| Offline tool tests | `bash test/tools/run.sh`: 741 passed, 0 failed. |
| PWR build | `./tools/build.sh pwr` passes with no warning (fullclean first, incremental after the review fixes). Image 962,448 B of the 1,310,720 B slot (73.4%), 35,072 B more than phase 3. DIRAM 93,434 B used, 97,910 B free: 3,688 B more used than phase 3 (89,746 B used, 101,598 B free). The ELF has no light, printer, or audio object. |
| Light builds | `status` 1,278,384 B and `jetpack_v2` 1,278,416 B pass with no warning. Neither ELF has a Touch, ESP-NOW application, network-policy, or credential-helper object. |
| Light isolation | The light preprocessor output of `pd_settings.c` (which includes `pd.h`) is byte-identical to commit `64fa933`. The `pd_net.c` isolation proof is in the Phase4Net report. |
| Owner stack | Static estimate only: the deepest new owner path (credential save) uses about 1.5 KB of own frames in the 4 KB stack, less than the existing deepest path. Library frames and the runtime high-water mark are unmeasured. |
| Not run | Feasibility gate 2, the remaining bench steps of the contract (conflict, hold, roam), G22, and any check on a PWR or an ESP32-C2. |

### Phase 4 S3 bench evidence

Observed on an ESP32-S3 development board running the real power-family core and the real PWR Touch modules, with
a scratch application that replaces the output pins and the meter (no load, no mains, no PWR). This is S3 evidence
only. It says nothing about the ESP32-C2 heap, flash cache, OTA coexistence, or output safety, so feasibility gate 2
stays deferred. Network names and addresses are not recorded here.

| Item | Observed result |
|---|---|
| First bind, sweep mode (station not up) | One accept on the Touch. The reply was admitted, the Touch credentials were saved (no network was stored), the station joined, and the link reached `linked`. The earlier 3 s dwell failed on the bench (three accepts, no bind, because a person needs 10 s or more); the 15 s dwell and the 2 s advertisements fixed it. |
| Bind with the station kept (station up) | One accept. The reply arrived 10 s and 46 s into the 120 s window. |
| Touch commands | Relay, USB1, auto-off, and follow worked, and USB1 was refused while follow was on. Cmd 3 with 20 and 50 degrees C, cmd 4 with 120 s, and cmd 5 (energy reset, no unbind) worked. |
| Restart reconnect | The relay was restored by `relay_boot` `last`. The link returned without pairing. Wi-Fi joined 35 s after boot and picked the access point on the Touch channel out of two access points with the same name (G15, partly). |
| Remote unbind then rebind | The Touch-side unbind removed the peer, and a rebind without a restart worked. |
| Local unbind (reciprocal unbind) | The Touch removed the PWR from its own list by itself, so the Touch handles a locally sent unbind message. A restart stayed `disabled`. |
| Link loss and OTA gate | Loss at 10 s and recovery worked. During the OTA gate, output commands answered 409 and polling continued. |
| Touch credential resend | The Touch sent the cmd 8 credential record again about 2 minutes after a reconnect. The firmware ignored it correctly (a network was already saved). |
| Owner stack | The owner task kept at least 896 B of its 4096 B stack free for the whole bench (no crash). The HA task kept 1416 to 1704 B free. This margin is on the S3 with the bench build. It must be re-measured on the ESP32-C2 at gate 2, and the owner stack should not be reduced. |

Three defects were found and fixed on this bench: the 3 s dwell, the missing background join after a restart, and the
encrypted peer that stayed installed while a bind window waited for a plaintext reply. The first two are described in
section 8.3 and the third in the same section. In the phase 4 build the firmware kept the setup hotspot on,
because `setup_done` stayed false without a wizard. For the same reason a saved network was joined in the background
about 30 s after boot (the hotspot quiet delay), not at once. The phase 5 wizard saves `setup_done`, which ends both
effects for a completed setup (a Touch-only credential save still behaves as described).

### Phase 5 software results

The table records the checks that ran in this worktree. It is not a hardware result. The browser acceptance runs
(contract section 12) are recorded by the UI owner and are not repeated here.

| Check | Observed result |
|---|---|
| Shared UI bundle | `index.html.gz` 77,577 B gzip (raw 244,046 B), against the 81,920 B gate of that time; the gate is now 98,304 B (D8). The baseline at the start of phase 5 was 67,464 B. |
| PWR build | `./tools/build.sh pwr fullclean` passes with no warning. Image 1,071,984 B of 1,310,720 B (81.8%), 238,736 B free, after the meter follow-ups, the status LED driver, the button, and the Touch countdown control. Phase 4 was 962,448 B: +106,560 B, of which the gzip embed is +77,577 B and the SPI master driver with the LED code about +29 KB. DIRAM 96,972 B used, 94,372 B free (phase 4: 93,434 B used, 97,910 B free; the SPI driver adds 3,324 B once its interrupt handler is out of IRAM, `CONFIG_SPI_MASTER_ISR_IN_IRAM=n`; with the default it added 10,108 B). One `index_html_gz` embed; the ELF has no light, printer, or audio object. |
| Light builds | `status` 1,288,464 B and `jetpack_v2` 1,288,496 B pass with no warning (measured with the 77,542 B gzip; the later 35 B gzip growth is the only change). Against a build of the `HEAD` tree with the 67,464 B gzip (1,278,400 B and 1,278,416 B) the growth is 10,064 B and 10,080 B, which is the gzip growth (10,078 B) within link padding. |
| Light isolation | The light preprocessor output (`gcc -E -P` with the `status` compile flags, blank lines removed) of `pd_web.c`, `pd_net.c`, `pd_settings.c`, `pd_app.c`, and `pd_ha.c` is byte-identical to a `git archive HEAD` tree; `jetpack_v2` is identical for `pd_web.c`, `pd_net.c`, and `pd_settings.c`. |
| Host suites | All 18 pass, including the new `pwr_indicator` (4,726 checks: priority, colours, encoding) and `pwr_button` (2,158 checks: gestures, boot press, debounce); `pwr_control` grew to 5,572 checks (including the button toggle) (Touch countdown start, pause, resume, cancel, completion) and `pwr_touch` to 92,569 (cmd 3 flag 0 and flag 1 both store the limit). `pwr_meter` grew to 324 checks with the meter follow-ups (datasheet frame vectors, rebase, backward step, HFConst). |
| Offline tool tests | `bash test/tools/run.sh`: 743 passed, 0 failed. They now require the Bun UI build for `pwr`, before the container build. |
| Mock tests | `python3 -m unittest discover -s ui -p 'test_devserver.py'`: 49 passed. They cover the power mock only: settings rules, command statuses, countdown, Touch fixtures, setup and hotspot rules, and the HTTP route table with the safe-mode table. |
| UI unit tests | `cd ui && bun test src/lib`: 7 passed. |
| Not run | Any check on a PWR or an ESP32-C2, the normal-root gzip response and the HTTP socket budget (3 sockets with 3 WebSocket clients) on a device, G2, G16, G18, G21, G22. |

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
| G1 | Decoded and implemented, unverified on hardware. Stock drives GPIO4 as a WS2812-style pixel through SPI2: MOSI only, 6 MHz, one SPI byte per LED bit (`0xF0` one, `0xC0` zero), 24 bytes per pixel in the order G, R, B (colour hook at 0x4200b93a). The stock decode report's "three SPI bits per LED bit" is wrong: the loop writes one byte per bit. Open: the real LED part and colour order, and the brightness on the board. | Indicator | Look at the LED while the firmware shows each state, with no mains load |
| G2 | Relay state during reset and boot ROM | R1 | Bench check with the relay load disconnected |
| G3 | Status byte 0 bit meaning. Bit 0 = relay worked in the test. Bits for other states are not known. | Exact stock parity | Compare against the stock PWR with the Touch |
| G4 | C2 runtime heap | R7 | Phase 3 feasibility gate, on an ESP32-C2 development board or the PWR with approval |
| G5 | Meter accuracy | R5 | Compare with a reference meter |
| G6 | NVS free space with stock records | R9 | Read-only NVS page statistics from the existing dump method |
| G7 | Resolved 2026-11-05: the Touch shows no offline state; it kept the last values during a 2-minute silence. The PWR-per-Touch limit stays unknown and does not block. | — | — |
| G8 | IDF 5.5.5 app boot under the stock bootloader | R10 | First bench install |
| G9 | Resolved 2026-11-05: cmd 5 is reset energy usage. Unbind is a separate message (`04 05`, body `5A A5`). | — | — |
| G10 | Resolved 2026-11-05: after a reboot, re-adding the stored peer and sending step 1 restored polling in 20 ms. S3 bench with this firmware: the link returned without pairing after a restart (the join of Wi-Fi followed at 35 s). | — | — |
| G11 | Partly resolved 2026-11-05: channel stepping found the Touch on channel 1. The dwell per channel must allow for the user's accept delay (section 8.3); the 3 s dwell failed on the bench and was replaced by 15 s. S3 bench: sweep mode bound with one accept (first bind, credentials saved), and the station-kept mode bound with one accept (reply 10 s and 46 s into the window). Bind from hotspot mode with no saved network is the first-bind case above. | Pairing UX | Resolved on the S3 bench for both modes; repeat on the real PWR at phase 6 |
| G12 | Resolved by the decode, bench check pending. The user button is GPIO10: an input with the internal pull-up, sampled every 1 ms, active low (stock hold marks 0.8, 2, 5, and 8 s; no debounce and no 3 s or 8 s gesture in the stock button path). GPIO6 is probably a mains zero-cross or feedback input, and the stock relay write waits for a GPIO6 edge; this firmware does not use GPIO6. Implemented on GPIO10 with the gestures of section 6.6. Open: the pressed level on the board, the role of GPIO6, and the stock GPIO10 boot flag. | Button | Read GPIO10 with the stock firmware, pressed and released, with no mains load |
| G13 | Resolved 2026-11-05: cmd 3 carries the bed (index 0) and nozzle (index 1) limits as °C × 2 plus a per-channel flag in bit 0. The flag was always 0 in the bench tests; the Touch code sends 1 for the nozzle by default. Observed 2026-11-15: the flag is the Touch switch next to that temperature, and the PWR echoes it unchanged. | — | — |
| G14 | Open (formula ambiguous). The checksum is register 0x6F, two bytes, read-only, seed 0xFFFF over the coefficient registers 0x70 to 0x77 (datasheet EN REV 1.00 section 9.6.4, CN REV 2.0 section 8.7.4). The vendor text disagrees with itself: the CN formula masks 8 bits and lists RmsUC twice and no PowerPBC; the EN formula takes the low two bytes. The driver checks the four coefficients for zero only. | Meter self-check | Bench: read 0x70 to 0x77 and 0x6F once and test the candidate formulas offline |
| G15 | Station behavior while `pd_net` steps channels for binding, and the access-point selection of section 8.3 on a multi-AP network. Phase 4 implements the policy and tests the pure selection; S3 bench: with two access points of the same name, the station chose the one on the Touch channel after a restart, and the sweep mode bound with the hotspot on. Conflict, hold, and roam recovery were not exercised. | Pairing, link after roam | Phase 4 bench test of conflict, hold, and roam on the real PWR | Pairing, link after roam | Phase 4 bench test |
| G16 | Resolved by the datasheet; bench confirmation open. `Energy_PA` is 24-bit unsigned, and EMUCON2 bit 10 `EPA_CA` selects clear-on-read. The stock value `0x046D` sets it, so the counter is free-running and production uses the running mode. Re-init rebase, backward-step handling, and an HFConst check guard the total. Still to confirm on a device: read 0x28 twice 5 s apart with and without a small load, which also settles the stock README note that the stock driver "clears the chip counter" (it cannot clear a read-only register; likely its own RAM step or `PFCnt_PA`). Reverse-power behavior (`Pmode` 00) is inferred from the register text, not measured. | Energy correctness | Bench read of 0x28 as described |
| G17 | Wi-Fi responsiveness during OTA and NVS writes with Wi-Fi code out of IRAM | R7 configuration | Feasibility gates 1 and 2 |
| G18 | A failed off write with `relay_boot: last` can restore on after a crash. Phase 3 implements the immediate off, the off record before the command result, `power.relay_persist_ok`, and the 5 s retry. The restore-on risk remains. | R1 with `last` | Decide whether a second record or a different default is needed after bench tests of NVS write failures |
| G19 | Resolved 2026-11-05: the manual (v1.01) rates the IEC-C13 output at 9 A load current. The 3 A in the FCC report is not the load rating. | — | — |
| G20 | Resolved: not available. Register 0x1D selects the INT1/INT2 pin functions (stock 0x3219: INT1 voltage zero-crossing, INT2 PFB pulse), not an interrupt mask. The stock IE value 0x4680 enables overload and overcurrent interrupts, but the four threshold registers 0x19 to 0x1C keep the disabled reset value 0xFFFF, and the HLW8110 (SOP-8) has no INT pins at all. No hardware trip path exists; 1 s polling and the software checks are the only protection. The two writes stay for stock parity and are not protection. | — | — |
| G21 | Trip-to-flash window: a power cut between the relay switching off and the lockout write (milliseconds), or a failed write, leaves no record. With `relay_boot` `on`, or `last` with the saved state still on, the next boot switches the relay on. Phase 3 implements the latch, the versioned record, generation invalidation, and the retries. The window remains; no session marker was added. | R12 | Decide after bench tests whether to write a "relay on" session marker before switching on, so that a boot without a clean off record needs an explicit on |
| G22 | **Observed** 2026-11-15 with the owner's Touch and PWR (no load). With auto power-off on and a 1 minute idle time, the Touch sent `countdown_s` 60 (cmd 4) and cmd 2 selector 2 value 1, and the relay went off 60 s after the start; the Touch then showed auto-off and the relay off. The unit is seconds. With byte 42 reporting the countdown state and bytes 56 to 59 the time left (0.1.7), the Touch shows the time left and stops repeating its start about 2 s after the countdown begins; with the old fixed byte 42 it repeated the start about 7 times per second. Cancel from the Touch (values 0 and 2 with auto-off off) works. The Touch also sends commands over HTTP `POST /cmd` and reads `GET /get_power`; one auto-off change came over HTTP only (0.1.8 serves both routes). A changed duration restarts a running Touch countdown (0.1.10). Open: pause (value 3) from the Touch. | — | — |
| G23 | Firmware safety checks from the 2026-11-13 review. **Observed** 2026-11-15 on the owner's PWR (USB install, no load): the boot guard state in `.noinit` RAM survives a panic reset under the stock bootloader, and three panics in sequence started safe mode (the panics came from a 64-bit log argument with the nano printf format, fixed in 0.1.1 by `CONFIG_LIBC_NEWLIB_NANO_FORMAT=n`). With Home Assistant on, the `ps_ha` stack overflowed at 4 KB and started safe mode again (fixed in 0.1.3, see section 10.2). In safe mode, an upload to `/ota` failed with an empty reply after about 44 s, so the recovery was a USB write; a normal-mode `/ota` update took 14 s. Not yet run: P8 trips with no meter sample after `meter_fail_min` minutes (`meter_fail_off` is on by default), and the owner task watchdog restarts a blocked owner while the longest normal iteration stays below 5 s. | Crash-loop recovery, R12 | Bench session with no mains load and a test build that can force each fault |
