# Panda Breath heater firmware

`breath` is the chamber heater and filter firmware for the BIQU (BIGTREETECH) Panda Breath. It controls the heater,
blower, and filter in Auto, On, and Dry modes, follows a Bambu Lab printer over the LAN, and publishes its state to
Home Assistant. It also answers the stock `chat` WebSocket clients. **A product directory is not a support claim.**

The hardware evidence, with its observed, decoded, and inferred labels, is in
[`../../docs/hardware-breath.md`](../../docs/hardware-breath.md). The wire contract is [`API.md`](API.md). The install
and use guide is [`install/INSTALL.md`](install/INSTALL.md).

## Design rules

- **One read source.** Configuration values come only from the settings record (`pd_settings_get`). Runtime values
  come only from the owner snapshot (`breath_control_snapshot`). A derived value has one pure function that every
  surface calls: `breath_printer_bound` for the stock `printer_bind`, `breath_dry_hours` for the Dry preset hours, and
  the native JSON renderers for the web, stock `/ws`, and Home Assistant documents.
- **One write path.** Every change from `POST /api/command`, stock `/ws`, and Home Assistant parses into one
  `breath_change_t` and goes through `breath_control_change()`. It validates the whole change, then sends one owner
  request that carries it. The owner checks every runtime action on a scratch copy of its state, commits the settings
  in RAM, and only then commits the checked runtime state, so a refused change applies nothing. A filter reset is a
  standalone change. The four panel buttons already go through the owner state machine.

## Scope

The firmware:

- Starts with every output off, before any request, and enforces every heater deadline in a 1 ms ISR.
- Reads both thermistors, the reference-resistor strap, and the four panel buttons.
- Runs Auto, On, and Dry modes with per-material temperatures, measured-bed activation temperatures, purge, and cooldown.
- Tracks filter use, remaining life, and the replacement due flag. The filter baseline survives a restart.
- Keeps the operating state across a restart: the selected mode, Off, and a running drying timer (saved every
  10 minutes while it runs).
- Follows a Bambu Lab printer directly or through a Panda relay, with the 60 s stale rule and heater-critical field
  checks.
- Publishes the native state, the heater history, and the fault list. It controls the same state from the web UI,
  stock `/ws`, and its 36 Home Assistant entities.
- Serves the shared setup, settings, OTA, and recovery interface with the heater UI bundle.

It does not import stock Wi-Fi credentials, drive a phase-angle blower, write a generic GPIO, or keep fault records
across a restart. Faults are RAM only, and the Off path clears the latch.

## Source map

| File | Kind | Owns |
|---|---|---|
| `main/app_main.c` | ESP only | First safe-pin call, shutdown registration, product descriptor, `pd_start`. |
| `main/breath_board.h` | Pure constants | Pins, levels, safety limits, ADC and NTC constants. |
| `main/breath_types.h` | Pure | Measurements, requests, results, views, settings, and bounded capacities. |
| `main/breath_ext.c` | ESP only | Startup stages, settings members, state additions, and the OTA handshake. |
| `main/breath_change.c/.h` | Pure + cJSON | The native, stock `/ws`, and Home Assistant parsers, the one settings patch, and the owner request order. |
| `main/breath_web.c` | ESP only | The heater commands, history and fault routes, and the stock `/ws` adapters. |
| `main/breath_ha.c` | ESP only | Home Assistant state, the 35 discovery components, the retired-topic migration, and commands. |
| `main/breath_control.c/.h` | ESP only | The one owner task, request queue, snapshot publication, ADC scheduling, and `breath_control_change`. |
| `main/breath_outputs.c/.h` | ESP only | Pin setup, owner writes, hardware deadline ISR, fail-off paths. |
| `main/breath_inputs.c/.h` | ESP only | ADC calibration, strap test, and button interrupts. No task. |
| `main/breath_control_logic.c/.h` | Pure | Owner state machine, admission rules, and mode transitions. |
| `main/breath_policy.c/.h` | Pure | Mode, material, trigger, purge, drying, and Dry preset hours. |
| `main/breath_sensor_logic.c/.h` | Pure | Divider conversion, NTC estimate, strap classification, and sensor faults. |
| `main/breath_safety.c/.h` | Pure | Heat admission: sensor validity, staleness, table bounds, strap, printer holds, output readiness, fault latch. |
| `main/breath_thermostat.c/.h` | Pure | Predicted switch-off, dwell, and trend. |
| `main/breath_panel_logic.c/.h` | Pure | Debounce, gestures, and the four LED states. |
| `main/breath_history.c/.h` | Pure | One-second graph ring. |
| `main/breath_native_json.c/.h` | Pure + cJSON | Native heater, printer, history, and fault documents. |
| `main/breath_persist.c/.h` | Pure | Filter and operating-state records, checksums, and the save rules. |
| `main/breath_store.c/.h` | ESP only | NVS record load and save. |
| `main/breath_printer.c/.h` | Pure | Shared printer snapshot to the Breath view, and `breath_printer_bound`. |
| `main/breath_settings.c/.h` | Pure + cJSON | Heater settings defaults, ranges, migration, patch, and document. |
| `tools/install-from-stock.sh` | Script | Validate the local image, recognize stock over HTTP, upload once, poll for the boot. |
| `tools/restore-stock.sh` | Script | Verify the pinned V1.0.4 image, require an idle heater, and restore stock once. |
| `../../tools/image_check.py` | Script | Shared read-only application-image validation for every product. |
| `tools/stock_probe.py` | Script | Bounded, HTTP-only stock identity check. No WebSocket. |

Product metadata:

| File | Content |
|---|---|
| `CMakeLists.txt` | `panda_breath_open`, `PROJECT_VER` (the only version source), `PD_FAMILY heater`, shared components, cJSON nesting limit. |
| `product.conf` | `DEFAULT_HOST=panda-breath-red.iot`. |
| `partitions.csv` | Stock-compatible rows with `app0` and `app1` of `0x1E0000`. |
| `sdkconfig.defaults` | C3 flash, no console, watchdog, OTA, WebSocket post-handshake, and timer settings. |

The shared core is in `components/pd_common/`. The product `CMakeLists.txt` sets `PD_FAMILY heater`, so the core links
the heater hooks of this product and not the light or power extension. The firmware embeds the heater UI bundle
(`components/pd_common/www/heater/index.html.gz`): setup, the Heater page, the Printer page, settings, Home Assistant,
and diagnostics. `python3 ui/devserver.py --product breath` serves it with a mock device.

## Build and package

Run commands from the repository root. The build uses the Docker image `espressif/idf:v5.5.5` and the shared Bun UI
build.

```bash
./tools/build.sh breath              # Firmware and install ZIP
./tools/build.sh breath fullclean    # Clean firmware build
```

`build.sh` writes `build/breath` and `dist/breath/panda_breath_open.bin`, then assembles
`dist/breath/panda_breath_open-<version>.zip` from `install/` and the image. The image must fit the `0x1E0000` app slot,
1966080 bytes.

The build is not a hardware result. Do not use `idf.py flash`: it writes the bootloader and the partition table. The
install path in [`install/INSTALL.md`](install/INSTALL.md) writes one app image through the receiver's OTA endpoint.

## Test

```bash
bash test/host/breath_sensor/run.sh     # strap, divider, NTC table, sensor faults
bash test/host/breath_change/run.sh     # native, stock /ws, and HA parsing, one settings patch, request order
bash test/host/breath_ha/run.sh         # 35 discovery components, retired-topic migration, command templates, HA state
bash test/host/breath_control/run.sh    # owner state machine, admission, aborts
bash test/host/breath_owner/run.sh      # owner pass, 100 ms lease, ISR-off reconciliation, boot latch
bash test/host/breath_legacy/run.sh     # stock /ws settings and status documents
bash test/host/breath_history/run.sh    # graph ring order, gaps, cursor, wrap, lost flag
bash test/host/breath_native/run.sh     # native state, fault and history JSON field sets
bash test/host/breath_policy/run.sh     # mode, material, trigger, purge and dry policy
bash test/host/breath_safety/run.sh     # sensor faults, detectors, and fault decisions
bash test/host/breath_thermostat/run.sh # predicted switch-off, dwell and trend
bash test/host/breath_panel/run.sh      # debounce, gestures, LED state priorities
bash test/host/breath_persist/run.sh    # record codecs, checksums, filter retention, and the operating-state save rule
bash test/host/breath_settings/run.sh   # heater settings defaults, ranges, migration and diff
bash test/host/heater_settings/run.sh   # third family, core-only settings, foreign-family rejection
bash test/host/ota/run.sh               # OTA image head, C3 acceptance and wrong-chip rejection
python3 test/tools/test_breath_image.py # synthetic C3 image rules
bash test/tools/test_breath.sh          # HTTP recognition, install, idle gate, and restore
bash test/tools/run.sh                  # the shared offline registry, which includes the Breath suite
```

The host suites use stubs and run on the host only. The tool suites use a loopback HTTP fixture, a stub `curl`, and
synthetic images. No test contacts a device or downloads the stock image.

## Status

Product status: see the product table in [`../../README.md`](../../README.md). The firmware version is
`PROJECT_VER` in `products/breath/CMakeLists.txt`. No build or
test result from this directory is a device result. The hardware facts that remain open are listed in
[`../../docs/hardware-breath.md`](../../docs/hardware-breath.md) under "Not established".

The external mains cut-off is the PWR relay at `panda-pwr-red.iot`. That relay also powers the printer. Keep it within
reach when you work on the heater.
