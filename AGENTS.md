# Repository Guidelines

## Project Overview

Community replacement firmware for BIGTREETECH Panda devices, built on ESP-IDF (C). One shared core serves three device families:

| Product slug | Family | Chip | Notes |
| --- | --- | --- | --- |
| `status` | `light` | ESP32-C3 | Panda Status V1 light bar. |
| `jetpack_v2` | `light` | ESP32-C3 | 12-pixel ring and a 4-pixel logo light. No audio. |
| `pwr` | `power` | ESP32-C2 | AC relay, USB output, HLW8110 meter. Open hardware gaps are in `docs/hardware-pwr.md` section "Open gaps". |
| `breath` | `heater` | ESP32-C3 | Chamber heater and filter: Auto, On, and Dry modes, Bambu printer link, Home Assistant, stock `/ws` compatibility. |

The product status text lives in the `README.md` product table; the rows above state only the family, chip, and hardware facts.

Light products show Bambu Lab printer status or WLED DDP colors. All products serve a web UI. Light, power, and heater use the shared Home Assistant MQTT interface; the heater product publishes its own entity set. A product directory or a mention in docs is **not** a support claim. Keep that wording in docs.

## Architecture & Data Flow

- **Product descriptor.** `products/<slug>/main/app_main.c` defines one `static const pd_product_t` and calls `pd_start(&k_product)`. `pd_start` refuses a descriptor whose family differs from the build family (`pd.h`, `pd_app.c`).
- **Boot order** (`pd_app.c`): NVS init (never erased), netif, event loop, `pd_state_init`, `pd_settings_init`, `PD_EXT_START_EARLY`, net, `PD_EXT_START_NETWORK_READY`, HA, web, `PD_EXT_START_LATE`, `pd_bootguard_arm`. Boot guard safe mode starts only net, `PD_EXT_START_SAFE`, and the safe web server.
- **Family extension.** The core calls the plain functions in `components/pd_common/pd_ext.h` (`pd_ext_start`, `pd_ext_apply*`, `pd_ext_settings_*`, `pd_ext_state_*`, `pd_ext_command`, `pd_ext_ha_*`, `pd_ext_ota`). Hooks that serve one family are declared only for that family, and each family registers its own routes through `pd_ext_web_routes()`. The light implementation is in `pd_common` (`pd_light_ext.c`, `pd_light_web.c`, `pd_light_ha.c`). The power implementation is in `products/pwr/main/pwr_ext.c`. The heater implementation is in `products/breath/main/breath_ext.c`, and the heater build registers the history and fault routes in the core. The power and heater product code is linked with `WHOLE_ARCHIVE` so the linker keeps the hook objects.
- **Heater read source.** Every heater surface reads configuration only from the settings record (`pd_settings_get`) and runtime values only from the owner snapshot (`breath_control_snapshot`). A derived value, such as the stock `printer_bind` or the Dry preset hours, has one pure function in `breath_printer.c` or `breath_policy.c`, and every surface calls it. The web state, stock `/ws`, and Home Assistant documents receive the same settings and snapshot that the core captured for that document.
- **Heater write path.** Every inbound change from `POST /api/command`, stock `/ws`, and Home Assistant parses into one `breath_change_t` (`breath_change.c`) and goes through `breath_control_change()`. It validates the whole change and sends it as one `BREATH_CMD_CHANGE` request to the owner task. The owner checks every runtime action on a copy of its state (`breath_owner_batch_check`), commits settings in RAM through `pd_settings_apply_json`, then commits the state copy; a refusal at any step applies nothing. The caller then saves settings to flash. `filter_reset` is accepted only alone. The panel buttons already go through the owner state machine.
- **Printer to LEDs:** `pd_bambu.c` (MQTT over TLS, port 8883) → `pd_printer_bambu_feed` merges into the snapshot (`pd_printer.c`) → the `ps_light` task at 30 fps calls `pd_printer_get` → `choose_plan` → `pd_fx` renders → WS2812 write (`pd_light.c`).
- **DDP to LEDs:** the `pd_ddp.c` UDP task (port 4048) parses with `pd_ddp_parse.c` and publishes one committed frame. `choose_plan` returns `PLAN_STREAM` while the frame is fresh. The timeout is `PD_DDP_TIMEOUT_US`, 2.5 s.
- **Writes:**
  - `POST /api/settings` → `pd_settings_apply_json(..., persist=true)`.
  - `POST /api/command` → `pd_ext_command`. On power, this calls `pwr_control_command`. On heater, this parses to `breath_change_t` and calls `breath_control_change` with persist true.
  - HA commands apply with `persist=false`, then `pd_ha_defer_flush`. The HA task flushes about 2 s later. Stock `/ws` settings frames use the same `breath_control_change` path with persist true.
- **Settings fan-out:** settings are one JSON record in NVS namespace `"psfw"`, key `"cfg"` (`pd_settings.c`). The code validates the whole patch, writes the record, and bumps the version. Then `pd_settings_changed` routes the change to `pd_net_apply`, `pd_ext_apply_printer`, `pd_ha_apply`, `pd_ext_apply`, and `pd_state_touch`.
- **UI and HA push:** modules call `pd_state_touch()`. The WebSocket and the HA publisher compare `pd_state_version` and send again.
- **Power owner:** `pwr_control.c` (`pwr_ctl` task) is the single writer of the relay and USB GPIOs. Other code sends it requests through its queues.

## Key Directories

| Path | Purpose |
| --- | --- |
| `components/pd_common/` | Shared core (boot guard, net, settings, web, OTA, HA MQTT, state, diag) and the light extension (light, fx, printer/Bambu, SSDP, relay, DDP, audio, fan, button). |
| `products/<slug>/` | One product: `main/app_main.c`, `CMakeLists.txt`, `product.conf`, `partitions.csv`, `sdkconfig.defaults`, `install/`, `tools/`. |
| `products/pwr/main/` | Power extension: `pwr_control`, `pwr_meter`, `pwr_protect`, `pwr_persist`, `pwr_touch` (ESP-NOW Panda Touch link), `pwr_indicator`, `pwr_web`, `pwr_ha`. |
| `products/breath/main/` | Heater extension: `breath_web`, `breath_ha`, `breath_change`, `breath_control`, `breath_outputs`, `breath_inputs`, `breath_printer`, and the pure `breath_control_logic`, `breath_policy`, `breath_sensor_logic`, `breath_safety`, `breath_thermostat`, and `breath_native_json` units. |
| `ui/` | Preact + TypeScript web UI (`src/api`, `src/screens`, `src/parts`, `src/lib`, `src/i18n` with `en`/`zh`), mock device server `devserver.py`. |
| `test/host/<suite>/` | Host C tests. Each suite has its own `run.sh`, stubs, and vendored deps. |
| `test/tools/` | Offline tests for `tools/` and product scripts, using stubbed binaries. |
| `tools/` | Product-aware build, OTA, install, and restore scripts. `product.sh` is the product resolver. |
| `docs/` | `API.md` (light-family wire contract), `hardware.md` (shared hardware evidence rules and device index), `hardware-<device>.md` (hardware evidence for one device: `status`, `jetpack-v2`, `pwr`, `breath`). |
| `.interface-design/system.md` | UI design system. `ui/style.css` holds the tokens and wins on conflict. |

Generated and ignored: `build/`, `dist/`, `ui/dist/`, `ui/node_modules/`, `products/*/managed_components/`, `products/*/sdkconfig`, `products/*/dependencies.lock`, `components/pd_common/www/*/index.html.gz`.

## Development Commands

Run from the repository root. `<product>` is `status`, `jetpack_v2`, `pwr`, or `breath`.

```bash
./tools/build.sh <product> [fullclean]      # bun UI build, then idf.py in docker espressif/idf:v5.5.5
./tools/ota.sh <product> [host]             # POST /ota; host defaults to DEFAULT_HOST in product.conf
./tools/install-from-stock.sh <product> <host>   # host is required; dispatches to products/<p>/tools/
./tools/restore-stock.sh <product> [host]

cd ui && bun install --frozen-lockfile && bun run build   # tsc --noEmit + three vite builds (light, power, heater) → www/<family>/index.html.gz
cd ui && bun run dev                                    # Vite proxies /api, /ota, /ws to :8080
python3 ui/devserver.py [--product status|jetpack|pwr|breath]  # in-memory mock device on :8080
```

- Build output: `dist/<product>/<project>.bin`, `SHA256SUMS.txt`, and `<project>-<version>.zip`. The build fails when the image is larger than the `app0` row in `partitions.csv`.
- `build.sh` deletes `products/<p>/sdkconfig`. Change `sdkconfig.defaults` only.
- **Do not use `idf.py flash`.** It writes the bootloader and the partition table. Installs never write the partition table, the bootloader, or stock NVS.
- Flashing, OTA, and install scripts write to a real device. Run them only when the user asks.

## Code Conventions & Common Patterns

- **Split pure logic from ESP glue.** Host-testable units use only standard C headers: `*_parse.c`, `*_logic.c`, `*_codec.c`, `*_policy.c`, `*_dsp.c`, `pd_ota_check.c`, `pd_bootguard.c`, `pd_fx.c`, `pwr_protect.c`, `pwr_persist.c`. Task, driver, `*_ext.c`, `*_web.c`, and `*_ha.c` files hold ESP-IDF code. Put new decision logic in a pure file and test it on the host.
- **Naming.** Use the `pd_` prefix in shared code, `pwr_` in power product code, and `breath_` in heater product code. Name task-private cross-file headers `*_internal.h` (`pd_ha_internal.h`, `pd_web_internal.h`). Log tags are `static const char *TAG = "ps_<module>"` in the core (`ps_light`, `ps_ha`) and `"pwr_<module>"` in power code.
- **Family switches.** `PD_FAMILY` (`light`, `power`, or `heater`) is set in the product `CMakeLists.txt` before the IDF include. It defines `PD_FAMILY_LIGHT=1`, `PD_FAMILY_POWER=1`, or `PD_FAMILY_HEATER=1` and selects the source list in `components/pd_common/CMakeLists.txt`.
- **Concurrency.** Each owning module has one task and one mutex. Its state is `static` and private to the module. Never hold a lock while you call another module. Settings use two locks: `s_wr` serializes validate and write, and `s_lock` guards the in-memory copy.
- **Memory.** Stack sizes are named constants with a reason. Example: the `ps_ha` stack is 8192 on light and 7168 on power. Put large buffers in `static` storage, not on task stacks. The HTTP task stack is 6144 bytes, so `CJSON_NESTING_LIMIT=16`. On ESP32-C2, newlib nano format is off. Do not add `%lld` without a check.
- **Errors.** Return `esp_err_t`. Log with `ESP_LOGE/W(TAG, "...: %s", esp_err_to_name(err))` and continue. `check_start()` in `pd_app.c` keeps one failed module from stopping the boot. API errors are plain text in `pd_ext_command_result_t.error[96]`.
- **License headers.** Each first-party source file (`.c`, `.h`, `.css`, `.cjs`, `.ts`, `.tsx`, `.sh`, `.py`, `CMakeLists.txt`) starts with `SPDX-FileCopyrightText` and `SPDX-License-Identifier: GPL-3.0-or-later` lines, after the shebang if one exists. Vendored code keeps its own license.
- **Comments.** After the license header, each file has a block comment that names its purpose, owner, and contract. Every file-scope variable has a doc comment. Locals use trailing `/**< ... */` comments.
- **UI.** Use strict TypeScript and Preact JSX. Each family has its own single inlined bundle, gzipped by `ui/pack.cjs` with a **96 KiB limit per bundle**. The build mode selects the family and drops the screens of the other families. Put all UI copy in `ui/src/i18n/en.ts` and `zh.ts`. Follow `.interface-design/system.md`.
- No linter or formatter config exists (no ESLint, Prettier, or clang-format). Match the style of the surrounding code.

## Important Files

- `components/pd_common/pd.h`, `pd_ext.h`, `pd_printer.h`, `pd_light.h`: core, extension, and light contracts.
- `components/pd_common/pd_app.c`: boot sequence and the settings fan-out.
- `components/pd_common/pd_web.c`: routes, WebSocket, OTA upload, and gzip serving of the embedded UI.
- `components/pd_common/CMakeLists.txt`, `idf_component.yml`: family source lists and pinned managed components (`mdns`, `led_strip`, `json_parser`, `esp_codec_dev`; the last three are excluded on esp32c2).
- `products/<slug>/CMakeLists.txt`: `PROJECT_VER` is the **only** version source. Do not copy the version into another file.
- `products/<slug>/product.conf`: data, not shell. It has exactly one `DEFAULT_HOST` line.
- `tools/product.sh`: `product_list`, and `product_load <slug>`, which sets `PRODUCT`, `PDIR`, `PROJECT`, `VERSION`, and `DEFAULT_HOST`. A slug must match `^[a-z][a-z0-9_]*$`.
- `docs/API.md` (light-family wire contract) and `products/pwr/API.md` (normative power contract): update them when you change routes or payloads, and also update `ui/devserver.py`.
- `docs/hardware-pwr.md` "Open gaps": the open PWR hardware gaps (for example G2, mains load) and their evidence labels.

## Runtime/Tooling Preferences

- Firmware: ESP-IDF v5.5.5 through Docker (`espressif/idf:v5.5.5`). The component floor is `idf >=5.5.0`. `IDF_PATH` comes from the container.
- UI: **bun** only (`ui/bun.lock`). Do not use npm or yarn.
- Scripts: bash, curl, and python3 (stdlib only). Use esptool v5 for the documented USB paths.
- Hardware evidence: label claims as observed, decoded, or inferred, with source, date, and method (`docs/hardware.md` rules). Record hardware evidence only in `docs/hardware-<device>.md`, not in product READMEs. Never commit flash dumps, because they hold Wi-Fi and printer credentials (`*backup*.bin` and `nvs*.bin` are ignored).

## Testing & QA

```bash
bash test/run.sh                     # every host suite plus the tool tests
bash test/host/<suite>/run.sh        # audio bootguard breath_* ddp fan fx ha_owed heater_settings light light_docs light_ha ota printer relay settings pwr_*
bash test/tools/run.sh               # offline script tests; prints "passed: N, failed: M"
cd ui && bun test src/lib && bunx tsc --noEmit
```

- Host suites share the compiler flags in `test/host/common/cc.sh` (`gcc -Wall -Wextra` and ASan/UBSan) and the vendored cJSON in `test/host/vendor/cjson`. Stub headers in `test/host/<suite>/stubs/` replace ESP-IDF, with byte-identical copies shared from `test/host/common/stubs/`. Some tests `#include` the module `.c` file to reach `static` items.
- Host suites share the `CHECK`, `CHECK_NEAR`, `RUN`, and `REPORT` macros in `test/host/common/test.h` (still included as `pwr_test.h` by the `pwr_*` suites).
- On pull requests, `.github/workflows/ci.yml` runs the host, tool, and UI tests and builds all four firmware packages. The README `## Tests` list is the suite registry. To add a suite, copy a neighbor's `run.sh`, source `test/host/common/cc.sh` from it, then add the suite to that list.
- Every test file header states the contract, the defect that makes it fail, and why no stronger test covers it.
- No coverage target exists. Run the suites that cover the code you change. For UI or API changes, run the UI unit tests and `bun run build` (size gate).
- Hardware behavior cannot be checked here. Do not claim device verification from host tests.

## Copy

These rules apply to all user-facing text: labels, hints, descriptions, status messages, notices, errors, confirmations, dialogs, and toasts. They override conversational guidance, including the `ux-writing` skill tone and ASD-STE100 sentence rules; STE applies to documentation, not UI strings.

- Include a statement only when the reader cannot infer it from their own choices and configuration, the visible labels and controls, or the normal behavior of the feature. Keep facts that would surprise the reader; drop facts the reader expects. Apply this test before any rule below.
- Write concise, neutral, factual, direct text in sentence case and active voice. State the fact, state, or action.
- Use exact verbs: "returns", "requires", "increases", "requested", not "answered", "brings back", "asked".
- Do not restate what a title, label, icon, or diagram already shows, what the reader selected, or expected default behavior. Do not describe where the text appears ("from this page").
- Keep the words that grammar and clarity need. Shorter text keeps the named controls, quantities, conditions, consequences, safety warnings, and recovery actions that pass the inclusion test.
- Place each fact in the help text of the control it describes. Use a standalone note only for a fact that belongs to no control, and keep it to one or two sentences. A longer note means its facts belong in hints or must be cut.
- No praise, filler, exclamation marks, or em or en dashes. English text uses straight quotes, not curly quotes.
- Buttons name the action or result. Errors state what happened and what to do next, with no apology. Status messages and notices state the current state, then the condition or next change. Confirmations state the action and its consequence.
- Hints use a compact settings-panel register: one sentence when possible, the behavior first, then the related control or condition in parentheses.
- Name each quantity fully in hints and field labels ("Effect speed", not "Speed"). Prefer "minimum", "maximum", "increases", "decreases", "requires". In English, noun phrases may omit articles when clear ("Print in progress."). Refer to related controls by label.
