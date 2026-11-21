# Panda Breath probe firmware

`breath` is the probe-only firmware for the BIQU (BIGTREETECH) Panda Breath chamber heater and filter. It reports
hardware facts through `GET /api/probe` and runs bounded manual output tests through `POST /api/command`. It has no
thermostat, no temperature target, no printer connection, and no Home Assistant heater entity. **A product directory
is not a support claim.** Chamber-heater control is not supported by this product.

The hardware evidence, with its observed, decoded, and inferred labels, is in
[`../../docs/hardware-breath.md`](../../docs/hardware-breath.md). The wire contract is [`API.md`](API.md). The install
and probe procedure is [`install/INSTALL.md`](install/INSTALL.md).

## Scope

The probe:

- Starts with every output low, before any request.
- Reads the bootloader header, the partition table, otadata, security flags, the stock NVS record names and sizes,
  the reference-resistor strap, the four buttons, both ADC channels, and the zero-cross input.
- Reports them, with labels and nulls, on `GET /api/probe`.
- Runs one LED, one blower, or one heater pulse at a time, plus a stop action.
- Allows one heater pulse per boot, with the blower forced on and an abort at an estimated 80 °C element temperature
  or at any thermistor fault or stale sample.
- Serves the shared setup and OTA interface without a probe page.

It does not implement a thermostat, a printer link, phase-angle blower control, persistent output state, a generic
GPIO write, credential import, or an automatic test retry.

## Source map

| File | Kind | Owns |
|---|---|---|
| `main/app_main.c` | ESP only | First safe-pin call, shutdown registration, product descriptor, `pd_start`. |
| `main/breath_board.h` | Pure constants | Pins, levels, timing limits, ADC constants. |
| `main/breath_types.h` | Pure | Measurements, requests, results, snapshots, bounded capacities. |
| `main/breath_ext.c` | ESP only | Startup stages, no-op hooks, settings rejection, OTA handshake. |
| `main/breath_web.c` | ESP only | Probe route, info features, command parsing, status mapping. |
| `main/breath_control.c/.h` | ESP only | The one owner task, request queue, snapshot publication, ADC scheduling. |
| `main/breath_outputs.c/.h` | ESP only | Pin setup, owner writes, hardware deadline ISR, fail-off paths. |
| `main/breath_inputs.c/.h` | ESP only | ADC calibration, strap test, button and zero-cross interrupts. No task. |
| `main/breath_inventory.c/.h` | ESP only | Bounded flash, partition, security, OTA, and NVS reads. No task. |
| `main/breath_control_logic.c/.h` | Pure | Output-test state machine and admission rules. |
| `main/breath_probe_logic.c/.h` | Pure | Divider conversion, NTC estimate, strap classification, edge statistics. |
| `main/breath_probe_json.c/.h` | Pure | Bounded JSON writer for the report. |
| `tools/install-from-stock.sh` | Script | Validate the local image, recognize stock over HTTP, upload once, poll for the boot. |
| `tools/restore-stock.sh` | Script | Verify the pinned V1.0.4 image and restore stock once. |
| `tools/image_check.py` | Script | Read-only C3 application-image validation. |
| `tools/stock_probe.py` | Script | Bounded, HTTP-only stock identity check. No WebSocket. |
| `tools/report.sh` | Script | `GET /api/probe` and a structured report. It starts no test. |

Product metadata:

| File | Content |
|---|---|
| `CMakeLists.txt` | `panda_breath_open`, `PROJECT_VER` (the only version source), `PD_FAMILY heater`, shared components, cJSON nesting limit. |
| `product.conf` | `DEFAULT_HOST=panda-breath-red.iot`. |
| `partitions.csv` | Stock-compatible rows with `app0` and `app1` of `0x1E0000`. |
| `sdkconfig.defaults` | C3 flash, no console, watchdog, OTA, and timer settings. |

The shared core is in `components/pd_common/`. The product `CMakeLists.txt` sets `PD_FAMILY heater`, so the core links
the heater hooks of this product and not the light or power extension. The firmware embeds the heater UI bundle
(`components/pd_common/www/heater/index.html.gz`): a three-step setup (language, Wi-Fi, finish) and the Settings page. It has
no probe page and no Home Assistant page. `python3 ui/devserver.py --product breath` serves it with a mock device.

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
bash test/host/breath_probe/run.sh      # edge statistics, strap, divider, NTC table, faults
bash test/host/breath_control/run.sh    # output state machine, admission, pulse allowance, aborts
bash test/host/breath_json/run.sh       # schema, nulls, escaping, inventory bounds, overflow
bash test/host/heater_settings/run.sh   # third family, core-only settings, foreign-family rejection
bash test/host/ota/run.sh               # OTA image head, C3 acceptance and wrong-chip rejection
python3 test/tools/test_breath_image.py # synthetic C3 image rules
bash test/tools/test_breath.sh          # HTTP recognition, install, restore, and report
bash test/tools/run.sh                  # the shared offline registry, which includes the Breath suite
```

The host suites use stubs and run on the host only. The tool suites use a loopback HTTP fixture, a stub `curl`, and
synthetic images. No test contacts a device or downloads the stock image.

## Status

Probe firmware. No build or test result from this directory is a device result. These hardware facts remain
open and are listed in [`../../docs/hardware-breath.md`](../../docs/hardware-breath.md):

- The SSR active level and the heater output role (inferred).
- GPIO0 and GPIO1 sensor roles, the NTC part, and the table conversion (inferred).
- The stock partition table from a flash dump (decoded vendor and DragonBreath evidence only).
- The installed bootloader version, secure boot and flash encryption state, and V1.0.4 boot under the retained
  bootloader.
- Blower drive timing, LED and button pin assignments, and thermistor accuracy.

The heater active level is inferred. Keep the external mains cut-off at `panda-pwr-red.iot` within reach at every
output test. That relay also powers the printer.
