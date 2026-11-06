# Repository Guidelines

## Project Overview

This repository holds community replacement firmware for BIGTREETECH Panda devices. The supported product
today is `status`, the Panda Status V1 light bar: ESP32-C3-MINI-1, 4 MB flash, and 25 LEDs. It displays
Bambu Lab printer status, supports Home Assistant over MQTT, and serves an embedded web UI.

Panda Jetpack v2 (`jetpack_v2`) runs the same shared light firmware. It has a 12-pixel ring and a
separate 4-pixel logo light. It shows printer status, works with Home Assistant over MQTT, and keeps
network and device settings. It has no audio. The fan speed uses a local PWM input. Version 0.2.0 is
buildable but not yet installed on a device. The device has no USB access.

Panda PWR (`pwr`) is an experimental, buildable power target on an ESP32-C2. It is not supported
hardware, and the built firmware has not run on a PWR. It uses the shared core, a relay and USB1
output, an HLW8110 meter, and protection. It has an API, a Home Assistant interface, and a Panda Touch
ESP-NOW link with an ESP32-S3 bench result only. Phase 5 serves the shared web UI with a Power page and a PWR setup wizard, and the
firmware has a status LED driver and a GPIO10 button (both unverified on hardware). `products/pwr/DESIGN.md` holds the design and phase status, and
`products/pwr/API.md` is its wire contract. `products/pwr/README.md` keeps the recorded stock
firmware and Panda Touch research.

Panda Breath is a candidate future product. It is not a supported target, and it has no build target
or install path here. The Panda Breath comparison in `docs/hardware.md` is external context, not
support.

Keep this hobby project simple. Do not add authentication, signing, or encryption. The one exception
is the fixed vendor-key ESP-NOW CCMP that the Panda Touch link of PWR requires.

## Architecture & Data Flow

- `products/<slug>/main/` supplies a constant `pd_product_t` hardware descriptor and calls `pd_start()`.
  The supported `status` product uses `products/status/main/app_main.c`, and the experimental power
  product uses `products/pwr/main/app_main.c`.
- `components/pd_common/pd_app.c` owns shared startup and routes settings-change masks to the affected modules.
- `components/pd_common/pd.h` defines cross-module contracts. Use its public functions rather than another module's private state.
- The light firmware in `components/pd_common/` is shared source for `status` and `jetpack_v2`. It does
  not define the behavior of PWR or another candidate product. Do not extend the lighting API or settings
  to PWR or any other candidate.
- PWR uses the shared core (boot guard, network, settings store, web, OTA, HA MQTT) with its own power
  API and settings, as `products/pwr/DESIGN.md` describes. The core selects one product family at
  build time: light or power.
- Each product `CMakeLists.txt` sets the CMake variable `PD_FAMILY` to `light` or `power` before the
  ESP-IDF project include. The `pd_common` component exports exactly one of `PD_FAMILY_LIGHT=1` or
  `PD_FAMILY_POWER=1` and builds the light sources only for the light family. A descriptor whose
  `family` does not match the build family is refused at startup. The selection is build-time only:
  there is no runtime dispatch, registry, or callback table.
- Core modules call the light code only through the `pd_ext_*` functions in `pd_ext.h`. The light
  extension implements them in `pd_light_ext.c`, `pd_light_settings.c`, `pd_light_web.c`, and
  `pd_light_ha.c`. Light types and APIs are in `pd_light.h`. Printer enums, structures, name tables,
  discovery results, and the printer settings type are in `pd_printer.h`, which a light build includes
  from `pd.h` and a power build does not build. Settings keep the light section in
  `pd_settings_t.light`, and the printer section in `pd_settings_t.printer`; a power build keeps
  `pd_settings_t.pwr` instead and has neither of those members. Core modules call no printer module
  directly. Do not add new direct light or printer calls to core modules.
- Bambu MQTT, Home Assistant input, and UDP relay snapshots feed `pd_printer.c`, which owns source selection and stale-state handling.
- `pd_light.c` converts the printer snapshot and settings into LED frames at 30 fps. `pd_fx.c` contains the effect logic.
- `pd_web.c` exposes REST, WebSocket state, and OTA. The UI loads settings/state over HTTP, then follows WebSocket updates with polling fallback.
- Settings updates follow `POST /api/settings` → validation and NVS save → `pd_settings_changed()` → subsystem reconfiguration.
- `pd_settings.c` owns settings in NVS namespace `psfw`, key `cfg`. Stored JSON is a sparse patch over defaults.
- FreeRTOS tasks own subsystem work. Shared state uses mutex-protected copy getters, task notifications, and an atomic state version.
- The UI uses Preact, TypeScript, and module-level `@preact/signals`. Device settings stay on the device. Browser preferences use localStorage.
- Pure logic stays separate from ESP-IDF I/O, as in the effect engine, Bambu parser, relay codec, and boot-guard rules.

## Key Directories

| Path | Purpose |
|---|---|
| `components/pd_common/` | Shared core for both families, the light extension, module contracts, `pd_printer.h`, and the shared embedded UI asset. |
| `products/status/` | Supported V1 product: entrypoint, ESP-IDF project, partitions, config, install, and stock tools. |
| `products/jetpack_v2/` | Jetpack v2 light firmware entrypoint, measured stock partitions, config, install, and stock tools. |
| `products/pwr/` | Experimental ESP32-C2 power target: entrypoint, power API, settings, meter and protection code, install notes, and recorded stock research. |
| `ui/src/` | Preact screens, shared components, API client, signals, and translations. |
| `test/host/` | Host C tests, ESP-IDF/FreeRTOS stubs, and parser fixtures. |
| `test/tools/` | Offline product-helper and script tests with external-command stubs. |
| `tools/` | Root product-aware build, OTA, stock-install, and stock-restore scripts. |
| `docs/` | Shared light behavior, wire contract, and V1 hardware evidence. |

`build/`, `dist/`, `ui/dist/`, and `components/pd_common/www/index.html.gz` are generated outputs. Do not edit them as source.

## Development Commands

Run commands from the repository root unless shown otherwise.

```bash
./tools/build.sh status                 # UI, firmware, size check, install ZIP
./tools/build.sh status fullclean       # Clean firmware build
./tools/build.sh pwr                    # Experimental ESP32-C2 power build; embeds the shared UI
for t in test/host/*/run.sh; do bash "$t"; done
bash test/tools/run.sh                  # Product metadata and script tests with offline stubs
(cd ui && bun install --frozen-lockfile)
(cd ui && bun run build)                # TypeScript check, Vite bundle, gzip pack
python3 ui/devserver.py                 # Mock device at 127.0.0.1:8080
python3 ui/devserver.py --product pwr   # Power-family mock (--setup, --pwr-scenario, --pwr-safe-mode)
python3 -m unittest discover -s ui -p 'test_devserver.py'   # Mock tests
(cd ui && bun test src/lib)             # UI unit tests (capabilities, power helpers)
(cd ui && bun run dev)                  # Vite UI; proxies API/WS to the mock
```

Build firmware only with `./tools/build.sh <product>`. Never use `idf.py flash`: it writes the bootloader and partition table.
The `pwr` build is experimental. A successful build is not a hardware result, and it does not approve
a device write. PWR has no device approval in this repository until the owner gives it separately.
There is no configured lint script or package test script. `bun run build` includes `tsc --noEmit`, and `bun test src/lib` runs the UI unit tests.
The mock serves the built page, so build the UI before testing that page.

Device writes require user authorization. After an authorized build, use the network update by default:

```bash
./tools/ota.sh status [host]                  # Network update; host defaults to the product config
./tools/install-from-stock.sh status <host>   # First install from stock V2.0.0
./tools/restore-stock.sh status [host]        # Stock restore; open firmware >= 0.2.4
```

`ota.sh` sends `dist/<product>/<project>.bin` to `POST /ota` after `./tools/build.sh <product>`.
It refuses another project and checks `/api/info` for the uploaded version and build time.
It makes up to 30 checks at 3 s intervals, plus request time.

`install-from-stock.sh` requires a product and a host. `ota.sh` and `restore-stock.sh` use the default host
from the selected `product.conf` when the host argument is absent. For `status`, that host is
`pandastatus.local`; for `pwr`, it is `pandapwr.local`. Do not assume a global default from another product.
The PWR install procedure is in `products/pwr/install/INSTALL.md`.

### Product Metadata

- A product is a directory under `products/`. Its slug matches `^[a-z][a-z0-9_]*$`.
- A resolvable product has `products/<slug>/CMakeLists.txt` and `products/<slug>/product.conf`.
  A directory without both files is not a build target.
- To build, a product also needs `partitions.csv` with an `app0` row and an `install/` directory.
  `build.sh` rejects a product without them.
- `tools/product.sh` is the product resolver. It exposes `product_list` and `product_load <slug>`.
  `product_load` sets `PRODUCT`, `PDIR`, `PROJECT`, `VERSION`, and `DEFAULT_HOST`.
- Treat `product.conf` as data. Never source it as shell. It needs exactly one `DEFAULT_HOST` line.
  Missing, duplicate, or unsafe metadata rejects the product before any external work.
- `product_list` is stable and lists only resolvable targets.
- `products/<slug>/CMakeLists.txt` is the only identity and version source. Keep `project(...)` and
  `set(PROJECT_VER "...")` in the forms that the product helper and build script parse.
- Do not copy the project name or version into `product.conf` or a script.
- The product owns its entrypoint, partitions, `sdkconfig.defaults`, install files, and stock tools under
  `products/<slug>/`. The shared core and the light extension stay in `components/pd_common/`. PWR code
  stays in `products/pwr/main/`.
- `products/pwr/` is the first power-family product. Its `CMakeLists.txt` sets `PD_FAMILY power`, its
  descriptor uses family `PD_FAMILY_ID_POWER`, and all power extension sources and headers live in
  `products/pwr/main/`. Every light product sets `PD_FAMILY light` explicitly. Do not rely on a default.
- Root stock wrappers dispatch only to `products/<slug>/tools/install-from-stock.sh` and
  `products/<slug>/tools/restore-stock.sh`. They refuse an absent implementation before networking.
- Do not add a speculative capability system, placeholder firmware, or generic driver abstraction.
  The two implemented product families, light and power, are the only allowed family selection.
  Documentation-only product directories are allowed. Add build metadata only for an implemented target.

## Code Conventions & Common Patterns

- Match the surrounding formatting. C APIs use `pd_<module>_<verb>`, file statics use `s_`, constants use `k_`, and macros use `PD_*`.
- UI components and types use PascalCase. Helpers use camelCase. Wire names use lowercase snake_case.
- Comment every added or changed firmware or UI declaration, including local variables. Test files are exempt.
- Start each declaration comment with a one-line summary sentence that ends with a period.
- Keep state with its owning module. Use existing copy getters and notifications instead of shared mutable globals.
- Release state locks before cross-module callbacks. Settings callbacks run after the settings locks are released.
- Use ESP-IDF error results and logging. Startup logs module failures without aborting all firmware.
- HTTP failures use `{ok:false,error}` with an appropriate status. UI requests use async/await, request deadlines, and user-visible failure feedback.
- Reuse the API client and live-update layer in `ui/src/api/`. Keep settings-save sequencing in the existing UI helpers.
- Follow `.interface-design/system.md` for UI tokens, components, and copy. Its visual reference is `ui/style.css`.
- Keep the shared light firmware, UI types, and mock consistent with `docs/API.md`. Keep the power parts
  consistent with `products/pwr/API.md`.
- When shared light behavior or its wire contract changes, update `docs/API.md` and `docs/DESIGN.md`.
- Keep `docs/API.md` and `docs/DESIGN.md` scoped to the shared light firmware for `status` and `jetpack_v2`.
  The PWR power contract goes in `products/pwr/API.md`.
  Keep `docs/hardware.md` scoped to V1. Do not claim that PWR or another candidate product shares the
  lighting API.
- Do not copy code from DragonBreath, dragon-core, or PandaStatusOS. Use their patterns only.
- Do not apply P2, Panda Breath, or `jetpack_v2` hardware values to V1 without V1 evidence.

## Important Files

| Path | Role |
|---|---|
| `README.md` | Multi-product entry point, build commands, and document map. |
| `products/status/README.md` | V1 onboarding, build, install, layout, and recorded checks. |
| `products/jetpack_v2/README.md` | Light firmware, product facts, HTTP routes, and recorded device evidence. |
| `products/pwr/README.md` | PWR experimental status, source map, build and install entry, and recorded stock research. |
| `products/pwr/API.md` | Normative power HTTP, WebSocket, settings, command, Touch link, web UI, and Home Assistant contract. |
| `products/pwr/DESIGN.md` | PWR design, phase status, safety rules, and open gaps. |
| `products/pwr/install/INSTALL.md` | PWR first install, update, and stock restore procedure. |
| `docs/DESIGN.md` | Shared light behavior, product differences, design decisions, and recovery limits. |
| `docs/API.md` | Shared light HTTP, WebSocket, settings JSON, and Home Assistant contract. |
| `docs/hardware.md` | V1 hardware facts, stock firmware analysis, and evidence limits. |
| `components/pd_common/pd.h` | Public C module contract and shared types. |
| `components/pd_common/pd_printer.h` | Light-only printer enums, settings, snapshot, and name/API declarations. |
| `components/pd_common/pd_state.c` | Event log, state version, activity, and restart helper. |
| `components/pd_common/pd_printer_names.c` | Printer wire-name tables and stage texts. Light extension source. |
| `components/pd_common/pd_settings.c` | Settings defaults, validation, migration, and NVS persistence. |
| `components/pd_common/pd_bootguard*.c` | Crash-loop rules and ESP-IDF recovery integration. |
| `products/<slug>/CMakeLists.txt` | Product identity and the only firmware version, `PROJECT_VER`. |
| `products/status/product.conf` | Product default host. Data, not shell. |
| `products/status/sdkconfig.defaults` | ESP32-C3 and ESP-IDF build settings. |
| `products/status/partitions.csv` | Stock-layout copy for build-time size checks, not flashing. |
| `products/status/install/FLASHING.md` | USB install, stock return, and recovery procedures. |
| `products/pwr/main/pwr_touch.c` | Panda Touch ESP-NOW adapter: vendor keys, peers, receive and send, `touch_peer` record. The only file with the key bytes. |
| `products/pwr/main/pwr_touch_logic.c` | Pure Touch link logic: codecs, admission, state machine, bind timeline. |
| `products/pwr/main/pwr_ext.c` | Power startup stages, settings routing, OTA gate, and short-press hook. |
| `products/pwr/main/pwr_web.c` | Power state JSON, `/api/info` family flags, and API commands. |
| `products/pwr/main/pwr_ha.c` | Power Home Assistant discovery, state, and command topics. |
| `products/pwr/main/pwr_control.c` | Power owner task: relay, USB1, follow, countdown, meter poll, persistence, protection. |
| `ui/src/main.tsx`, `ui/src/store.ts` | UI startup and shared signal state. |
| `ui/devserver.py` | In-memory mock of the device API and WebSocket. |

## Runtime/Tooling Preferences

- Use the official Docker image `espressif/idf:v5.5.5` through the build script.
- Use Bun and the committed `ui/bun.lock` for UI dependencies. The build uses `bun install --frozen-lockfile`.
- Host tools include Bash, Python 3, GCC, Docker, and GNU command-line utilities used by `tools/build.sh`.
- Increase `PROJECT_VER` in `products/<slug>/CMakeLists.txt` for each build that goes on a device.
- Keep the `project(...)` and `set(PROJECT_VER "...")` forms compatible with the build script's parsers.
- The `status` app must fit its V1 1984 KiB slot. A product uses the slot size in its own partition table.
  The UI gzip is one bundle for both families, and `ui/pack.cjs` fails the build above 96 KiB (98,304 bytes).

### Device Safety and Access (V1 / status)

These offsets, sizes, and procedures apply to `products/status` only. Do not apply them to `jetpack_v2`
or to any other product without new evidence.

- Never write or erase stock `app_nvs` records, the bootloader, or the partition table. Never erase NVS for automatic recovery.
- The V1 Wi-Fi driver does not use NVS. Preserve the stock records alongside this firmware's `psfw` settings.
- A V1 USB install writes `app0` at `0x10000` and blank otadata at `0xc000`. Stock V2.0.0 stays in `app1`.
- A USB update writes only `app0`: `write-flash 0x10000 panda_status_open.bin`.
- Use that USB update only when open firmware already boots from `app0`. Settings and boot selection stay unchanged.
- Before any USB write, read otadata with `read-flash 0xc000 0x2000`.
- Its two entries occupy separate 4 KiB sectors, with sequences at offsets `0x0` and `0x1000`.
- If the second sector holds sequence 2 (`stock_otadata.bin`), stock `app1` boots. Use a USB install with blank otadata instead.
- OTA writes the inactive slot. The first self-update from `app0` overwrites stock in `app1`.
- Stock bootloader rollback is off. The firmware boot guard cannot recover every boot failure. A failed boot can require USB recovery.
- Use USB only when the user asks for direct device access. These remote-host steps apply to the owner's V1 unit.
- Reach the remote USB host with `ssh office-mac-mini`.
- Confirm the port by listing `/dev/cu.wchusbserial*` on that host.
- The PWR has used the same port name, `/dev/cu.wchusbserial11320`. Run `esptool chip-id` before any
  write. ESP32-C3 is V1. ESP32-C2 is PWR. Do not apply V1 offsets to PWR.
- Run esptool there with `$HOME/.local/bin/uvx esptool --port /dev/cu.wchusbserial11320 <command>` using the confirmed port.
- Use one non-interactive command: `ssh office-mac-mini '<command>'`. A bare SSH session is cancelled.
- Copy images to that host first, for example: `scp dist/status/panda_status_open.bin office-mac-mini:/tmp/`.
- Apply all write restrictions to remote USB access too.
- Do not commit flash dumps. They contain Wi-Fi and printer credentials.
- The only exception is `firmware/panda-status-factory-reset.bin`, with stale printer data blanked.
- Before committing a new dump, check that it contains no Wi-Fi or printer details.
- Factory reset marks old NVS records erased but leaves their data in flash.

### Device Safety and Access (PWR)

These facts apply to the owner's Panda PWR only. Evidence: `products/pwr/README.md` and
`products/pwr/DESIGN.md` section 13.

- Run `esptool chip-id` before any other command. PWR is ESP32-C2. V1 is ESP32-C3. Do not apply V1
  offsets to PWR.
- Layout: NVS `0x9000` size `0x5000`, otadata `0xe000` size `0x2000`, `app0` `0x10000` and `app1`
  `0x150000`, each `0x140000`. An app image must fit `0x140000` bytes.
- Stock bootloader: ESP-IDF v5.1.1, no secure boot, no flash encryption, no rollback. Never write the
  bootloader or the partition table.
- Never erase NVS. It holds the stock namespaces `nvs` and `phy`.
- The no-USB install path is a raw POST of the image to stock `/setotadata`. It writes the inactive
  slot and sets it as boot; a power cycle starts it.
- PWR switches mains. Do not switch the relay with a load connected unless the user asks.
- Keep every load disconnected until gap G2 passes. G2 checks that the relay stays open through
  power-on, EN reset, software reset, watchdog reset, the boot ROM, and early app startup. No such
  measurement exists yet. Until it does, run the PWR with no mains load.
- The experimental firmware has no hardware validation. A successful build, host test, or offline
  script test is not evidence that the device boots or that an output is safe.
- Do not commit PWR flash dumps. NVS holds Wi-Fi details and Panda Touch bind records.

## Testing & QA

- Run all host tests after each change: `for t in test/host/*/run.sh; do bash "$t"; done`.
- Run the offline tool tests after a change to product metadata or a script: `bash test/tools/run.sh`.
- Host tests use standalone C programs with `CHECK` assertions, local stubs, and nonzero exit status on failure.
- The tool tests use temporary repository fixtures and stubs for Docker, network tools, and device calls.
- The current suites cover light effects, audio DSP, printer parsing/state, relay logic, settings/NVS,
  OTA image checks, and boot-guard rules.
- The mock tests (`ui/test_devserver.py`) cover the power mock: settings rules, command statuses, countdown, Touch fixtures, setup and hotspot rules, and the route table. They test semantics, not hardware.
- The power suites cover the power settings codec, the control state machine and command deadlines,
  relay persistence, energy wrap and mode gates, meter conversion, and every protection check.
- The tool tests cover product metadata, the root scripts, the V1 stock scripts, and the PWR
  install and restore scripts with offline stubs.
- Runners use GCC warnings and, where configured, AddressSanitizer and UndefinedBehaviorSanitizer. Settings tests require sanitizer support.
- The OTA suite tests synthetic images and checks the real image when `build/status/panda_status_open.bin` exists.
- Test UI flows in a browser with `python3 ui/devserver.py`. Keep its mock behavior aligned with `docs/API.md`.
- The mock supports setup and failure scenarios, including `wrongpass`, `hangpass`, access code `00000000`, and broker host `bad`.
- `--product pwr` keeps the power mock aligned with `products/pwr/API.md`. It has fixtures (`--pwr-scenario`) and a safe-mode recovery fixture; they are not API routes.
- No numeric coverage threshold is configured. Protect observable behavior and state transitions rather than implementation details.
- Host tests and the mock do not verify target drivers, physical LEDs, printer connectivity, or Home Assistant integration on hardware.
- The power host suites do not verify the HLW8110 driver on hardware, the relay or USB1 output, the
  energy counter mode, or protection timing on a real load.
- The tool tests cover the `jetpack_v2` scripts offline. No `jetpack_v2` hardware check exists.
  Do not report `status` hardware checks as evidence for `jetpack_v2`.
