# Panda PWR

Panda PWR (`pwr`) is the ESP32-C2 power product. The firmware runs on the owner's PWR, and the owner considers it
complete (owner report, 2026-11-16). This directory holds the phase 3 to 5 implementation, its wire
contract, the design, and the install procedure.

Phases 3 and 4 provide the shared core, the AC relay and USB1 outputs, the HLW8110 meter, protection, the
power settings, the HTTP and WebSocket API, Home Assistant, and the Panda Touch ESP-NOW link (bind, unbind,
status replies, and the Touch commands for relay, USB1, follow, auto-off, limits, duration, and energy
reset). Phase 5 serves the shared web UI: a Power page with the protection settings, the shared Wi-Fi, Home
Assistant, and device settings, and a PWR setup wizard. The firmware drives the status LED
(decoded from the stock image, not seen on a device) and counts energy from the free-running meter counter (not
confirmed on a device), reads a button on GPIO10, and runs the Touch countdown control that is decoded from the stock
image (gap G22, bench confirmation pending). The Touch link has an ESP32-S3 bench result only and no ESP32-C2 gate 2 result.

Source map of the phase 4 files in `main/`: `pwr_touch.c` and `pwr_touch.h` (ESP-NOW adapter, vendor keys,
peers, record), `pwr_touch_logic.c` and `pwr_touch_logic.h` (pure link logic). The shared core adds the
power-only network seam in `pd_net.c` and `pd_net_policy.c`, and the atomic credential save in
`pd_settings.c`.

## Documents

| Document | Content |
|---|---|
| [API.md](API.md) | Normative HTTP, WebSocket, settings, command, Touch link, web UI, and Home Assistant contract. |
| [DESIGN.md](DESIGN.md) | Hardware contract, power control, protection, meter, settings, and phase status. |
| [install/INSTALL.md](install/INSTALL.md) | First install from stock, update, stock restore, and the G2 no-load rule. |
| [../../docs/hardware-pwr.md](../../docs/hardware-pwr.md) | Hardware, stock firmware, stock protocol, flash layout, NVS records, device access, and open questions. |
| This file | Source map, build and test entry, and phase status. |

## Source map

| File | Owns |
|---|---|
| `main/app_main.c` | Product descriptor and the first output-safe GPIO calls. |
| `main/pwr_board.h` | Board pin constants. |
| `main/pwr_ext.c` | Startup stages, settings routing, the OTA gate, and the short-press hook. |
| `main/pwr_button.c`, `main/pwr_button_logic.c` | The GPIO10 button: pin and interrupt wake-up, and the pure debounce and gesture classifier. |
| `main/pwr_indicator.c`, `main/pwr_indicator_logic.c` | The status LED on GPIO4 and its pure state and colour logic. |
| `main/pwr_web.c` | The `power` state object, the `features` flags, and the API commands. |
| `main/pwr_ha.c` | Home Assistant discovery, state, command topics, and payload checks. |
| `main/pwr_control.c` | The one power task: relay, USB1, follow, countdown, meter poll, persistence, protection. |
| `main/pwr_control_logic.c` | Pure control state machine, command queue, deadlines, and countdown. |
| `main/pwr_meter.c` | HLW8110 UART driver and the ESP adapter of the meter. |
| `main/pwr_meter_logic.c` | Pure frame codec, conversions, and energy accumulation modes. |
| `main/pwr_protect.c` | Pure P1, P1b, P2, P4, P5, P7, P8 checks, profile, and trip data. |
| `main/pwr_persist.c` | Pure write planning for `relay_last`, `protect_trip`, and energy; the ESP adapter stores the records. |
| `main/pwr_settings.c` | Codec of the `pwr` settings section, family rejection, and the OTA output gate. |
| `main/pwr_types.h` | Pure power types shared by those units and the core seam. |

The shared core lives in `components/pd_common/`. The product `CMakeLists.txt` sets `PD_FAMILY power`.
The core then links the power extension instead of the light extension, and `pd.h` exposes
`pd_settings_t.pwr` instead of `printer` and `light`.

## Build, test, and package

Run commands from the repository root. The build uses the Docker image
`espressif/idf:v5.5.5`. The power build embeds the shared gzip UI, so `build.sh` runs the Bun UI build first.

```bash
./tools/build.sh pwr                 # Firmware and install ZIP
./tools/build.sh pwr fullclean       # Clean firmware build
for t in test/host/pwr_*/run.sh; do bash "$t"; done
bash test/tools/run.sh
python3 -m unittest discover -s ui -p 'test_devserver.py'   # Mock of the power API
python3 ui/devserver.py --product pwr                        # Browser mock; run bun run build in ui/ first
```

`build.sh` writes `build/pwr` and `dist/pwr/panda_pwr_open.bin`, then assembles the install ZIP from
`install/` and the app image. The app must fit `0x140000` bytes (1,310,720 bytes). A docs-only
`install/` directory is supported: the package then has no auxiliary binary.

The install directory holds no binary and no USB recovery file. [`install/INSTALL.md`](install/INSTALL.md)
describes the stock `/setotadata` first install, the manual power cycle, the `/ota` update, and the
stock restore. Device writes need the owner's approval.

## API and Home Assistant

[API.md](API.md) is the normative contract. The normal build registers `/`, `/ws`, `/ota`,
`/api/settings`, `/api/info`, `/api/state`, `/api/command`, `/api/wifi/scan`, `/api/log`, the
Panda Touch fallback routes `POST /cmd` and `GET /get_power`, the stock monitoring route `GET /update_ele_data`, and the captive probes. In normal mode `/` is the shared gzip web UI with the Power page and the PWR setup wizard;
safe mode keeps the small recovery page. Wi-Fi and Home Assistant are set in that UI or with `POST /api/settings`. The light-only printers, audio, and
diagnostics routes, and the stock `/set` route, are absent.

Home Assistant uses the device discovery topic and the base topic `panda_pwr/<mac12>`. The entity
names, topics, payloads, and units are in [API.md](API.md).

## Phase 5 software status

Checks that ran in this worktree. No check ran on a device.

| Check | Observed result |
|---|---|
| Shared UI | 77,577 B gzip at phase 5, gate 98,304 B (`ui/pack.cjs` fails above it; 81,920 B until D8 was revised). |
| PWR build | `./tools/build.sh pwr fullclean`: no warning. Image 1,071,984 B of 1,310,720 B (238,736 B free), with the status LED, the button, and the Touch countdown. DIRAM 96,972 B used, 94,372 B free. |
| Light builds | `status` 1,288,464 B and `jetpack_v2` 1,288,496 B: growth equals the gzip growth within padding. Light preprocessor output of the changed core files is identical to `HEAD`. |
| Tests | 18 host suites (the new `pwr_indicator` and `pwr_button` among them), 743 offline tool checks, 49 mock tests, and 7 UI unit tests pass. |
| Not run | Any PWR or ESP32-C2 check, including the device HTTP socket budget with the UI page. |

## Phase 4 software status

Checks that ran in this worktree. No check ran on a device. Gate 2 is deferred: no ESP32-C2 board exists.

| Check | Observed result |
|---|---|
| Host suites | All 16 pass, including `pwr_touch`, `pwr_netpolicy`, and `pwr_credentials`. |
| Offline tool tests | `bash test/tools/run.sh`: 741 passed. |
| PWR build | No warning. Image 962,448 B of 1,310,720 B (+35,072 B). DIRAM 93,434 B used, 97,910 B free. |
| Light builds | `status` and `jetpack_v2` pass with no warning and no Touch or ESP-NOW application object. |
| S3 bench | Observed on an ESP32-S3 with the scratch bench application (not the C2, no load): bind in both modes with one accept, Touch commands, restart reconnect with the access point on the Touch channel chosen out of two, remote and local unbind (the Touch removes the PWR itself after a local unbind), link loss at 10 s with recovery, the OTA gate, and credentials ignored on a Touch resend. The owner task kept at least 896 B of its 4096 B stack free. Details: [DESIGN.md](DESIGN.md) section 14. |
| Not run | Gate 2 (C2), G22, conflict, hold, and roam on a real network, and any check on a PWR. |

## Phase 3 status

The software gate is recorded only for checks that ran in this worktree. No check ran on a device.

| Check | Observed result |
|---|---|
| Power host suites | `pwr_settings`, `pwr_control`, `pwr_meter`, `pwr_persist`, and `pwr_protect` pass. |
| Existing host suites | The eight light suites pass. |
| Offline tool tests | `bash test/tools/run.sh` passes, including the PWR metadata, install, and restore cases. |
| Light products | `./tools/build.sh status` and `./tools/build.sh jetpack_v2` pass on a clean build. |
| PWR build | `./tools/build.sh pwr fullclean` passes with no warning. The image is 927,376 B of the 1,310,720 B slot (70.7%). DIRAM uses 89,746 B and leaves 101,598 B. The ELF has no light, printer, Bambu, SSDP, DDP, audio, or LED-strip symbol. |
| Light wire differential | Settings and HA documents are unchanged. `/api/info` only appends the three `features` flags. |
| Feasibility gate 1 | Not run. It needs an authorized device session with no mains load. |
| Meter energy (G16) | Phase 3: gated off, energy null. Since the meter follow-up the production mode is the free-running 24-bit counter (datasheet EMUCON2 bit 10); the bench confirmation is open. |

The gate 1 procedure is in [DESIGN.md](DESIGN.md) section 10.2. A build, a host test, or an offline
script test does not prove that the firmware boots, that the relay or USB1 output behaves, or that
the meter wiring is correct.
