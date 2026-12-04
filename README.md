# Panda custom firmware

Community replacement firmware for BIGTREETECH Panda devices. This repository holds shared source and one
directory per product. A directory or a mention in these notes is not a support claim.

## Products


| Product      | State                                                                                       | Details                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                       |
| ------------ | ------------------------------------------------------------------------------------------- | ------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------- |
| `status`     | Supported. The current product.                                                             | Panda Status V1 light bar on ESP32-C3-MINI-1 with 4 MB flash and 25 LEDs. It shows Bambu Lab printer status, or colors from a WLED DDP sender, and works with Home Assistant over MQTT. See [`products/status/README.md`](products/status/README.md).                                                                                                                                                                                                                                                                                                                                                         |
| `jetpack_v2` | Panda Jetpack v2. Light firmware, version 0.2.0, installed and checked on the owner's unit. | Shared light firmware with a 12-pixel ring and a separate 4-pixel logo light. It shows printer status, works with Home Assistant over MQTT, and keeps network and device settings. It has no audio. The fan speed uses a local PWM input, and read-only diagnostics are on. See [`products/jetpack_v2/README.md`](products/jetpack_v2/README.md).                                                                                                                                                                                                                                                             |
| `pwr`        | Power firmware. Complete and running on the owner's PWR.                                    | Panda PWR on ESP32-C2: AC relay and USB1 output, HLW8110 metering, protection, and the shared core. Phase 5 has an API, a Home Assistant interface, a Panda Touch ESP-NOW link that has an ESP32-S3 bench result only, and the shared web UI with a Power page and a PWR setup wizard. It drives a status LED (decoded from the stock image, not seen on a device) and a button on GPIO10 (neither seen on a device). The owner considers it complete, and it runs on the owner's PWR (owner report, 2026-11-16). Gap G2 (relay state during reset) is still open. See [`products/pwr/README.md`](products/pwr/README.md) and its [API contract](products/pwr/API.md). |
| `breath`     | Chamber heater and filter firmware. Runs on the owner's unit (owner report, 2026-11-22).     | Panda Breath on ESP32-C3: Auto, On, and Dry chamber-heater and filter control, a Bambu Lab printer link, Home Assistant over MQTT, and stock `/ws` compatibility. The web UI and the heater state machine handle drying, purge, filter life, and sensor faults. See [`products/breath/README.md`](products/breath/README.md), its [API contract](products/breath/API.md), and the [install and use guide](products/breath/install/INSTALL.md). |


Each product version is `PROJECT_VER` in its own `CMakeLists.txt`. Do not copy the current version into
another file.

V1 hardware checks in this repository are historical. A check on 2026-11-01 used firmware version 0.1.6,
which started from `app0` under the stock bootloader on the owner's unit. The checks covered setup over
the hotspot, 25 LEDs, GRB order, Wi-Fi join and rejoin, and recovery from a wrong Wi-Fi password. A
printer connection and Home Assistant were not checked. These observations do not verify the current
version or another product.

## Repository model

Shared source:


| Path                    | Content                                                                                                       |
| ----------------------- | ------------------------------------------------------------------------------------------------------------- |
| `components/pd_common/` | Shared core for every family, the light extension, `pd.h`, `pd_printer.h`, and the embedded UI assets.        |
| `ui/`                   | Preact and TypeScript UI, API client, mock server, and build.                                                 |
| `test/host/`            | Host C tests for shared logic, the light firmware, the power units, and the heater product.                    |
| `test/tools/`           | Offline tests for the product helper and the root, V1, Jetpack v2, PWR, and Breath scripts.                   |
| `tools/`                | Root product-aware scripts and `tools/product.sh`.                                                            |
| `docs/`                 | Shared light behavior, wire contract, and V1 hardware evidence.                                               |


Each product owns its directory under `products/<slug>/`:

- The application entrypoint that supplies the `pd_product_t` descriptor.
- `CMakeLists.txt` with the ESP-IDF project name and the only firmware version.
- `product.conf` with the product default host. This file is data, not shell.
- Partition table, `sdkconfig.defaults`, install files, and product-local stock tools.

The product `CMakeLists.txt` also sets `PD_FAMILY` to `light`, `power`, or `heater` before the ESP-IDF project
include. The shared core supplies the boot guard, network, settings store, web server, OTA, and Home
Assistant MQTT for every family. The light extension supplies the light, printer, relay, DDP, and
audio code. The power product supplies its own extension in `products/pwr/main/`. The heater product supplies
the heater extension in `products/breath/main/`.

`tools/product.sh` is the product resolver. It exposes `product_list` and `product_load <slug>`.
`product_load` sets `PRODUCT`, `PDIR`, `PROJECT`, `VERSION`, and `DEFAULT_HOST`. The slug must match
`^[a-z][a-z0-9_]*$`. A product is resolvable only with both `products/<slug>/CMakeLists.txt` and
`products/<slug>/product.conf`. `product.conf` is data, not shell, and needs exactly one `DEFAULT_HOST`
line. The stable product list omits every directory without this metadata.
Missing, duplicate, or unsafe metadata rejects the product before external work.

The build also needs `partitions.csv` with an `app0` row and an `install/` directory. It uses that app
slot and install layout. It writes `build/<product>` and
`dist/<product>/<project>.bin`, then assembles an install ZIP from the product install files. For `status`,
the image fits the 1984 KiB V1 `app0` slot and the package is `dist/status/panda_status_open-<version>.zip`.

## Build

Use Docker with the official ESP-IDF v5.5.5 image. Use Bun on the host for the web UI.

```bash
./tools/build.sh status            # UI, firmware, size check, install ZIP
./tools/build.sh status fullclean  # Clean firmware build
./tools/build.sh pwr               # ESP32-C2 power build; embeds the power UI
./tools/build.sh breath            # ESP32-C3 heater build; embeds the heater UI
```

Build firmware only with `./tools/build.sh <product>`. Do not use `idf.py flash`: it writes the bootloader
and the partition table.

Every build, `pwr` included, runs the Bun UI build first, which writes one gzip page per family. Each firmware embeds
its own page, at most 98,304 bytes per bundle. A build is not a hardware result, and it is not approval to write a device.

## Install and update

Device writes require user authorization. A host is required for a first install. The network update and
stock restore use the selected product default host when the host argument is absent. For `status`, that
host is `pandastatus.local`.

```bash
./tools/install-from-stock.sh status 10.10.20.162   # One-time install from V1 stock firmware V2.0.0
./tools/ota.sh status 10.10.20.162                  # Update a device that runs this firmware
./tools/restore-stock.sh status 10.10.20.162        # Return to stock V2.0.0 from 0.2.4 or later
```

The `jetpack_v2` commands take the same form. Its default host is `pandajetpack.local`. Its steps and
risks are in [`products/jetpack_v2/install/INSTALL.md`](products/jetpack_v2/install/INSTALL.md).

The `pwr` commands take the same form. Its default host is `pandapwr.local`. Disconnect every load
before a first install. The PWR steps, the no-load rule, and the G2 prerequisite are in
[`products/pwr/install/INSTALL.md`](products/pwr/install/INSTALL.md).

The `breath` commands take the same form. Its default host is `panda-breath-red.iot`. Its first install
requires stock V1.0.3 or later and names the PWR relay at `panda-pwr-red.iot` as the external mains cut-off.
The install and use guide is in [`products/breath/install/INSTALL.md`](products/breath/install/INSTALL.md).

The root stock wrappers dispatch only to `products/<slug>/tools/install-from-stock.sh` and
`products/<slug>/tools/restore-stock.sh`. They refuse an absent implementation before networking.

The V1 procedure is in [`products/status/install/FLASHING.md`](products/status/install/FLASHING.md). It
covers the app-only writes, USB recovery, and the stock return conditions.

## Documentation


| Document                                                             | Scope                                                                                                |
| -------------------------------------------------------------------- | ---------------------------------------------------------------------------------------------------- |
| [`products/status/README.md`](products/status/README.md)             | V1 onboarding, source map, and install safety rules.                                                 |
| [`products/jetpack_v2/README.md`](products/jetpack_v2/README.md)     | Jetpack v2 light firmware, its product facts, and its HTTP routes.                                   |
| [`products/pwr/README.md`](products/pwr/README.md)                   | PWR status, source map, and build and test entry.                                                    |
| [`products/pwr/API.md`](products/pwr/API.md)                         | Normative power HTTP, WebSocket, settings, command, Touch link, web UI, and Home Assistant contract. |
| [`products/pwr/API.md`](products/pwr/API.md)                   | PWR power contract, Touch link, Home Assistant, and open gaps.                                               |
| [`products/pwr/install/INSTALL.md`](products/pwr/install/INSTALL.md) | PWR first install, update, and stock restore.                                                        |
| [`docs/API.md`](docs/API.md)                                         | Shared light HTTP, WebSocket, settings JSON, and Home Assistant contract.                            |
| [`docs/hardware.md`](docs/hardware.md)                               | Hardware device index, evidence rules, required evidence, comparison, and analysis method.           |
| [`docs/hardware-status.md`](docs/hardware-status.md)                 | Panda Status V1 hardware, stock firmware, flash backup, and recorded checks.                         |
| [`docs/hardware-jetpack-v2.md`](docs/hardware-jetpack-v2.md)         | Panda Jetpack v2 hardware, stock firmware, updater, and device readouts.                             |
| [`docs/hardware-pwr.md`](docs/hardware-pwr.md)                       | Panda PWR hardware, meter, stock firmware, flash layout, and Touch link.                             |
| [`docs/hardware-breath.md`](docs/hardware-breath.md)                 | Panda Breath hardware, stock firmware, and DragonBreath evidence.                                    |
| [`products/breath/README.md`](products/breath/README.md)             | Breath heater scope, source map, build, test, and open hardware facts.                               |
| [`products/breath/API.md`](products/breath/API.md)                   | Normative Breath command, settings, state, stock `/ws`, and Home Assistant contract.                 |
| [`products/breath/install/INSTALL.md`](products/breath/install/INSTALL.md) | Breath first install, use, update, recovery, and stock restore.                                |
| [`components/pd_common/pd.h`](components/pd_common/pd.h)             | C module contract for the shared light firmware.                                                     |


`docs/API.md` covers the shared light firmware for `status` and `jetpack_v2`.
The product sections in each document list the differences. Each `docs/hardware-<device>.md` file records evidence
for one device only.
These documents do not extend the lighting API to PWR or Breath.
The PWR power contract is [`products/pwr/API.md`](products/pwr/API.md). The Breath heater contract is
[`products/breath/API.md`](products/breath/API.md).

## Tests

```bash
bash test/run.sh                  # every host suite plus the tool tests
bash test/host/fx/run.sh        # light effects, music effects, progress fill, gamma, current limit
bash test/host/light/run.sh     # light state machine, plans and effects
bash test/host/ddp/run.sh       # DDP packet parse and committed frame rules
bash test/host/audio/run.sh     # sound level, noise gate, automatic gain, beat detection
bash test/host/fan/run.sh       # fan PWM duty, three-entry median, steady phase, missed edges
bash test/host/printer/run.sh   # Bambu report merge, phases, HMS, HA input, SSDP parser
bash test/host/light_docs/run.sh # light HA, state, and settings documents equal the pre-heater baseline
bash test/host/light_ha/run.sh  # HA light brightness on the master, refused mode and color commands commit nothing
bash test/host/relay/run.sh     # relay packets, serial filter, relay choice, handover
bash test/host/settings/run.sh  # settings validation, secrets, NVS save, size limit
bash test/host/ota/run.sh       # wrong-product check of the OTA image head
bash test/host/bootguard/run.sh # crash-loop fallback rules
bash test/host/ha_owed/run.sh   # HA broker work owed per connection: retry delay, requests during a pass, stale passes
bash test/host/pwr_settings/run.sh  # power settings defaults, ranges, family rejection, OTA gate
bash test/host/pwr_control/run.sh   # power owner state machine, ordered Touch ingress, countdown, applied results
bash test/host/pwr_touch/run.sh     # Touch envelope, AA codec, R/S matrix, bind sweep, status bytes, record v2
bash test/host/pwr_web/run.sh       # POST /cmd and GET /get_power wire bytes, /api/command mapping
bash test/host/pwr_ha/run.sh        # power HA discovery, topic routes, pause button, full-u32 duration number
bash test/host/pwr_meter/run.sh     # HLW8110 codec, conversions, energy modes, 0x42 word, non-blocking reads
bash test/host/pwr_history/run.sh   # last-minute power ring: order, wrap, gaps, clamp
bash test/host/pwr_persist/run.sh   # record writes, retries, generations, one scheduler for every key
bash test/host/pwr_protect/run.sh   # P1, P1b, P2, P4, P5, P7, P8 and profile checks
bash test/host/pwr_button/run.sh    # button edges, the 2 s bind trigger, native short press
bash test/host/pwr_credentials/run.sh # credential save only when unset; typed owner settings update
bash test/host/pwr_indicator/run.sh # indicator patterns and fault display
bash test/host/pwr_netpolicy/run.sh # legal channels, bind lease, release keep window, join gate
bash test/host/breath_sensor/run.sh  # strap, divider, NTC table, sensor faults
bash test/host/breath_change/run.sh  # native, stock /ws, and HA change parsing, one settings patch, request order
bash test/host/breath_ha/run.sh      # 35 discovery components, retired-topic migration, command templates, HA state
bash test/host/breath_control/run.sh # heater output state machine, admission, aborts
bash test/host/breath_owner/run.sh   # owner pass, 100 ms lease, ISR-off reconciliation, boot latch
bash test/host/breath_legacy/run.sh  # stock /ws settings keys, snapshot types, L1 root scope, fault-only heater status
bash test/host/breath_history/run.sh # graph ring order, gaps, cursor, wrap, lost flag
bash test/host/breath_native/run.sh # native state, fault and history JSON field sets
bash test/host/breath_policy/run.sh  # mode, material, trigger, purge and dry policy
bash test/host/breath_safety/run.sh  # sensor faults, detectors, and fault decisions
bash test/host/breath_thermostat/run.sh # predicted switch-off, dwell and trend
bash test/host/breath_panel/run.sh   # debounce, gestures, LED state priorities
bash test/host/breath_persist/run.sh # record codecs, checksums and retention rules
bash test/host/breath_settings/run.sh # heater settings defaults, ranges, migration and diff
bash test/host/heater_settings/run.sh # third family, core-only settings, foreign-family rejection
python3 test/host/pwr_web/test_mock.py  # power mock countdown, byte 42, OTA freeze, Touch fallback bodies
bash test/tools/run.sh          # product metadata and script behavior with offline stubs
```

The host tests cover shared C logic and the light, power, and heater products. `test/tools/run.sh` covers the product
helper and the root, V1, Jetpack v2, PWR, and Breath scripts, including the Breath suite. Its stubs replace Docker,
network tools, and device calls.
The power suites run on the host only. They do not verify the HLW8110 driver, the relay or USB1
output, the energy counter mode, or protection timing on a load.

The Breath suites and tool tests run on the host only. They do not verify the SSR active level, the heater or blower
output, thermistor accuracy, interrupt latency, or the retained bootloader.

The UI has a local mock server for browser testing: `python3 ui/devserver.py`, or `python3 ui/devserver.py --product pwr` for the power family. The mock accepts the
`ddp` source with its mode rule and reports `light.stream`. The mock is not part of the firmware image.

## License

Copyright 2026 Jonathan Bradshaw. This firmware is free software under the GNU General Public License,
version 3 or any later version (`GPL-3.0-or-later`). [LICENSE](LICENSE) holds the full text. Each source file
names its license in an `SPDX-License-Identifier` line.

If you distribute a firmware image, built or modified, you must also offer its complete source under the same
license. GPLv3 section 6 also requires the installation information for consumer devices.

Third-party code keeps its own license:

|Code|License|
|---|---|
|ESP-IDF and the managed components `mdns`, `led_strip`, `json_parser`, `esp_codec_dev`|Apache-2.0|
|cJSON and jsmn copies in `test/host/*/vendor/` (host tests only)|MIT|
|`json_parser` copy in `test/host/printer/vendor/` (host tests only)|Apache-2.0|
|Preact and `@preact/signals`, inlined in the web UI|MIT|

This project is not affiliated with BIGTREETECH. Product names are trademarks of their owners.
