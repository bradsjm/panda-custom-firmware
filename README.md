<div align="center">

# Panda Custom Firmware

Community firmware for BIGTREETECH Panda lights, power controllers, and chamber heaters.

[![License: GPL-3.0-or-later](https://img.shields.io/badge/license-GPL--3.0--or--later-116658.svg)](LICENSE)
[![Firmware: ESP-IDF](https://img.shields.io/badge/firmware-ESP--IDF-116658.svg)](#build)
[![Web UI: Preact](https://img.shields.io/badge/web_UI-Preact-116658.svg)](ui/)
[![Home Assistant: MQTT](https://img.shields.io/badge/Home_Assistant-MQTT-116658.svg)](#products)

[Install](#install) · [Products](#products) · [Update or Restore](#update-or-restore) ·
[Build](#build) · [Documentation](#documentation) · [Tests](#tests)

![Light bar, illuminated fan ring, power meter, and chamber heater](docs/panda-firmware.svg)

</div>

## Install

**Choose your model:** [Status V1](products/status/install/FLASHING.md) ·
[Jetpack v2](products/jetpack_v2/install/INSTALL.md) · [PWR](products/pwr/install/INSTALL.md) ·
[Breath](products/breath/install/INSTALL.md)

**Panda Status V1 only, from stock V2.0.0 over Wi-Fi.** Start at the repository root with Docker, Bun,
Bash, Python 3, `sha256sum`, and `curl`. Replace `10.10.20.162` with the IP address of your light bar.

> [!WARNING]
> Get the device owner's approval before you write to a device. Never use `idf.py flash`:
> it writes the bootloader and the partition table. If the new V1 app cannot start, recovery requires USB.

```bash
./tools/build.sh status
./tools/install-from-stock.sh status 10.10.20.162
```

When the bar restarts, join `PandaStatus-XXXX` from the same computer. Wait for the script to confirm
the running version. Open the address it prints to [finish setup and check the LEDs](products/status/install/FLASHING.md#first-use).

### Before You Install on Another Model

- **Jetpack v2:** Use Wi-Fi only. There is no USB recovery. The first update after installation overwrites stock firmware.
- **PWR:** Disconnect all AC and USB loads. Keep them disconnected until the
  [G2 bench check](docs/hardware-pwr.md#open-gaps) confirms that the relay stays open during reset.
- **Breath:** Use stock V1.0.3 or later. Check that no print is in progress.
  Test access to the [external mains cut-off](products/breath/install/INSTALL.md#safety) from a second device.
  In the documented setup, the PWR relay at `panda-pwr-red.iot` also cuts power to the printer.

## Products

Each device serves its own web interface and connects to Home Assistant over MQTT.
Only Panda Status V1 is supported. A product directory or a mention in the documentation is not a support claim.

| Product | What It Does | Status |
| --- | --- | --- |
| [Status V1](products/status/README.md) | Shows Bambu Lab printer status or WLED DDP colors on a 25-LED bar. | Supported. |
| [Jetpack v2](products/jetpack_v2/README.md) | Shows printer status on a 12-pixel ring with a separate 4-pixel logo light. | The owner installed and checked 0.2.0. |
| [PWR](products/pwr/README.md) | Controls the AC relay and USB1 output, measures power, and provides power protection. | The owner reports it complete and running (2026-11-16). G2 remains open. |
| [Breath](products/breath/README.md) | Controls the chamber heater and filter in Auto, On, and Dry modes. | Runs on the owner's unit (2026-11-22). |

<details>
<summary>Device features and limits of hardware checks</summary>

- **Status V1** uses an ESP32-C3-MINI-1 with 4 MB of flash. The
  [2026-11-01 check](docs/hardware-status.md#recorded-hardware-checks) used firmware 0.1.6
  in `app0` with the stock bootloader. It covered hotspot setup, all 25 LEDs, GRB color order,
  Wi-Fi connection and reconnection, and recovery from an incorrect Wi-Fi password.
  It did not cover the printer connection or Home Assistant.
- **Jetpack v2** shares the light firmware and saves network and device settings.
  It reads fan speed from a local PWM input and provides read-only diagnostics. It has no audio.
- **PWR** uses an ESP32-C2 and an HLW8110 meter. Phase 5 includes the Power page and setup wizard.
  The Panda Touch ESP-NOW link has an ESP32-S3 bench result only. The stock image identifies
  the status LED and GPIO10 button. The LED and button level still need device checks.
- **Breath** uses an ESP32-C3 and links to a Bambu Lab printer. The web interface and heater
  state machine handle drying, purge, filter life, and sensor faults. It accepts stock `/ws` clients.

These checks do not verify the current firmware or another device.

</details>

## Update or Restore

For **Status V1**, use one of these commands. Replace the example IP address with the current address of your bar.

```bash
./tools/ota.sh status 10.10.20.162            # Update a bar that runs this firmware
./tools/restore-stock.sh status 10.10.20.162  # Restore stock V2.0.0 from firmware 0.2.4 or later
```

A first install requires a host. For an update or a stock restore, the scripts use these defaults
if you omit the host. The commands take the same form for each product. Follow the guide for your model.

| Product Argument | Default Host | Guide |
| --- | --- | --- |
| `status` | `pandastatus.local` | [App-only writes, USB recovery, and stock restore](products/status/install/FLASHING.md) |
| `jetpack_v2` | `pandajetpack.local` | [Wi-Fi install, updates, and stock restore](products/jetpack_v2/install/INSTALL.md) |
| `pwr` | `pandapwr.local` | [No-load procedure and G2 prerequisite](products/pwr/install/INSTALL.md) |
| `breath` | `panda-breath-red.iot` | [Installation, use, recovery, and stock restore](products/breath/install/INSTALL.md) |

## Build

Use only `./tools/build.sh <product>` to build firmware. The script uses Bun on the host and
the official ESP-IDF v5.5.5 image in Docker.

```bash
./tools/build.sh status            # Panda Status V1
./tools/build.sh status fullclean  # Clean firmware build
./tools/build.sh jetpack_v2        # Panda Jetpack v2
./tools/build.sh pwr               # Panda PWR
./tools/build.sh breath            # Panda Breath
```

Each build creates one compressed web page per family. The firmware embeds only its own page
(up to 98,304 bytes). The script checks the app size and writes the image, `SHA256SUMS.txt`,
and install ZIP to `dist/<product>/`. A successful build does not verify hardware or authorize a device write.

<details>
<summary>Build inputs, versions, and output files</summary>

Each product needs a `partitions.csv` file with an `app0` row and an `install/` directory. The script
checks the image against that slot. For Status V1, the limit is 1984 KiB.

- Build directory: `build/<product>`
- App image: `dist/<product>/<project>.bin`
- Install package: `dist/<product>/<project>-<version>.zip`, for example `dist/status/panda_status_open-<version>.zip`

The only source for each firmware version is `PROJECT_VER` in the product's `CMakeLists.txt`.
Do not copy the current version into another file.

</details>

## Releases and Dependencies

Firmware releases and dependency updates use squash-merged pull requests after required CI checks pass.
Staging all four products for GitHub Releases is not a support claim.

### Firmware Releases

Release automation is on hold. No release pull requests or GitHub Releases run until the maintainer
approves the first versions and history, sets `RELEASE_APP_CLIENT_ID`, and sets
`FIRMWARE_RELEASES_ENABLED=true`.

- **Squash titles:** `fix:` and `fix(deps):` create a patch release, `feat:` creates a minor release,
  `feat!:` creates a major release, and `docs:` or `chore:` triggers no ordinary release.
- **Product scope:** Changes inside one product directory target that product. Changes to shared paths,
  including `ui/` and `components/`, target all four products (`status`, `jetpack_v2`, `pwr`, and
  `breath`).
- **Tags and versions:** Each product uses independent `<slug>-vX.Y.Z` tags. `PROJECT_VER` in each
  product's `CMakeLists.txt` remains the sole build version input. A manifest version of `0.0.0`
  indicates no prior release.
- **Publication:** Once enabled, release pull requests auto-squash after required checks pass. GitHub
  Releases attach firmware binary assets only: the `.bin` image, the install ZIP, and `SHA256SUMS.txt`.

### Dependency Updates

Renovate covers `ui/` (Bun) and GitHub Actions only. ESP-IDF and managed component pins remain manual.

- **Routine updates:** Renovate groups compatible minor and patch updates on Monday (UTC) after a
  7-day minimum release age and auto-squashes them after required checks pass.
- **Major updates:** Normal major updates require Dependency Dashboard approval and manual merge.
- **Security alerts:** Vulnerability updates bypass grouping, schedule, dashboard approval, and
  minimum release age. Major updates always require manual merge.

## Documentation

| Firmware | Product Guide | API | Hardware Evidence |
| --- | --- | --- | --- |
| Light | [Status V1](products/status/README.md) | [Light](docs/API.md) | [V1 checks and backup](docs/hardware-status.md) |
| Light | [Jetpack v2](products/jetpack_v2/README.md) | [Light](docs/API.md) | [Updater and device readouts](docs/hardware-jetpack-v2.md) |
| Power | [PWR](products/pwr/README.md) | [Power](products/pwr/API.md) | [Meter, flash layout, and Touch link](docs/hardware-pwr.md) |
| Heater | [Breath](products/breath/README.md) | [Heater](products/breath/API.md) | [Stock firmware and DragonBreath](docs/hardware-breath.md) |

The API contracts cover HTTP, WebSocket, settings, and Home Assistant. The light API lists the
differences between Status and Jetpack. It does not apply to PWR or Breath. The power contract
also covers commands, the Touch link, and the web interface. The heater contract covers commands,
state, and stock `/ws` compatibility.

The [hardware index](docs/hardware.md) explains how to record, compare, and analyze evidence.
Each hardware file covers one device.

<details>
<summary>Repository layout and product scripts</summary>

| Path | Contents |
| --- | --- |
| [`components/pd_common/`](components/pd_common/) | Shared core, light extension, [C contract](components/pd_common/pd.h), `pd_printer.h`, and embedded web assets. |
| [`ui/`](ui/) | Preact and TypeScript web interface, API client, mock server, and build. |
| [`test/host/`](test/host/) | Host C tests for the core and each family. |
| [`test/tools/`](test/tools/) | Offline tests for shared and product scripts. |
| [`tools/`](tools/) | Build, install, update, restore, and product selection scripts. |
| [`docs/`](docs/) | Light behavior, API contract, and hardware evidence. |

Each `products/<slug>/` directory contains the app entry point with its `pd_product_t` descriptor,
the partition table, `sdkconfig.defaults`, install files, and stock firmware tools.
Its `CMakeLists.txt` sets the ESP-IDF project name, version, and `PD_FAMILY` (`light`, `power`, or `heater`)
before the ESP-IDF project include.

The shared core supplies the boot guard, network, settings store, web server, over-the-air updates,
and Home Assistant MQTT. The light extension supplies the light, printer, relay, DDP, and audio code.
The power and heater extensions are in `products/pwr/main/` and `products/breath/main/`.

[`tools/product.sh`](tools/product.sh) provides `product_list` and `product_load <slug>`.
A slug must match `^[a-z][a-z0-9_]*$`. Each product needs both `products/<slug>/CMakeLists.txt`
and `products/<slug>/product.conf`. The latter is data, not shell code, and requires exactly one
`DEFAULT_HOST` line. The stable product list omits directories without this metadata.
Missing, duplicate, or unsafe metadata stops product selection before external work.
`product_load` sets `PRODUCT`, `PDIR`, `PROJECT`, `VERSION`, and `DEFAULT_HOST`.

The root stock scripts call only `products/<slug>/tools/install-from-stock.sh` and
`products/<slug>/tools/restore-stock.sh`, respectively. If the product script is missing,
the wrapper stops before it contacts the device.

</details>

## Tests

Run the host C suites and offline script tests from the repository root:

```bash
bash test/run.sh
```

<details>
<summary>Individual test commands and coverage</summary>

```bash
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

The tool tests cover the product helper and the root, V1, Jetpack v2, PWR, and Breath scripts.
Stubs replace Docker, network tools, and device calls.

The power suites run on the host only. They do not verify the HLW8110 driver, the relay or USB1
output, the energy counter mode, or protection timing on a load.

The Breath suites and tool tests run on the host only. They do not verify the SSR active level, the heater or blower
output, thermistor accuracy, interrupt latency, or the retained bootloader.

</details>

### Web Interface Mock

```bash
python3 ui/devserver.py                # Status V1
python3 ui/devserver.py --product pwr  # PWR
```

The mock accepts the `ddp` source with its mode rule and reports `light.stream`.
The firmware image does not include the mock server.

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
|cJSON in `test/host/vendor/cjson/` and jsmn in `test/host/printer/vendor/` (host tests only)|MIT|
|`json_parser` copy in `test/host/printer/vendor/` (host tests only)|Apache-2.0|
|Preact and `@preact/signals`, inlined in the web UI|MIT|

This project is not affiliated with BIGTREETECH. Product names are trademarks of their owners.

[Back to top](#panda-custom-firmware)
