# Panda light firmware design

**Scope.** This document covers the shared light firmware for the `status` and `jetpack_v2` products.
`status` is the Panda Status V1 light bar. `jetpack_v2` is the Panda Jetpack v2 ring and logo light.
The two products run the same firmware and embedded UI. The product differences section lists the values
that the `pd_product_t` descriptor sets. Sections that describe the V1 hardware or the V1 stock firmware
apply to `status`. The other sections describe the shared firmware. Panda Breath is a candidate
future product with no support here. PWR is an experimental power product with its own design in
[`../products/pwr/DESIGN.md`](../products/pwr/DESIGN.md). Its hardware, install path, and API need
separate evidence. This document does not extend the lighting behavior or wire contract to PWR.

**Initial design for review.** This document proposes behavior and interfaces. It does not authorize installation or contain firmware code.
**Decisions (2026-10-10).** Approach C is chosen: selectable source, Bambu LAN default, HA optional, None manual. Music moves to the next phase. UI default is option A (Beacon) with option B's lifecycle diagram and subtle option C color and type.
**Decisions (2026-10-11).** The V1 bar has 25 LEDs (owner count). Channel order was later confirmed as GRB (2026-11-01). First boot uses this firmware's defaults, with no stock settings import. Printer address follow defaults on.
**Device backup (2026-11-01).** The owner's full flash backup confirms the V1 partition table, both app slots, and the bootloader. Sections 9 and 11 use these facts. ([hardware.md: Owner device backup](hardware.md#owner-device-backup))

## Product differences

The `pd_product_t` descriptor sets these values. Other behavior is shared.

| Item | `status` | `jetpack_v2` |
|---|---|---|
| Main string | 25 pixels, GPIO5, open bar | 12 pixels, GPIO4, closed ring |
| Ring drawing | no | yes. Logical pixel 0 is at the top, and effects run clockwise in the front view, like the bar from left to right. The chain is wired anti-clockwise, so the firmware maps logical pixel i to physical pixel (n - i) mod n. `reverse` gives anti-clockwise. |
| Main effects | `static` to `cylon` | `static` to `rainbow_chase`, without `cylon` |
| Logo | none | 4 pixels on GPIO5, GRB. Pixel 0 is on the left. |
| Audio | ES8311 microphone | none. No music mode or music settings. The audio route answers 404. |
| Fan input | printer report | GPIO0 PWM input, 200 Hz, 3.3 V logic, not inverted |
| Diagnostics | off | read-only `GET /api/diagnostics` routes on |
| RMT symbols | 64 | 48 per channel, because the ring and the logo use one channel each |
| Current limit | one string | one factor for the ring and the logo |

The shared sections use `bar` for the main string. On `jetpack_v2`, the main string is the ring.

The logo has its own profile in `light.logo`. It uses the same gamma, GRB order, and render task as the
ring. Its power is independent of the master power, standby, the printer state, and DDP. The logo is dark
during the OTA pattern, the safe-mode pattern, and the color test.

The current limit estimates the ring and the logo together. One scale factor applies to both strings.
Each string keeps its colors.

`chase`, `twin_chase`, and `rainbow_chase` use a fading head. The head moves from pixel 0 to the last
pixel and wraps, one lap per `speed` period. The tail length is `max(2, n / 3)` pixels.
`twin_chase` adds a second head half a ring away, and a pixel takes the larger level.
`rainbow_chase` uses the hue of the period phase. `fill` applies after the effect.

## 1. Summary

Build a small, local firmware that turns printer status into useful light patterns. Keep the stock setup experience, useful effects, and Home Assistant support. Improve connection feedback, progress display, and lighting setup.

Chosen: **approach C: one selectable data source**, with direct Bambu LAN MQTT as the default. Home Assistant can control the bar independently of that choice. An optional HA data source avoids another printer connection when HA already monitors the printer. Approaches A and B stay as recorded alternatives in section 3.

Use ESP-IDF 5.5.5, maintained Espressif components, and a small vanilla JavaScript UI. Keep the stock bootloader and partition table. Reimplement the useful DragonBreath and PandaStatusOS patterns. Do not copy their code.

At design time no firmware source existed, only stock binaries. V1 analysis establishes an ESP32-C3-MINI-1 module, 4 MB flash, GPIO5 LED output, and a GPIO9 button. Pin assignments come from disassembly, not board measurements. The owner counted **25 LEDs** on the V1 bar. The owner's flash backup gives two **1984 KiB** app slots and a 12 KiB NVS partition. LED channel order was later confirmed as **GRB**. ([hardware.md: Hardware map](hardware.md#hardware-map), [hardware.md: Owner device backup](hardware.md#owner-device-backup))

## 2. Feature scope

The table covers the documented stock functions and the V2.0.0 UI. Older manual screenshots do not define the current wire protocol. ([Stock manual][manual], [hardware.md](hardware.md#firmware-components))

| Stock feature | Decision | Replacement behavior |
|---|---|---|
| Wi-Fi scan and station connection | Keep | Browser setup, connection result, and current IP. |
| Setup hotspot and captive portal | Improve | Keep `192.168.254.1`, editable hotspot settings, and a direct browser link. Provide a button recovery gesture. |
| Hostname and mDNS | Keep | Editable hostname and `_http._tcp` advertisement. |
| Printer discovery, binding, and disconnect | Improve | Short SSDP scan, manual entry fallback, address follow, and clear connection reasons. |
| Direct Bambu LAN MQTT | Improve | Bounded report handling, partial-report merge, stale indication, and reconnect. |
| Idle, download, preparation, printing, pause, completion, and error indication | Improve | Use seven clear states. Unknown data must not look like a successful print. |
| Printing progress fill | Improve | Smooth fill with a partly lit boundary pixel. |
| Seven effects: static, breathing, strobing, wave, marquee, color cycle, rainbow | Keep | Seven stock effects, two temperature effects, and a Cylon scanner. Keep the list small. No large effect catalogue. |
| H2D-style mode and state settings | Improve | Rename it **Printer status**. Provide useful defaults and compact advanced state profiles. |
| Power, brightness, color, and effect speed | Keep | One consistent control model in the UI and HA. |
| LED reverse | Keep | Reverse the finished frame, including progress direction. |
| Green completion hold | Keep | Default to 15 minutes. Provide one duration setting. |
| Idle standby and wake | Improve | Default to 120 minutes. Allow disable. Wake on a new job, user command, or browser interaction. |
| Sound-reactive Music mode | Add (0.2.0) | Microphone level, automatic gain, and beat detection with three music effects. See section 7. |
| Home Assistant discovery and controls | Improve | One light entity, a few settings, useful printer sensors, diagnostics, and restart or identify actions. Remove duplicated per-state controls from HA. |
| Printer name, serial, IP, and binding information | Keep | Show these in the UI and as attributes of the `Printer connection` binary sensor rather than four separate entities. |
| English and Chinese UI | Keep | Small local text tables. No wider translation programme. |
| Lighting reset and factory reset | Keep | Separate lighting reset from replacement-settings reset. Preserve stock records for return to stock. |
| Local web OTA | Improve | Keep the app-only upload contract. Identify the running build after reboot. |
| Physical button | Keep | Proposed gestures: short press toggles the light. A five-second hold opens setup without erasing settings. Stock gestures are not established. |

The release notes specify a 15-minute completion hold and 120-minute standby. The manual's earlier 30-second completion description is outdated. ([README.md:11–13](../README.md), [Stock manual][manual])

**Small additions**

- A selectable HA printer-data source.
- Clear printer-link and data-age indicators.
- Temporary lighting previews without a print.
- Settings export/import and a conditional return-to-stock action.

**Not doing**

- Per-stage effects, 24 effects, animation uploads, palettes, or a named-preset editor.
- Multiple printers, automatic source failover, or a generic plugin system.
- Printer controls, cameras, cloud login, or other Panda product bridges.
- BLE provisioning, USB browser provisioning, schedules, or a diagnostics platform.
- New authentication, signing, encryption, certificate management, or audit features. Printer-required TLS remains. HA MQTT and the web interface retain the stock local transport model.
- A stock WebSocket protocol clone. Only the required OTA upload contract stays compatible.

## 3. Design approaches

All three approaches share the same settings, UI, and light engine. The figures below are **planning estimates**, not compiled sizes. They include the embedded UI and exclude audio. The C3 has 400 KB SRAM, including cache use. Its entire flash is not available to one application. ([C3 datasheet][chip], [hardware.md](hardware.md#image-summary))

### A. Direct Bambu LAN MQTT plus HA discovery

The bar reads the printer directly. HA is optional and controls only the bar.

```mermaid
flowchart LR
    P[Bambu printer] -->|LAN reports| B[Bar: Bambu adapter]
    B --> M[Printer model]
    M --> E[Light engine]
    E --> L[WS2812 strip]
    U[Browser] <-->|Settings and status| A[Bar application]
    A --> E
    A <-->|State and commands| Q[HA MQTT broker]
    Q <--> H[Home Assistant]
```

- **Pros:** Works without HA. Short data path. Closest to stock.
- **Cons:** Adds a printer MQTT client. Compatibility depends on printer firmware. It cannot reuse HA's existing printer connection.
- **Fit:** Estimated app size 1.2–1.5 MiB. One TLS client plus an optional plain MQTT client. Plausible on the C3 with bounded parsing.
- **Effort:** Medium. The printer parser and recovery behavior need most of the work.

### B. Home Assistant as the only printer-data source

HA monitors the printer. One HA automation publishes a small status snapshot to the bar's broker topic.

```mermaid
flowchart LR
    P[Bambu printer] --> I[HA printer integration]
    I --> H[Home Assistant]
    H -->|Small status snapshot| Q[MQTT broker]
    Q --> B[Bar: HA adapter]
    B --> M[Printer model]
    M --> E[Light engine]
    E --> L[WS2812 strip]
    U[Browser] <-->|Settings| A[Bar application]
    A --> E
    A <-->|Bar state and commands| Q
```

- **Pros:** No printer TLS client on the bar. Reuses HA's monitoring. Smallest firmware and RAM load.
- **Cons:** Requires HA, a broker, a printer integration, and an automation. Printer indication stops when that chain fails.
- **Fit:** Estimated app size 0.9–1.2 MiB. Small MQTT payloads avoid the large-report workspace. Expected to fit most easily.
- **Effort:** Low to medium firmware effort. More setup for the owner.

The HA Bambu integration exposes entities, not an automatic MQTT mirror of those entities. This approach needs an explicit publishing automation. ([HA Bambu entities][ha-bambu])

### C. Selectable data source: chosen

Choose **Bambu LAN**, **Home Assistant**, **DDP receiver**, or **None**. Only one adapter can update the printer model. HA bar controls remain available with either printer data source. The DDP receiver is not a printer source: it takes colors from a network sender and leaves the printer link off.

```mermaid
flowchart LR
    P[Bambu printer] --> B[Bambu LAN adapter]
    P --> H[HA printer integration]
    H --> Q[HA MQTT broker]
    Q --> R[HA data adapter]
    B --> S[Select one source]
    R --> S
    W[WLED or DDP sender] --> D[DDP receiver adapter]
    D --> S
    S --> M[Printer model]
    M --> E[Light engine]
    E --> L[WS2812 strip]
    U[Browser] <-->|Settings and status| A[Bar application]
    A --> S
    A --> E
    A <-->|Bar state and commands| Q
```

- **Pros:** Works alone or with existing HA monitoring. Handles possible printer-client contention without automatic failover logic. The DDP receiver adds a local color source from WLED or another sender.
- **Cons:** Adds one small adapter and a source setting. The HA path still needs an automation. The DDP sender needs the bar's IP address and LED count.
- **Fit:** Estimated app size 1.2–1.6 MiB. Peak RAM should be close to A because the two printer adapters never run together. The DDP receiver adds one UDP socket and a 1500-byte receive buffer.
- **Effort:** Medium, slightly above A. Both printer paths use the same normalized model. The DDP receiver is a small task with a pure parser.

This follows DragonBreath's single-source ownership pattern and its separate HA connection. Heater leases, regulation, and safety policy do not transfer to a light bar. ([DragonBreath source pattern][db-source], [DragonBreath HA implementation][db-ha])

### Boundaries and interfaces

Use a few ordinary modules, not a framework:

| Owner | Contract |
|---|---|
| `network` | Wi-Fi, setup hotspot, captive DNS (runs only while the hotspot runs), mDNS, and on-demand discovery. |
| `printer` | Selected adapter, bounded input parsing, partial merge, and link freshness. Produces `PrinterSnapshot`. |
| `app` | Serializes UI, button, and HA commands. Owns settings and completion/standby timers. |
| `light` | Reads a snapshot and renders frames. Owns the strip driver. No network calls. |
| `web` / `ha` | Transport adapters. Convert requests to the same application commands. |

`PrinterSnapshot` contains phase, link status, report age, optional progress/remaining time/layers/temperatures, stage, and error/warning information. Unknown values are not zero.

Source changes stop the old adapter, clear its snapshot, and then start the new adapter. Events carry a source generation so late callbacks cannot update the new source.

Callbacks never perform LED writes or wait for application work. No MQTT or HTTP operation runs under the shared state lock. The renderer copies its inputs before driver calls. These rules use PandaStatusOS's documented deadlock lessons. ([PandaStatusOS architecture][pso-arch])

Release acceptance requires the app to fit the V1 OTA slot of `0x1F0000` bytes (2,031,616 bytes). Target at least 50 KiB free heap and a 32 KiB largest free block under peak load. Those are proposed measurement targets, not observed results.

### Build families and headers

The shared component builds two product families from one source tree. Each product
`CMakeLists.txt` sets `PD_FAMILY` to `light` or `power` before the ESP-IDF project include. The
component rejects an unset or other value, builds the core for both families, builds the light
sources only for `light`, and embeds the one shared UI asset in both families. It exports exactly one
PUBLIC definition, `PD_FAMILY_LIGHT=1` or `PD_FAMILY_POWER=1`. A power build also adds the product
main directory to the include path for `pwr_types.h`. The descriptor `family` member is constant
metadata; the firmware refuses a descriptor that does not match the build family before any family
output can energize.

`pd.h` keeps the core scalar types, lengths, settings, network, Home Assistant, and log contracts.
The printer enums, structures, printer settings type, and printer name and data APIs moved to the
light-only `pd_printer.h`, which `pd.h` includes in a light build after its length constants.
`pd_light.h` stays light-only. The settings struct keeps the `printer` and `light` members in their
current positions for a light build and holds only `pwr` after `ha` for a power build. The extension
capture structs hold the light records or a power snapshot as the family requires. Status and
Jetpack v2 keep their settings, behavior, and wire bytes.

## 4. Technology choices

### Firmware

| Area | Options and trade-offs | Recommendation |
|---|---|---|
| ESP-IDF version | 5.3.6 stays close to stock 5.3.1, but its support ends soon. 5.5.5 is a supported 5.x release. 6.1 is released but adds major toolchain/TLS migration work. | Pin **5.5.5** initially. Reassess later bugfix releases before implementation. Boot compatibility with the retained V1 bootloader is unverified. |
| LED output | Managed `led_strip` avoids custom waveform code. RMT uses one channel. SPI can avoid interrupt-related corruption but consumes a bus. | `espressif/led_strip` **3.1.0~1**, RMT on GPIO5, 10 MHz, 64 symbols, DMA off. Use SPI only if load testing shows a real RMT problem. |
| MQTT | `esp-mqtt` supports multiple clients, TLS, LWT, and fragmented input. An Arduino wrapper adds another layer. | ESP-IDF's `esp-mqtt`. Maximum one Bambu client and one HA broker client. |
| Large JSON reports | cJSON is convenient but allocates a complete tree. Token parsing retains the input and a token array. SAX parsing needs less memory but adds complexity. | `espressif/json_parser` **2.0.0**, using its static token API. Use cJSON for small commands/settings and output. |
| Web updates | WebSocket is bidirectional and matches live preview. SSE is one-way and still needs command requests. Polling is simplest but less responsive. | `esp_http_server` with **one WebSocket at `/ws`**, plus HTTP settings and upload endpoints. |
| Local naming | Managed mDNS supplies familiar `.local` access. A custom naming protocol offers no useful benefit. | `espressif/mdns` **1.14.0**, advertising `_http._tcp`. Keep direct IP access as fallback. |
| UI storage | Embedded gzip needs no new partition. A filesystem consumes partition space and complicates installation. | Embed the complete UI in the application image. |

Evidence: [IDF releases][idf-releases], [IDF support roadmap][idf-roadmap], [LED component][led-component],
[RMT limitations][rmt], [MQTT API][mqtt-idf], [JSON component][json-parser], [static parser source][json-static],
[HTTP server][http-idf], [mDNS component][mdns-component]. The stock GPIO5/RMT configuration is recorded in
[hardware.md](hardware.md#hardware-map).

The token parser is **not a streaming parser**. Start with a 32 KiB report limit, an 8 KiB MQTT receive buffer, and 2,048 tokens. The report and token workspace is about 72 KiB on a 32-bit target. Measure real P-series reports before fixing those limits. Reject an oversized, incomplete, or token-heavy document as a whole. Do not parse a truncated prefix or use unrestricted substring searches.

### Web UI

Framework sizes below are **approximate gzip planning allowances**. They exclude this application's UI code and styles. They are not project measurements.

| Stack | Framework allowance | Pros | Cons |
|---|---:|---|---|
| Vanilla JavaScript | 0 KiB | No framework dependency. Direct DOM control. Easy offline packaging. | Requires explicit state/render code. |
| Preact + Vite | 4–8 KiB | Small reusable components, typed state, and one inlined output file. | Requires a compiler and a host package install. |
| petite-vue | About 6 KiB | Familiar declarative templates. No build requirement. | Upstream limits support and disables its issue list. Poor default for maintained firmware. |
| Alpine | 10–18 KiB | Good for forms and small interactive sections. No required build step. | Larger allowance and logic spread through markup. |
| Svelte | 10–25 KiB allowance | Clear components and compiled output. | Requires a compiler/build chain. Size depends on generated application code. |
| Lit | 5–8 KiB | Standard web components and reusable controls. | Component and scoped-style structure adds work for four small pages. |

These capabilities come from the projects' own documentation. ([Preact][preact], [htm][htm], [petite-vue][petite], [Alpine][alpine], [Svelte][svelte], [Lit][lit])

**Use Preact with Vite.** The page is typed TSX with one store of signals, and the screens are components. `vite-plugin-singlefile` inlines the script and the stylesheet into one HTML file, `ui/pack.cjs` gzips it into `components/pd_common/www/index.html.gz`, and the firmware embeds that file. The build needs Bun on the host for `bun install` and `bun run build`. No CDN, remote fonts, framework router, or service worker is needed.

Limit **96 KiB gzip** (98,304 bytes), enforced by `ui/pack.cjs` for the one bundle that the light and power products both embed (raised from 80 KiB on 2026-11-06, when the light UI redesign joined the power UI), for all HTML, JavaScript, CSS, icons, and text tables. Serve bytes from flash without expanding them into device RAM. The stock V2 UI is 62,952 bytes compressed, so this is a reasonable target, not a proven replacement size. ([hardware.md](hardware.md#web-ui))

## 5. Printer integration

### Connection and discovery

Connect to `mqtts://<printer-ip>:8883` as `bblp`, using the printer LAN access code. Use a unique client ID derived from the bar MAC. Subscribe to `device/<serial>/report`. The only printer request is `pushall` on `device/<serial>/request`. Keepalive defaults to 30 seconds. This matches the stock connection and DragonBreath's read-only P-series pattern. ([hardware.md](hardware.md#bambu-printer-mqtt), [DragonBreath Bambu implementation][db-bambu])

Use the DragonBreath LAN certificate approach without adding certificate management. The exact stock V1 verification behavior remains untested. This does not add web authentication or HA transport encryption. ([DragonBreath Bambu implementation][db-bambu], [hardware.md](hardware.md#security-observations))
A user-requested SSDP scan lasts six seconds. Listen on UDP 2021 and probe 1990 and 2021. Parse case-insensitive `Location`, `USN`, `DevModel.bambu.com`, and `DevName.bambu.com` headers. Deduplicate by serial, then close the socket. Always allow manual IP and serial entry. ([DragonBreath discovery][db-discovery], [hardware.md](hardware.md#bambu-printer-discovery))

### Address follow

Add an `auto_address` setting, default on. While a Bambu printer is bound and the setting is on, keep a lightweight SSDP listener on UDP 2021. Match the bound serial in `USN` and read the IP from `Location`. The printer sends these announcements about every 5 s. ([Bambu network ports][bambu-ports])

- If the announced IP differs from the saved IP, save the new IP. Write flash only when the IP changes.
- Then restart the printer connection at the new address. This reconnect may request a snapshot at once. It is the first connection at that address, so the five-minute interval does not delay it.
- Log one event, for example "Printer moved to 192.168.1.57". Show it once in the UI and in the HA `Printer connection` attributes.
- Ignore announcements from other serials. Only a serial match changes the saved IP.
- When `auto_address` is off, use the fixed IP only and never change it.

Setup discovery and address follow use the same SSDP parsing.

### Snapshot and partial reports

After subscription succeeds, request one full snapshot. Reconnect also schedules a snapshot. Apply a **five-minute minimum interval per printer**, including manual refresh and reconnect requests. This is a conservative DragonBreath P-series guideline, not a verified Bambu rate limit. Do not poll `pushall` continuously. When rate-limited, show the wait and accept fresh deltas. ([DragonBreath integration plan][db-plan])

Reassemble MQTT fragments using `current_data_offset` and `total_data_len`. The topic may occur only in the first fragment. Parse only after every byte arrives. ([MQTT API][mqtt-idf])

Merge known fields inside the direct `print` object:

- An absent field keeps its previous value.
- A valid present field replaces it.
- `print_error: 0` and `hms: []` explicitly clear their respective errors.
- A present null makes an optional value unknown. Invalid field types do not become zero.
- A new job clears old progress and completion state.
- Ignore command acknowledgements and unrelated nested error fields.

Where available, `print.msg == 0` identifies a full report and `1` a delta. `push_status` alone does not identify a full report. Keep the merge tolerant of fields absent on some models. ([Bambu protocol observations][bambu-protocol], [DragonBreath parser][db-parser])

### Small state model

| Input | Normalized state and light behavior |
|---|---|
| `IDLE` | Idle profile. |
| `SLICING`, `DOWNLOAD`, `DOWNLOADING`, `PREPARE` | Preparing profile. |
| `RUNNING` with `layer_num` 0 | Preparing profile. The printer runs its start G-code: heating, homing, nozzle wipe, and bed leveling. Implicit `print_error` recovery follows the reported `gcode_state`, not this refinement. |
| `RUNNING` from layer 1 | Printing profile and progress fill. A later stage, such as a filament change, stays printing. |
| `PAUSE` | Paused profile. Preserve job progress. |
| `FINISH` | Finished. Start the completion overlay only after an observed active job. |
| `FAILED` with an explicit zero error and no serious HMS alert | Treat as a stopped job, then idle. Do not show success. |
| Nonzero `print_error` | Error overlay. Explicit error data wins over the phase. |
| HMS fatal/serious | Error overlay. Common alerts set a warning flag that shows in the UI and HA only. The first release has no warning light. Information stays in the UI. |
| `INIT`, `OFFLINE`, unknown token, or stale source | Unknown, with a dim blue indication in Printer status mode. |

**Heating.** In printer mode with a live link, when no error and no finished hold applies, `light.state` is `heating`
instead of `preparing` when either heater is heating. A heater is heating when its actual and target temperatures
are both known, the target is above that heater's cold point (40 °C for the nozzle, 25 °C for the bed), and
`target - actual > 5 °C`. `heating` is a light state only: `printer.phase` stays `preparing`. All other phase
rules are unchanged.

Keep `stg_cur` as a detail beneath the phase. Known values can say “Bed leveling” or “Nozzle cleaning.” Unknown values display “Stage N.” Values 0 and 255 mean no special activity, not necessarily idle. Do not create stage-specific effects. ([Bambu protocol observations][bambu-protocol])

Use the HA Bambu convention for HMS severity: `code >> 16`, with 1 fatal, 2 serious, 3 common, and 4 information. This is a community protocol convention, not a vendor guarantee. Unknown severity gets a warning, not an invented fatal classification. ([HA Bambu severity mapping][hms-levels])

A fresh transition to idle, preparing, running, or finished can clear an old `print_error` when that report omits the code. Preserve it across pause/failed reports until explicit recovery. HMS remains independent. This adapts DragonBreath's recovery rule without clearing a pause fault prematurely. ([DragonBreath parser][db-parser])

### Staleness and reconnect

MQTT connected is not the same as live printer data. Require a fresh phase before showing a known state. Mark the source stale after 60 seconds without a valid status report. A disconnect marks it unavailable immediately. Preserve old values only as clearly labeled last-known data.

Reconnect with backoff from two seconds to one minute. A stale but connected session triggers a reconnect, not a `pushall` loop. Reset current-session freshness before accepting reports.

Bambu link events in the event log name the printer IP and serial. One example is
"Printer connected (192.168.1.42, SN 01P00A3B1234567)". A connection attempt that ends before the first valid
report logs "Connect failed: <reason> (<ip>, SN <serial>)". The reason is plain language, for example
"printer not reachable". A repeated reason is not logged again until a valid report, a target change, a
reconnect request, or an access-code failure. Thus backoff retries do not fill the 32-entry log.

### Sharing one printer connection

Bambu P1S and A-series printers accept only a few LAN MQTT clients. Each device that runs the MQTT
client opens one connection.
A build that includes the shared relay code joins one connection per printer. One device (the relay)
holds the MQTT session and broadcasts the normalized snapshot over UDP port 47474. The other devices
(followers) apply it and do not connect. Compatible builds can be the relay or a follower for one
another because the protocol lives in `pd_common` and has no product field. This sharing covers printer
data only. It does not add product data to the lighting, settings, or wire contract.

The roles are off, listen, claim, direct, and follow. Exactly one device should hold the printer
connection, and a stable relay with an adequate signal serves better than the strongest signal at
every moment, because each handover costs a data gap. Candidates rank by protocol revision, then by a
frozen election RSSI, then by MAC; the score freezes when the listen interval ends, so small signal
differences never swap the leader. A working relay keeps the connection unless its signal stays
below -75 dBm while a same-revision device holds 6 dB more for 60 s and the relay has served 10 min,
or its printer link stays unhealthy for 2 min, a limit that doubles after each failed attempt. A
higher revision does not take over at once.
Followers learn the relay signal from its snapshots, and the relay learns a challenger signal from
its CLAIM. A relay change can leave a data gap of a few seconds. The other
devices keep their last data on screen and apply the next snapshot. A device whose access code the printer rejected stands
back and never claims, so one bad access code cannot stop sharing.

### 2025 Bambu firmware note

Bambu's authorization changes distinguish monitoring from critical printer control. Status push remains outside the listed control restrictions. LAN access still depends on model, firmware, and mode. ([Bambu announcement][bambu-auth])

The setup help should explain where to find the access code and LAN settings. Start with supported LAN monitoring. Mention Developer mode as a firmware-specific troubleshooting option, not a universal requirement. A reported A1 mini reads successfully in LAN mode without Developer mode. No authentication workaround or printer control belongs in this firmware. ([Bambu protocol observations][bambu-protocol])

## 6. Home Assistant

### Discovery and availability

Use device-based MQTT discovery at `homeassistant/device/<ha_id>_<id>/config`. Include `device`, `origin`, and `components`. Each component has a stable `unique_id` based on the device MAC and capability, not the bound printer. Include model, manufacturer, firmware version, the local configuration URL, the station MAC as a `mac` connection, and the MAC id as the serial number. One root `availability` entry points to the bar topic, and no component sets `availability_topic`. The four printer-data entities add the printer topic and use `availability_mode` `all`. ([HA MQTT discovery][ha-mqtt])

Use base topic `<ha_id>/<id>`. `<ha_id>` is `panda_status` for `status` and `panda_jetpack` for `jetpack_v2`.

| Topic | Contract |
|---|---|
| `/availability` | Retained `online`. Retained QoS 1 LWT `offline`. Describes the bar. |
| `/printer/availability` | Retained selected-source freshness. Does not disable manual light controls. |
| `/state` | Retained JSON with confirmed bar settings, printer summary, and system diagnostics. |
| `/light/set` | Non-retained HA JSON light commands. |
| `/mode/set`, `/speed/set`, `/standby/set`, `/reverse/set` | Non-retained setting commands. |
| `/restart`, `/identify` | Non-retained `PRESS` commands. |
| `/logo/set`, `/logo/speed/set` | Non-retained logo commands, only with a logo. |
| `/logo/state` | Retained logo state, only with a logo. |
| `/printer/input` | Optional HA-source snapshot input. Never reuse `/state` as input. |

Publish retained discovery at broker connection and after discovery changes. Subscribe to
`homeassistant/status`. Republish discovery and current state on `online`. Publish state on changes, limited
to twice per second, plus a 30-second refresh. Availability and discovery use QoS 1. Routine state uses QoS 0.
This combines DragonBreath's topic/LWT pattern with current device-based discovery.
([DragonBreath HA implementation][db-ha], [HA MQTT discovery][ha-mqtt])

### Entity list

| Entity | Purpose |
|---|---|
| One JSON-schema `light` | Power, master brightness, RGB color, and effect selection. Its name is null, so the device name applies. |
| `select`: Mode | Standalone only (`source` `none`): My color or Music. Commands send `manual` or `music`. With a printer source the select is removed, and the `Music when idle` switch is published instead. With `ddp` the select is removed and no switch replaces it. |
| `number`: Effect speed, `config` | Manual effect speed, 1–100. |
| `number`: Standby timeout, `config` | 0 disables standby. Otherwise 5–240 minutes. Unit `min`, device class `duration`. |
| `switch`: Reverse, `config` | Reverse the strip direction. |
| `sensor`: Printer state | Normalized phase as an `enum`. No attributes. |
| `sensor`: Progress | Percent. Unknown or stale is not 0%. |
| `sensor`: Remaining time | Minutes. |
| `sensor`: Stage | Human-readable activity or “Stage N.” |
| `binary_sensor`: Printer connection, `diagnostic` | `connectivity` device class. The `printer` state object (name, IP, link, phase, and last event) is its attributes. |
| `button`: Restart, `config` | Restarts the bar. |
| `button`: Identify, `config` | Runs the 15 s color test. It shows nothing while the light power is off. |
| `sensor`: Wi-Fi signal, `diagnostic` | Station RSSI in dBm. Disabled by default. |
| `sensor`: IP address, `diagnostic` | Station IPv4 address. |
| `sensor`: Last restart, `diagnostic` | `timestamp` device class, computed from the boot uptime. |

The Mode select, the music effects, and the Music when idle switch exist only with audio.

A product with a logo adds a second JSON-schema `light` named `Logo`. It has power, brightness, RGB color,
and the logo effects. It also adds a `number` entity `Logo effect speed` with range 1–100. Both entities
exist for every source. The logo light is independent of the main light.

The light uses `schema: json` and brightness scale 255. Its features follow the source. Discovery is
republished when the source changes. Standalone (`source` `none`): RGB color, and an effect list with the
manual effects and the music effects. A manual effect selects My color, a music effect selects Music, and
color and brightness write the active profile. With a printer source: brightness only, with no effect list.
The bar always shows printer status. With source `ddp`: brightness only, with no effect list, no color,
no Mode select, and no Music when idle switch. A command that the current source does not allow is ignored.
A product without audio has no music effects. ([HA JSON light][ha-light])

Report requested brightness and base color, not each animation frame. Include the rendered state and standby flag in the summary. During standby, report the light as off. An HA ON command wakes it. In Printer status mode, errors and completion do not change the selected effect name.

Do not add a separate brightness number or an effect select that duplicates the light. Keep per-state editing in the web UI. Firmware version belongs in the device information. Omit an update entity until there is a real release-check/install function.

### Settings and optional HA printer input

HA and web requests use the same validated application commands. The last accepted command wins. Publish the applied state back to HA. Ignore retained command deliveries and reject unsupported values without changing settings. Do not send HA changes to the printer.

For approach B or C, one HA automation sends a complete, non-retained snapshot on changes and every 30 seconds:

```json
{"version":1,"online":true,"phase":"printing","progress":42,"remaining_min":20,"stage":0,"error":false,"warning":false}
```

`phase` uses the seven normalized states in this document. Progress, remaining time, and stage can be null. The error and warning flags are always present. `online: false` means the upstream printer is unavailable. Missing required fields reject the snapshot. Retained snapshots do not establish freshness. The bar applies the same 60-second stale timeout.

No HA API token or custom integration is required. The device UI provides the topic and payload contract. The publishing automation is part of the HA-source setup, not another firmware subsystem.

## 7. Light engine

### Modes and the data source

The selected source decides the light mode (`light.mode`):

| Source | Light mode | Music |
|---|---|---|
| `none` (standalone) | `manual` (UI name **Custom color**) or `music` | Music mode |
| `bambu` or `ha` (connected) | `printer` | Only `light.idle_music` (UI name **Between prints**) |
| `ddp` (receiver) | `manual` (UI name **Custom color**) | None. The microphone stays off. |

- **Validation.** Settings validation rejects every other pair with HTTP 400. The messages are `light.mode must be printer while a printer source is set`, `light.mode must be manual while the source is ddp`, and `light.mode must be manual or music while the source is none`. A rejected patch changes nothing.
- **Source change.** A patch that changes `source` and does not set `light.mode` also sets the mode. A printer source gives `printer`, and `idle_music` keeps its value. Source `ddp` gives `manual`, also after source `none` with `music`. Source `none` gives `manual`, but an old `music` mode stays `music`.
- **Migration at load.** A printer source with `music` becomes `printer` with `idle_music` true. A printer source with `manual` becomes `printer`. Source `none` with `printer` becomes `manual`. Source `ddp` with `printer` or `music` becomes `manual`. The firmware saves the migrated record once.
- **Reset lighting.** All light settings go back to the defaults. Then the same rule sets the mode: `manual` for source `none` and `ddp`, `printer` for a printer source.
- **No audio.** A product without audio has no music mode. The music entry in the table does not apply to `jetpack_v2`.
- **Errors.** A live printer error can occur only in printer mode, because only a printer source gives printer data.
- **Idle light with `ddp`.** `light.idle_music` has no effect. The light between streams is the Custom color profile (`light.manual`). Set its profile brightness to `0` to keep the bar dark between streams.

### Profiles and effects

Use five base profiles: **idle, preparing, heating, printing, paused**. Use two overlay styles: **finished and error**. Each stores only effect, RGB color, brightness multiplier, and speed.

Default behavior:

- Idle: dim white breathing.
- Preparing: amber wave.
- Heating: amber thermometer (bed).
- Printing: white progress fill.
- Paused: amber breathing.
- Finished: green solid for 15 minutes, then idle lighting.
- Error: slow red pulse. Avoid a rapid flash by default.
- Unknown: dim blue breathing, with the link reason in the UI.
- Printer link problem: dim magenta breathing, as a fixed profile constant.

`status` keeps the seven stock effects and adds two temperature effects and one Cylon scanner.
`jetpack_v2` keeps the seven stock effects, adds the two temperature effects, and adds three chase effects.
It does not offer `cylon`. The Printing profile's fill option draws job progress, so there is no separate
Progress effect. Speed maps to an animation period, not the renderer's frame rate.

`wave`, `marquee`, and `rainbow` move from the first logical pixel toward the last, the same direction as the UI preview and the progress fill. Reverse mirrors that direction with the rest of the frame.

With `fill`, the profile effect runs on the done part of the bar. The boundary pixel blends that effect color toward `rest`, and the part above it shows `rest`. A static effect gives the plain progress bar.

The two temperature effects draw the same bar and differ only in their source. `temperature` (label
**Temperature (Hotend)**) reads the nozzle and `nozzle_target`. Its cold point is 40 °C and its fallback top is
300 °C. `thermometer` (label **Thermometer (Bed)**) reads the bed and `bed_target`. Its cold point is 25 °C and
its fallback top is 120 °C. The top is the target when it is known and above the cold point. Otherwise the top
is the fallback top, so a heater that is off shows the cool-down on the full scale. The lit fraction is
`clamp((actual - cold) / (top - cold), 0, 1)`, with at least one LED for a known temperature. The lit length
uses the usual Q8 boundary. It has full pixels, one blended boundary pixel, and `rest` above it. Each LED takes
the gradient at its bar position `k = (i + 0.5) / n`. The hue is `172 × (1 - k)` on the 256-step wheel, from
blue at the first pixel to red at the last. The color depends on position, not on the absolute temperature.
The lit part always waves at the profile speed with the `PD_FX_WAVE` offset `i*256/n - phase`. It moves from
the first pixel toward the last. Each lit base color is scaled by
`level = 64 + k_sine[offset] × 191 / 255`, about 25% to 100%, so the colors never go dark. The boundary pixel
blends its waved color toward `rest` by the unlit fraction. An unknown actual temperature (NAN) shows the
profile `color` with the same wave and the same 25% floor. Both effects ignore `fill` and honor `speed` and
`speed_fan`. There is no smoothing. Each frame follows the reported temperature.

`cylon` copies the eye scanner of the 1978 Battlestar Galactica Cylon Centurion helmet. The prop had 32
incandescent lamps in one row. The fourth lamp lit as the first one faded, so about 3 lamps glowed at once.
The result was a bright head and a tail that cooled behind it. ([Cylon helmet][cylon-helmet])

The head moves on a triangle wave, so it bounces at both ends. One `speed` period is one round trip. For the
head position `h` and the LED index `i`, the warm-up glow is `lead = max(0, 1 - |h - i|)`. The distance `d`
since the head last passed an LED gives the cooling tail `trail = exp(-3d / W)`. The tail length is
`W = max(1.5, 3(n - 1) / 31)` LEDs, or 3/32 of the bar and at least 1.5 LEDs. Each LED shows
`max(lead, trail)^(1/2.2)` times `color`. The 1/2.2 power pre-compensates the gamma stage of the output chain.
Thus the tail stays visible on the strip. The firmware uses a 134-entry cooling table and integer math, because
the ESP32-C3 has no FPU and the host tests do not link the math library. Speed 60 gives about 1.5 s per round
trip and looks like the screen sweep. The original sweep rate is not documented.

Boot check: three wipes fill the bar from the first logical pixel to the last. The order is red, then green, then blue. Each wipe takes 500 ms, so the total is 1.5 s. The check starts on the first rendered frame after `pd_light_start` and runs once per boot. It uses `PD_DIAG_GAIN`, `led_count`, reverse, and the color order. When the power is off at boot, the bar stays black and the check is skipped. The check does not run in safe mode. The normal crossfade to the next plan follows.

Receiver stream: pixels come from `pd_ddp_frame`. They skip the local gamma. They keep master brightness, the current limit, reverse, and the color order. Profile brightness does not apply. A change into or out of the stream uses the normal crossfade.

Printer link problem: a fixed profile constant of dim magenta `0xff00c0`, breathing, brightness 35, slow speed. Its hue differs from every default profile in `pd_settings.c`. It shows for a printer source while the link is `offline`, `auth_failed`, or `stale`. A `connecting` or `waiting` link keeps the dim-blue breathing.

Fan-driven speed: a profile with `speed_fan` on follows the part-cooling fan. The UI offers it for
Preparing, Printing, and Paused. The effective speed is `speed + (100 - speed) × fan / 100`, with `fan`
in percent. The profile speed is the slowest speed and a full fan gives 100. On `status`, only the direct
Bambu source reports the fan (`cooling_fan_speed`, 0..15). With the HA source or an unknown fan, the
profile speed applies. On `jetpack_v2`, `pd_fan_percent()` measures the PWM line on GPIO0. When the
effective speed changes, the effect keeps its position in the current cycle. A fan or settings change
alters the speed without a jump in the animation.

Render at **30 frames per second** with a monotonic clock. Static output does not need repeated writes. Crossfade ordinary profile changes over 400 ms. Error takes priority at the next frame. Network callbacks never advance animation time. This uses PandaStatusOS's separate pure effect engine and render-task pattern. ([PandaStatusOS architecture][pso-arch])

### Progress, overlays, and precedence

For N pixels and fraction p, light the full pixels below `N × p` and scale the boundary pixel by its fractional part. Ease ordinary changes over 300 ms. Snap on a new job or a change above 25 percentage points. Unknown progress uses the printing profile without pretending to be 0%.

A completion hold starts only after an observed active job reaches FINISH. Repeated FINISH reports do not
extend it. A new job or an error cancels it. The printer sensor can remain Finished after the hold ends.
Only the light returns to idle.

Apply these rules in this order. The first rule that matches drives the bar:

1. Power off, or standby while idle: black.
2. The boot check.
3. An OTA upload.
4. The color test.
5. A live printer error in printer mode.
6. A preview.
7. Music mode.
8. The finished hold.
9. The receiver stream: source `ddp` and `pd_ddp_frame` returns more than 0.
10. The printer link problem: printer mode and link `offline`, `auth_failed`, or `stale`.
11. The unknown dim-blue breathing: printer mode and link not live, or phase unknown. This comes before idle music.
12. Idle music.
13. The known printer state profile, or Custom color.

Preview never changes the actual printer snapshot. Other modes have no printer data, so they never show a printer error. Standby applies only when idle. It does not disconnect Wi-Fi or stop status reception. For the boot check, the receiver stream, and the printer problem light, `light.state` reports `idle`.

Apply output processing in this order: effect/progress/overlay, gamma, brightness and gain, reversal, fade,
current limit, and channel mapping. A receiver stream skips the gamma stage. The fade blends the output of the
old and the new plan. Each side keeps its own brightness and gain. Thus a change from a dim diagnostic pattern,
or between profiles of different brightness, does not jump. Generate a 256-entry gamma lookup table, initially
using gamma 2.2. Check low-level colors on the real strip. ([Gamma guidance][gamma])

### LED count and power

GPIO5 is fixed on `status`. LED count is an advanced setting from 1 to 100, default 25 from the owner's
V1 count. Channel order is GRB on the owner's unit (confirmed 2026-11-01). On `jetpack_v2`, the ring uses
GPIO4 with 12 pixels and the logo uses GPIO5 with 4 pixels. The Setup wizard does not ask for the LED
count or the order. Both are in the **LED strip** section of the Device settings page, which shows only
with Advanced. Its Test button runs the low-brightness color test.
([hardware.md](hardware.md#hardware-map), [hardware.md](hardware.md#pandastatusos-comparison-p2-only))
The manual lists 5 V/3 A input and a 1.5 A peak RGB output. USB-C alone does not establish the attached supply's capacity. Use a conservative 60 mA/full-white pixel estimate: 25 pixels draw about 1.5 A at full white. ([Stock specifications][manual], [NeoPixel power guidance][power])

Propose 50% initial brightness and a **600 mA LED current budget**, with 300 mA reserved for the controller.
Scale each finished frame to that budget. Advanced settings can raise the LED budget to 1,200 mA after
checking the supply and actual draw. These are design limits, not measured V1 ratings. Every overlay and
preview uses the same limiter. On `jetpack_v2`, the limiter covers the ring and the logo together.

### Music

This section applies to `status` only. `jetpack_v2` has no audio path.

Music mode (`light.mode` `music`, since 0.2.0) drives the bar from the built-in microphone. ([API.md](API.md#settings-document), [hardware.md](hardware.md#hardware-map))

- **Hardware path.** The ES8311 codec is on I2C GPIO2/3 at address 0x18. The chip ID is 0x8311, confirmed on
  the owner's unit 2026-11-03. I2S uses MCLK GPIO0, BCLK GPIO1, WS GPIO4, and DIN GPIO10. GPIO7 (DOUT) stays
  unused. The driver is Espressif's `esp_codec_dev` component, not ESP-ADF. Capture is 16-bit stereo at 16 kHz
  in 16 ms blocks. Both slots carry the same microphone signal. The analysis uses the left slot.
- **Lifecycle.** The codec is found once at boot. Capture runs with the power on and no OTA upload, in music mode or while idle music is enabled. Otherwise the microphone is closed and `light.mic` reports `off`.
- **Analysis.** Integer math only, because the C3 has no FPU. Each block does RMS after DC removal, an adaptive
  noise floor and gate, automatic gain toward recent loud blocks, and beat detection. Beat detection uses
  low-passed bass energy against its 1 s average. The output is a level 0..255 on a square-root (perceptual)
  scale and a beat counter. On the owner's unit, normal and loud music peaked at about -26 and -12 dBFS at
  24 dB gain, with no clipping. Band filters or an FFT come later only if needed. The codec gain is fixed at
  24 dB. The quiet-room floor is then about -66 dBFS.
- **Effects.** `pulse`, `level`, and `beat` from the strip start. The party effects are `bloom` (a level bar
  from the center outward), `rings` (a ring from the center on each beat), `flow` (loudness colors stream
  outward from the center), and `spark` (random sparks). The music profile stores effect, color, palette,
  brightness, response speed, and sensitivity. The palette sets the base color of every effect: fixed, a hue
  step on each beat, or a slow rainbow drift. Attack is immediate. The speed sets the fall time. Silence shows
  a dim glow of the base color.
- **Idle music.** In printer mode with a printer source and a live link, `idle_music` shows the music profile
  instead of the idle light. Thus the bar plays music between jobs. The UI sets it with **Between prints**:
  Music. A job start returns to the print presets at the next frame, with the normal crossfade. Standby does
  not apply while it shows music.
- **Precedence.** The section 7 order applies. Music mode has no printer source, so no printer error can show in it. Idle music is printer mode, so a live printer error shows the error profile there. Music mode has no standby and no finished hold.
- **Diagnostics.** `GET /api/audio` reports the codec, levels, noise floor, clipping, timing, and the live level. The UI level meter uses it.

## 8. Settings

Store a versioned settings record in a **new NVS namespace**, separate from `app_nvs`. Keep credentials, source selection, small light profiles, and device settings. Do not save printer reports, animation phase, previews, or completion timers.

Use a compact JSON record, capped at 2 KiB. Since 0.3.0 the record keeps only the fields that differ from the
defaults (about 850 bytes on the owner's unit instead of 1,600). Loading applies it onto the defaults, so
older firmware reads it the same way. A binary encoding (CBOR or MessagePack) would save about 200 more bytes.
It would also add a dependency, a migration, and a downgrade break, so it is not used. Validate before saving.
Commit network changes before restarting a connection. A preview does not write flash. The Lights page saves
each change at once. It sends a slider or color change 500 ms after the last move, so one drag writes once.
Pages with a Save button write once on Save. HA lighting changes use a two-second save debounce and skip
unchanged values.

On NVS failure, report “Not saved” and keep the previous saved record. Do not erase the entire NVS partition as an automatic recovery step. The V1 NVS partition is 12 KiB and already holds stock records and Wi-Fi calibration data, so keep the replacement record small. ([hardware.md: Owner device backup](hardware.md#owner-device-backup))

First boot uses this firmware's defaults and the captive setup flow. It never imports stock settings. Stock `app_nvs` stays untouched so return to stock still works.

Setup retry policy: while first-use setup is not done, the hotspot opens at once, also at boot with a saved network. The bar then starts a Wi-Fi join only after a saved Wi-Fi change or an explicit retry. It makes no background retries, because a join can move the hotspot to the router channel and drop the phone. After setup, background retries wait while a phone is on the hotspot, and for 30 seconds after the last phone leaves or the hotspot starts. One join attempt ends after 15 seconds, and the bar then reports the failure at once.

### Export and import

Export versioned JSON. Omit credentials by default, with an explicit **Include connection credentials** option for a complete plaintext backup. No encryption or signing is added.

Import validates the whole document before applying it. Reject unsupported schema versions, invalid ranges,
and oversized files. A source value of `ddp` is accepted. The mode rules of section 7 apply. Omitted
credentials stay unchanged. Show the changed sections before Save. Lighting reset affects lighting only.
Replacement factory reset clears replacement settings only.

## 9. Install and update path

This section describes the `status` install path. The Jetpack path is in
[`../products/jetpack_v2/install/INSTALL.md`](../products/jetpack_v2/install/INSTALL.md).

### First installation

The stock updater receives a **raw app image**, not a factory image or multipart form:

- Endpoint: `POST /ota`.
- `Content-Type: application/octet-stream`.
- `OTA-Type: ota_fw`.

The traced V1 handler selects the next OTA partition, checks Content-Length against its capacity, and uses the standard ESP-IDF OTA APIs. No vendor project-name check was observed on that path. An ignored upload can still return HTTP 200. This supports an app-only installation plan, **not a claim that replacement firmware already boots on V1**. ([hardware.md](hardware.md#ota-update))

Keep the original bootloader, partition table, NVS partition, and any other stock partitions. Embed the new UI in the app. Do not flash a merged image at `0x0`.

The owner's backup answers the layout question:

| Partition | Offset | Size |
|---|---|---|
| `nvs` | `0x9000` | 12 KiB |
| `otadata` | `0xC000` | 8 KiB |
| `app0` | `0x10000` | 1984 KiB, holds factory V1.0.0 |
| `app1` | `0x200000` | 1984 KiB, holds V2.0.0 and is running |
| `coredump` | `0x3F0000` | 4 KiB, empty |

The first upload from stock V2.0.0 writes `app0`. It overwrites factory V1.0.0, and V2.0.0 stays in `app1`. The bootloader is ESP-IDF v5.3.1. ESP-IDF supports newer apps on an older bootloader, so a 5.5.5 app is the supported direction. Test the first build on this unit before release. ([ESP-IDF bootloader compatibility][idf-boot])

Recovery access exists. The owner read the full flash over the USB-C port through the on-board WCH USB-serial bridge. The full backup is saved, so esptool can restore any slot or the whole flash.

### Confirmation and later updates

The replacement serves `GET /api/info` with product, firmware version, build ID, and running partition. After an upload and reboot, read that endpoint and open the new UI. Compare the running build with the uploaded build. HTTP 200 or a completed progress bar is not sufficient.

Keep the same `/ota` header contract in the replacement. Stream to the inactive app slot with a small buffer.
Set the boot partition only after `esp_ota_end` succeeds. Size, chip, and image-format failures produce clear
errors. No added signing, vendor gate, or release service is required. The replacement accepts app images of
its own ESP-IDF project or of the stock project. This check reads the project name in the first 112 bytes.
Thus it accepts a stock image and refuses an image of another Panda product before any write.

A failed upload keeps the current app selected. Once writing starts, it may overwrite the previous inactive app, including stock. During upload, pause previews and use static lighting. ([ESP-IDF OTA][idf-ota])

### Return to stock

After the first installation, stock V2.0.0 stays in `app1`. A **Boot inactive slot** action reads and shows that app's identity before changing the boot pointer. Label it Return to stock only if it actually contains `panda_status` and is valid.

The first replacement self-update writes `app1` and overwrites stock. After that, return to stock over Wi-Fi
works (since 0.2.4). `/ota` also accepts the stock `panda_status` image and writes it to the inactive slot.
`./tools/restore-stock.sh status [host]` downloads that image and uploads it. Do not promise permanent
one-click return. An image of another Panda product is refused. ([DragonBreath install/revert][db-changelog])

The stock bootloader very likely has app rollback off. Stock V1.0.0 wrote its new-image state as `0xFFFFFFFF`, which ESP-IDF v5.3.1 writes only without rollback. The bootloader was built in the same session. So a replacement that crashes at boot does not return to the other slot by itself. Recovery is then a USB write of the backup app. Calling the ESP-IDF "mark app valid" function stays harmless and is not required. ([hardware.md: Bootloader and app slots](hardware.md#bootloader-and-app-slots), [ESP-IDF OTA][idf-ota])

### Boot guard

The firmware adds its own recovery, because the bootloader has none and the partition table cannot change. Recovery lives in the same app image and has three parts: detection, escalation, and a safe mode that can receive a new firmware.

**Detection.** The task watchdog (5 s, idle task checked) resets the chip (`CONFIG_ESP_TASK_WDT_PANIC=y`).
Thus a task that hogs the CPU ends in a reset instead of a frozen light bar. A liveness check in `pd_web.c`
finds an HTTP server task that is blocked while the CPU stays idle. An `esp_timer` ticks every 10 s and
queues one no-op work item with `httpd_queue_work()`. The work item stores the time it ran. When the last run
is older than 60 s and no OTA upload runs, the check logs the hang. It records a hang mark in RTC no-init
memory (`pd_bootguard_mark_hang()`) and calls `esp_restart()`. A failed queue call counts as not run, so one
failure never restarts the chip. An OTA upload keeps the server task busy. Thus the check counts the task as
alive while one runs. The check runs in normal mode and in safe mode.

**Counting.** At the start of `pd_start()`, after the NVS init, `pd_bootguard_start()` reads the reset reason. A panic, interrupt watchdog, task watchdog, other watchdog reset, or a restart that follows the hang mark (kind `hang`) counts as a crash. The state lives in RTC no-init memory, so it survives those resets and clears on power-on. The pure rules are in `pd_bootguard.c` and are host-tested.

| Event | Normal boot | Safe-mode boot |
|---|---|---|
| Crash or hang reset 1 and 2 in a row | Count it. Boot normally. | Count it. Boot safe mode again. |
| Crash or hang reset 3 in a row | Boot into safe mode on the same slot. The count resets to 0. | Set the other slot as the boot partition and restart. Do this only when that slot holds a valid app and only once until a power-on or a healthy run. Otherwise stay in safe mode. |
| Software restart, brownout, or external reset | Clear the count. | Leave safe mode and clear the count. |
| Power-on reset | Clear everything. | Clear everything. |
| Healthy run (60 s, and the web server answered its liveness check in the last 20 s. Otherwise checked again every 10 s.) | Clear the count and the switch mark. | Clear the count and the switch mark, but stay in safe mode. |

**Safe mode.** `pd_start()` branches on `pd_bootguard_safe_mode()` after the NVS init, `pd_bootguard_start()`, the event loop, `pd_state_init()`, and `pd_settings_init()`. Safe mode starts only the network (`pd_net_start()`, so the hotspot rules stay), a static LED pattern, and a safe web server. The light render task, printer, Home Assistant, audio, WebSocket push timer, and button do not start. The pattern is dim amber (about 10% of full) on every fifth LED, written once. It respects the configured LED count and color order. The safe web server has its own route table: the recovery page at `GET /`, `GET /api/info` with `"safe_mode":true`, `POST /ota`, `POST /api/command` with only `restart` and `boot_inactive`, and the captive redirects (see [`API.md`](API.md)). The recovery page is plain HTML of about 2 KB with no external files. It shows the product, version, running slot, and the reason, and has a firmware upload, **Restart**, and **Boot other slot**. The event log shows `Safe mode: repeated crashes: panic, hang, task watchdog`, which names the last reset kinds.

Safe mode ends in three ways, and all three are software restarts. Thus the next boot is normal. The ways are
a successful OTA upload (the existing restart), the **Restart** command, and 10 minutes without an OTA upload
in progress. A running upload postpones the 10 minute restart.

**History.** The firmware saves each crash, hang, and switch in NVS namespace `psfw`, key `boots`. It keeps the
last 5 and writes only on a bad boot. At start it replays them into the event log, for example
`Earlier restart: hang in 0.4.0 (app0)`. Brownout resets are logged but do not count. The Device settings page
shows **Boot the other version** for any valid inactive slot under Advanced. It keeps **Return to stock** for
the stock app.

Limits: a crash before `pd_bootguard_start()` runs is not counted by this code. This includes early init and a
bad image that the bootloader cannot load. The bootloader already tries the other slot for an image it cannot
load. The guard lives in the new build, so it protects against a new build that crashes or hangs after its own
start. It does not protect against the previous build. Safe mode does not help when the network cannot start or
the chip never reaches `pd_start()`. A hang that leaves the HTTP server task alive but breaks another module
(for example the light) is not detected. There is no power-cycle trigger for safe mode.

### Implementation order after review

| Step | Work and verification | Rollback note |
|---|---|---|
| 1 | Done for partitions, recovery access, and NVS size by the owner backup. Still check LED order with a low-brightness color test. | Read-only preparation changes nothing. |
| 2 | Build the small platform, settings, setup UI, and LED engine. Verify app size, stock-bootloader startup, color order, and current draw. | Use the valid inactive stock app or the recovery backup. |
| 3 | Add the Bambu adapter. Verify real P-series deltas, pause/error recovery, job boundaries, stale state, and reconnect. | Disable printer binding and use Manual mode. |
| 4 | Add HA discovery and the optional data adapter. Verify commands, broker/HA restart, source isolation, and unavailable data. | Disable HA. Remove only this replacement's discovery record if needed. |
| 5 | Finish the chosen UI and update flow. Verify phone setup, preview expiry, export/import, and running-build confirmation after OTA. | Restore a saved compatible settings record or the previous valid app. Stock retention remains conditional. |

These are future verification actions. No replacement build, test, upload, or hardware verification was done for this design.

## 10. UI design summary

The UI reads `features`, `effects`, `logo_effects`, and `logo_count` from `/api/info`. The status bar and
the Jetpack ring share the layout. A product with a logo adds **Ring** and **Logo** tabs on the Lights
page. A product without audio hides music mode, idle music, the music block, and the audio meter.

The UI has four tabs and one first-run flow, the **Setup wizard**:

| Tab | Content |
|---|---|
| Status | Notes, printer phase, progress, remaining time, temperatures, source and link status, the print lifecycle, and printer details. Without a printer source it says that the bar shows the custom color, music, or a DDP stream, with links to Lights and to printer setup. |
| Lights | Power, brightness, Now showing, and the light settings that the data source allows. A link opens the Customize printer lights page. |
| Home Assistant | Broker connection, discovery, the entities that HA will see, and the automation for the HA source. |
| Settings | The Device settings page: Wi-Fi, Light data source, LED strip, hotspot, hostname, Appearance and language, firmware, settings file, log, and restart or reset. |

On a phone the tabs are a bottom bar with an icon over each label. From 900 px they are text tabs in the header. The Customize printer lights page has no tab. The Lights tab stays marked while it shows.

Every settings form uses one save line: a 44 px primary **Save**, disabled until a field or switch differs from the
saved value, with a spinner in Save while the save runs. While a change waits, **Discard** and the hint **Unsaved
changes** join the line and leave it with the change; Discard returns the form to the saved values and moves the
focus to the first field or switch. An empty password or access code keeps the saved one, a hint under the field
tells so, and a typed value counts as a change because the saved one never shows. The Home Assistant page has one
broker form.

After a save, the status line beside Save follows the broker state: **Connecting…** with a spinner in the neutral
text color, the connected line in green only for a confirmed connection, the broker error in red, and a neutral
**Saved** line when the save turns Home Assistant off. The broker error line names the cause and the broker error:
`Can't reach the MQTT broker: <error>.` A collapsed **What to check** disclosure sits under that line, next to the
cause, and lists the same checks as the note at the top of the page. A failed save request shows its own error with
no checks list, because a refused request is no broker problem.

A broker address or port error shows under its field and is not a toast. The port error spans both columns of the
port and user row, so it does not wrap in the narrow port column. The field takes the focus and links to its error
with `aria-describedby`; a new check or an edit of the field clears its error. In the Advanced source row, **Change** opens
Settings at Light data source and moves the focus to that heading.

### Status page

The page reads the notes, the state panel, the light power switch in its own panel, the printer group, then the
lifecycle diagram. This order holds at every width, so a phone shows the printer and the connection without a scroll
past the vertical spine. The power panel is named by the light, so the printer group holds only printer facts. The
facts name the heater **Hotend**, the light state **Idle**, and the remaining time reads **ends at <time>** with the
arrival time. The lifecycle group shows without Advanced. It needs a printer source. With a
configured printer, each
node is a link that opens that state's editor on the Customize printer lights page, and the diagram is a group
of links rather than a list.

The Connection row of a bound Bambu printer shows the link word and the last update. Advanced adds the sharing
role, the relay address when another device relays, the sharing detail, the signal, and a collapsed
**How the relay is chosen** disclosure.

The Printer row shows the model by its product name, once: the model is left out when the printer name already
contains it. It drops a link value that the Connection row already names, so the row keeps only the status dot.
The **Change** links of the Connection row and the source row open Settings at Light data source and move the focus
to that heading; their screen-reader names read **Change printer connection** and **Change light data source**. On the
Home Assistant page, the Change link of the Printer data from Home Assistant row carries the same name and tooltip,
**Change light data source**.
Paused and Error carry the hidden parenthetical `(can happen while printing)`.

With an unknown print phase, the phase line under the state word follows the link: a live link waits for the first
report, an `offline`, `auth_failed`, or `stale` link reads `The bar breathes magenta until the printer data
returns.` (the ring on a ring product), and another link says that the bar shows the Idle light until the first
print state arrives.

The failure notes end with a collapsed **What to check** disclosure after their action. An offline printer lists
that the printer is on and on the same Wi-Fi, the fixed-address check when the address is fixed, and the LAN access
check. A refused access code lists the code check and the LAN access check.

### Lights page

The top panel holds the **Light bar** power switch, **Brightness**, and the **Now showing** row. The rest of the page follows the data source and its mode rules (section 7, Modes and the data source):

- **Standalone** (source None). **What the bar shows** offers **Custom color** or **Music**. Custom color shows a
  preview strip and the effect, color, brightness, and speed fields. Music shows the music block. It has the
  microphone state, a live level meter with a beat mark, and the music profile fields.
- **Connected** (Bambu or HA source). The bar always shows printer status, so the page has no mode choice. It shows the four theme cards (Classic, Calm, Party, Work light) and a **Customize printer lights** link. The link shows only with a configured printer: a Bambu source with a serial, or the HA source. When the printer lights match no theme, no card is current and a hint says that a theme replaces them. **Between prints** is a wide segmented control with **Idle light** and **Music**. Music shows the music block in the same panel.
- **Receiver** (source `ddp`). The bar shows colors from a DDP sender. The page shows the Custom color fields under
  the title **Between streams**. The hint is `Set brightness to 0 to keep the bar dark between streams.`
  There is no Custom color or Music choice.

On a ring product, the Custom color and theme card previews draw a ring of the product LED count instead of the strip.

The speed field hides for the Solid effect, which does not move, in every profile editor and in the logo editor.

In the Connected case, each theme card is a button that applies a theme preset. The cards are a group labelled by
the **Theme** heading. Each card previews its Idle, Printing, and Error light, and each preview carries its state
name. Every card is in the Tab order. Space, Enter, a click, and a tap pick the card. The card whose theme matches the
saved printer lights is the current card (`aria-current`) and has the selected look.

- When the lights match a theme, a pick of another theme saves at once and offers **Undo** in a toast that stays 8 s.
- When the lights match no theme, a pick first opens a confirm dialog, **Replace your printer lights?**, with the
  danger action **Replace lights**, because the theme replaces the custom lights and the device keeps no copy.
  **Cancel** and Escape change nothing and return the focus to the card. **Replace lights** saves the theme, offers
  Undo, and returns the focus to the card. A confirm after the page has changed saves nothing.
- A pick of the theme that already matches the saved lights changes nothing and shows no toast.

Picks made while the Undo toast shows form one run, and Undo saves back the lights from before the first pick, then
moves the focus to the card that matches them, or to the first card when they match no theme. After the toast
closes, the next pick starts a new run. A toast with an action closes when the page changes, because the action
belongs to the page that showed it.
While the Undo toast shows, the Customize printer lights link stays clear of it: each size change of the page checks
again, and the page scrolls up only by the overlap plus 8px.

Every change on the Lights page saves at once with a partial `POST /api/settings`, so the page has no Save button. Sliders and color pickers save 500 ms after the last move. An edited control keeps the user's value until its save ends, so a state update does not move it under the finger. A save status in the Beacon caption shows Saving…, then Saved for 2 s or Not saved for 5 s. A refused change also shows a "Not saved: <reason>" toast, and the control returns to the saved value.

**Now showing** names what drives the bar, its effect, and one sentence that tells why. It follows the firmware precedence of section 7.

- With source `ddp` and `light.stream` true, it names **Receiver** and the reason `A DDP sender is streaming colors.`
- With source `ddp` and no stream, it names **Custom color** and the reason `No stream. The bar shows the custom color.`
- With a printer source and link `offline`, `auth_failed`, or `stale`, it names the printer problem light and uses the existing link reason text. That light is magenta breathing.
- With a printer source, the chosen light is a live error, Music between prints, the Finished hold, the Idle
  light without printer data, or the light of the printer state.
- With source `none`, it is Custom color or Music.

On a ring product, the reason for a printer state reads `The ring color follows the printer state.` The state name and the effect do not change.

A preview or the color test adds a Stop button. A live error shows in the error text color.

For the Now showing kinds preview, state, hold, error, and manual, the Beacon animates the active settings profile in the browser at 30 fps with the preview engine. It uses the same speed, print progress, and heater inputs as the device. The device sends `light.frame` only with other state messages, so drawing those frames would make fast effects run backward. The Beacon draws `light.frame` for every other kind. A `speed_fan` profile uses `printer.fan` in the Beacon and in all previews. On `jetpack_v2` the device uses its local fan input instead, so the drawn speed is an approximation there.

### Customize printer lights page

The Lights page link opens it. A **Back to Lights** link sits above the title. Without a configured printer the
page address opens Lights. The page has no theme cards. It holds an info note, the **Each printer state** group, and
**Timers** (Finished hold and Standby after idle). The note reads `Each printer state has its own light.` While
Between prints is Music, it adds that music replaces only the Idle light.

The state picker follows the panel width. From a 592 px panel, the lifecycle diagram is the state picker. Below 592 px, a
sticky row of state chips replaces the diagram: seven 44 px chips in the diagram order (Idle, Preparing, Heating,
Printing, Paused, Error, Finished), each with a still LED swatch of the state light, the state name, and the Now tag on
the current state. A chip is a pressed button (`aria-pressed`) that picks the editor and saves nothing. The swatch shows
a hue wheel for an effect that ignores the color, and an off LED at brightness 0. The row stays stuck under the Beacon
while the editor scrolls, and the chips scroll sideways inside it. The picked chip stays whole when Undo changes appears
and narrows the row. On a ring product, each diagram node previews its state on a ring of the product LED count instead
of the mini strip.

The editor of the picked state sits under the picker. Under the editor heading, a preview shows the light of that state on
the product form, a ring of the product LED count or a 20-LED strip, with the live fan and heater inputs and the
60% progress fill of Printing. It follows each edit. For Idle with Between prints set to Music, it draws the music
color pulse. **Preview on device** sits under the fields.

When Between prints is Music, the Idle node and chip read **Music mode** and preview the music color. Its editor is replaced by one line with a link to the Lights page.

Every edit saves at once, as on the Lights page, so the page has no Save button. A select or a switch saves on
change. A slider or a color drag saves 500 ms after the last move, and closing the color picker saves at once. The
Beacon save status applies: Saving…, then Saved for 2 s or Not saved for 5 s. A refused change shows the "Not
saved: <reason>" toast and the control returns to the saved value. An edited control keeps the user's value until
its save ends, so a state update does not move it under the finger.

**Undo changes** shows while the lights or the timers differ from the settings that the page showed when it opened.
It saves those opening lights and timers back at once, then hides. On a narrow panel it sits at the trailing end of
the chip row, keeps its place while the chips scroll, and shows the short word **Undo**; below 400 px it shows only
its icon in a 44 px square. On a wide panel it sits in the back-link row, and below 380 px it shows the short word
**Undo** with its icon. Its name stays **Undo changes** at every width. The back link and the button keep one line, and
the back-link row keeps its height when the button shows or hides. Undo moves the focus to the picked chip on a narrow
panel, and to the page heading on a wide one. Every opening of the page takes a new snapshot, so Undo changes covers
that visit only.

A pick on a narrow panel scrolls the page up just enough that the new editor starts under the chip row. A pick on a
wide panel does not scroll, because the editor follows the diagram in the same panel. The two **Timers** selects share
one width, so they align and the longest choice fits. With reduced motion every scroll is instant and every preview
shows one still frame: Breathing stills at its peak and Strobe in its on phase, so a preview never reads as off.

### Device settings page

The Settings tab opens **Device settings**. Each group is a native collapsible section. Its summary row shows the
group name and a one-line current value, such as the joined network or the saved source, with a chevron that turns
down while the group is open. The list of summaries is the page index. Every group starts collapsed; a group stays
open when the page shows again if it holds a waiting change, a chosen firmware file, a running action, or a visible error, and a deep link
from another page opens its group and moves the focus to its heading. A group that Advanced hides gives way to the
nearest shown group. The color scheme control is **Appearance**, with System, Light, and Dark; the header theme button switches light and dark appearance.

**Light data source** holds the source picker in this order: Printer directly (Bambu Lab) with the recommended tag, Home Assistant, Receiver (DDP compatible), and None (custom color or music). The Receiver choice carries the note `Receives colors from WLED or another DDP sender (shows the custom color between streams).` A new pick shows the save line: a primary Save, Discard, and the hint **Unsaved changes**; the line hides once the
pick matches the saved source again. Save saves only on Save. Discard returns the picker to the saved source and
moves the focus to it. The mode then follows the source change rule in section 7. Under the picker are the controls of the saved source:

- **Printer directly.** The page shows the printer and its link state, the address, and the access code. The
  address has **Find the printer address automatically** (default on) and a fixed IP field. Its hint reads
  `Finds the printer again when its address changes (printer on the same Wi-Fi).` The fixed IP save line is
  disabled until the address differs from the saved one, and it sits under the field. The access code save line is
  disabled until a code is typed, because the saved code never shows; Discard clears the field. The page also shows
  the connection details under Advanced and **Change printer**. That button opens the Setup wizard at the printer
  step.
- **Home Assistant.** The input topic, the age of the last status, and a link to the Home Assistant page.
- **Receiver (DDP compatible).** The page shows one line, `Listening for DDP on UDP port 4048.`, and a WLED
  hint. In WLED, open LED Preferences. Add a `DDP RGB (network)` output with this light bar's IP address,
  start 0, and length equal to the LED count.
- **None, or a Bambu source without a printer.** A line that names what the bar shows, and **Connect a printer**.

The **LED strip** section shows only with Advanced. On a ring product it reads **LED ring**. It holds the number of LEDs (1 to 100), the color order with **Test**, Reverse direction, and the power limit (100 to 1,200 mA). It has its own save line: a primary Save, a Discard that shows only with changes, and the hint **Unsaved strip changes** (**Unsaved ring changes** on a ring product) while a change waits. Test saves a changed strip first, then runs the 15 s color test. The LED count hint names the product count, 25 on the bar and 12 on the ring. The power limit hint names the LED count and the full-white draw at 60 mA per LED; on a ring product it says that the ring dims all colors to stay under the limit.

The **Other app slot** row shows only with Advanced. A valid slot adds a button: **Return to stock** when the slot
holds the stock firmware, and **Boot the other version** otherwise.

A saved password or access code shows the placeholder **Saved**, and a hint tells that an empty field keeps the
saved value. A field with a hint or an error is a `div.field` with a `label.lbl` that names its control and
holds only the field name; hints and errors sit outside the label and describe the field. An edit of a field
clears its own error, so an error never stays after the form returns to the saved values. One exception: in setup, the printer's refusal of an access code stays until the next Connect, because it states the printer's answer.

The **Hotspot** form and the **Hostname** form use the save line too: Save is disabled until a field differs from
the saved value, and an empty hotspot password keeps the saved one. Discard returns the form to the saved values and
moves the focus to the first field. The hotspot save line carries its consequence hint after the unsaved hint. A
wrong hotspot name, password, or address shows its error under its field, and one save shows every wrong field at
once, so no error of an earlier save stays beside a field that is now right. The first wrong field takes the focus.

The Wi-Fi group holds **Run the setup wizard again** under the network controls; the link opens the wizard at step 1. A join shows a wait note with the `N s of M s` counter against 20 s, then the joined result or the timeout note. **Restart or reset** holds Restart, **Reset lighting**, and Factory reset. Reset lighting keeps the danger look of Factory reset and sets every light setting, the LED strip included, to its default, then sets the mode from the source (section 7).

### Setup wizard

The Setup wizard has four steps: select language, join Wi-Fi, connect the printer, and the result summary. Step 1 says what setup needs: the Wi-Fi password and, for a direct printer connection, the printer access code, which is on the printer screen. The
printer step shows the direct printer choice first, with its found printers under it; each found printer shows
its model by its product name, such as P1S. Home Assistant, Receiver, and None sit in a collapsed
**Other data sources** disclosure. It opens when one of them is the picked source and closes when Printer
directly is picked. If the user closes it while one of them is picked, that choice alone shows in a panel under
the summary, so the radio group stays reachable by Tab; opening the disclosure shows all three choices inside.
The step picks the source, then binds the printer or configures HA input. With Receiver or None, the printer step completes without a printer. With None, it says that the bar shows the custom color or music, set on the Lights page. The Beacon caption reads "Setup wizard"; the step number shows above the step title. The wizard hides the tabs and the Advanced switch. After the first setup, a close button in the header leaves it.

Each step has one primary button. Step 2 offers Next only while the bar is on the configured network. Otherwise
it offers a secondary **Set up Wi-Fi later** that opens step 3. While that button shows, the consequence hint
`Without Wi-Fi the light bar cannot reach the printer or Home Assistant.` sits above the navigation row and
describes the button; the ring product names the device. **Pick again** reopens the join form with the typed network
name and password. After a successful join, step 2 hides the network list, shows the joined network result with
**Change network**, and moves the focus to Next in view. **Change network** shows the list again with no network
picked and moves the focus to the first row. A Join hides the form with the focused Join button, so the wait note
takes the focus and scrolls into view; the note keeps the focus when it turns into the result.

Each wait shows a counter `N s of M s` with its status: in the Wi-Fi wait note beside the title, and beside the bind,
broker, and first-update status lines. The deadlines are 20 s for the Wi-Fi join, 20 s for the printer bind, 15 s
for the broker connect, and 20 s for the first update from the automation. The counter stays out of the live region,
so a screen reader does not read each second. The status region speaks the time limit once with the start of the
wait, as `Time limit N s.`

Step 3 offers Next only when the picked source is complete. Receiver and None save the source on Next. Home Assistant needs the broker connection from this step, or an enabled HA source. A Bambu printer needs a live link to the bound printer. A bound Bambu printer without a live link adds the secondary **Continue without a connection**, which opens step 4; after a refusal that button becomes a text link under the What to check list. A refused access code moves the focus to the access code field and is not offered as a value to keep: the
form shows no **Saved** placeholder and no keep hint, and an empty retry returns the 8-character error. During and after the first Connect, and after a refusal, the access code field shows no keep hint, because only a live link proves a saved code. After a bind attempt without a refusal, the status line follows the printer link, so a wait result can later read as the live or the refused result. After the wait, the focus moves to **Next** on a live link and back to **Connect** otherwise.

A wrong broker address or port in the Home Assistant form shows its error under its field, and the field takes the
focus. The field links to its error with `aria-describedby`, the port error spans both columns of the port and user
row, and the status line stays clear so it does not repeat the error. No field error on this step is a toast.

Step 4 shows one row for Wi-Fi and one row for the printer data. The row labels are bold. Each row keeps the status dot and, when the row did not succeed, a **Change** button on the label line. **Change** opens the failed step. The result text below the label wraps. When both rows succeed, the primary button opens the page that the lead names: **Pick a theme** with a Bambu or HA source, and **Go to Lights** with None, each with a secondary **Go to status**. With Receiver, **Go to status** stays the primary button. When a row failed, the finish button is secondary, so the **Change** buttons stand out. The two buttons sit in one group at the right and wrap into stacked buttons of equal width when they do not fit beside Back. The title reads **Setup complete** when both rows succeed and **Setup not complete** otherwise. When both rows succeed, the lead starts with `The light bar now shows the printer state. Pick a theme on the Lights page.`, or the ring on a ring product; with another source it names the color or stream. When setup is not complete, the lead starts with `Use Change to fix a failed item now, or fix it later on the Settings page.`

The lead ends with the page address: the host name link and, while the device is on Wi-Fi, the numeric address as a
second link, because some Android browsers do not resolve `.local` names.

While the saved Bambu printer link is `offline`, `auth_failed`, or `stale`, step 3 and step 4 show the hint `The bar breathes magenta when the printer is offline, sends no updates, or refuses the access code.` The ring product names the ring. In step 3 the hint sits beside the bind result while the form is open, under the found printers while the form is closed, and at the end of the step when another source is picked. A `connecting` or `waiting` link shows no hint, because the bar shows the dim-blue breathing.

The Wi-Fi step shows a result or a timeout message within 20 seconds of the Join tap. It tells the user to
stay on the hotspot and shows the numeric hotspot address. The hotspot stays on until setup is done. A phone
may leave it by itself once the light bar joins the home Wi-Fi, because the hotspot has no internet and the
phone knows the home network. Thus the Wi-Fi step also tells the user to rejoin the home Wi-Fi. The user can
continue at the hostname or the new IP address. A setup page that opens while the light bar is already on
Wi-Fi resumes at the printer step. A Join with unchanged settings sends the retry command. HA bar discovery
is optional and does not block direct printer setup.

A failed join of a network with a password reopens the join form with the network name and password kept, the
focus on the password field, and the error under it. A wrong password reads `Wrong password. Check it and join again.`
and lists the 2.4 GHz and password checks. A failed join of an open network shows the error note with
**Pick again**. The form that reopens after a failure shows no **Saved** placeholder and no keep hint, and an
empty password asks for the password. A refused access code on Setup and Status, that error note, the timeout note,
and the offline printer note each offer a collapsed **What to check** disclosure after their text or action. It
lists the 2.4 GHz, password, and router checks that apply to a Wi-Fi failure; the code and LAN access checks for a
refused access code; and the printer, fixed-address, and LAN access checks for an offline printer.

### Advanced and preview

The header **Advanced** switch shows troubleshooting details and rare settings. These are the source row and
the relay rule on Status, the HA base topic and source row, the printer connection details, the LED strip
section, the hotspot address, firmware details, the other app slot row, and the event log. Normal controls stay
visible. No essential setup depends on Advanced.

Live preview has two parts: a browser strip preview and an explicit **Preview on device** action. Device preview lasts 15 seconds and has a Stop action in the Beacon and in Now showing. A new job or live error cancels it. The preview command never writes settings or publishes a fake printer state to HA.

Use `/api/info`, `/api/state`, `/api/settings`, and `/api/command` as the small HTTP interface. Preview is a command. `/ws` sends confirmed state changes and preview results. Settings requests validate the complete change before applying it. API paths return JSON errors, not captive redirects. Browser reconnect starts with a full snapshot. The exact contract is in [`API.md`](API.md).

Keep all assets local. Forms need labels, visible connection/save results, and usable keyboard and touch controls. Firmware includes the current LED frame in each state message, but a changed frame alone sends no message. It does not stream every rendered frame.

The chosen look is option A (Beacon) as the default. It adds option B's print lifecycle diagram. The 2026-11-02 restyle replaced option C's warm color and serif type with a cool neutral system. This document defines behavior, not visual design. The visual system, with its tokens, type, components, and copy rules, is in [`../.interface-design/system.md`](../.interface-design/system.md).

## 11. Risks and open questions

These risks apply to `status`. The Jetpack gaps are in `products/jetpack_v2/README.md`.

Ranked by their effect on implementation:

1. **Printer firmware behavior, high.** Report sizes, LAN-mode requirements, and concurrent clients vary. Verify a complete print and reconnect on the owner's P-series firmware. The HA data option reduces dependence on another printer connection.
2. **First boot on the stock bootloader, medium.** The layout and USB recovery are confirmed. The stock bootloader very likely has no rollback, so a crashing first build needs a USB restore. Test the first build on the unit with the USB cable at hand.
3. **LED hardware and power, medium.** V1 channel order and actual current remain unverified. Count is 25 by owner measurement. Check color order and supply before release.
4. **Peak RAM and RMT behavior. Medium.** Large reports, TLS reconnect, two browsers, and OTA can overlap.
   Verify bounded parsing and heap headroom. C3 RMT has no DMA, so check flicker under Wi-Fi load.
   ([RMT limitations][rmt])
5. **Music. Low.** On the owner's unit, loud music peaked at about -12 dBFS with no clipping. Beats came at
   about 2.4 per second on 120–150 BPM music. Other rooms and speakers are not measured. The first window
   after boot measured a 5% low capture rate under Wi-Fi and TLS start-up load. Thus the analysis tolerates
   missed blocks.
6. **WLED DDP output color. Low.** WLED source (release `v16.0.1`, `main` at `6ee67de`) applies gamma 2.2 to
   every pixel in `WS2812FX::show()` before its outputs. The DDP output sends those values unchanged, scaled
   by the WLED brightness. That matches the local gamma 2.2, so a stream skips the local gamma. Limits: with
   "Color Gamma correction" off in WLED, a stream looks washed out. When WLED relays another realtime sender,
   its default `no-gc` setting skips its gamma. On `main` after `v16.0.1`, ESP8266 builds with
   `WLED_DISABLE_GLOBAL_PIXELBUFFER` skip that gamma step. WLED brightness and the bar master brightness both
   scale a stream. The look on real LEDs is not verified. ([WLED show()][wled-show], [WLED DDP output][wled-ddp])

## 12. Decisions (decided 2026-10-10 and 2026-10-11)

1. **Printer-data approach: decided as C**, with Bambu LAN as the default and HA input available in Advanced. A and B stay as recorded alternatives.
2. **Music mode: decided as next phase**, then added in 0.2.0. Its codec driver, level method, and error precedence were decided on 2026-11-03 (section 7).
3. **UI: decided as option A (Beacon).** It is the default look. It adds option B's lifecycle diagram. Color and type follow [`../.interface-design/system.md`](../.interface-design/system.md) since 2026-11-02.
4. **LED count: decided as 25**, counted by the owner. Channel order confirmed as GRB on 2026-11-01.
5. **First boot: decided as this firmware's defaults.** No stock settings import. Stock `app_nvs` stays untouched.
6. **Printer address: decided as automatic follow, default on.** SSDP on UDP 2021 tracks the bound printer's IP. Off means a fixed IP.

The remaining items are hardware checks or implementation measurements, not preference questions.

## 13. Sources

Local V1 evidence: [hardware.md](hardware.md). External references supplied patterns and API facts, not V1 hardware proof.

- [BIGTREETECH Panda Status manual][manual].
- [DragonBreath Bambu client][db-bambu], [parser rules][db-parser], [integration plan][db-plan], and [source ownership][db-source].
- [DragonBreath HA adapter][db-ha] and [install/revert history][db-changelog].
- [PandaStatusOS architecture and concurrency lessons][pso-arch]. P2-specific hardware values were not transferred.
- [Bambu LAN protocol observations][bambu-protocol], [Bambu 2025 authorization announcement][bambu-auth], and [printer network ports][bambu-ports].
- [HA Bambu entities][ha-bambu] and [HMS severity mapping][hms-levels].
- [Home Assistant MQTT discovery][ha-mqtt] and [MQTT JSON light][ha-light].
- [ESP32-C3 datasheet][chip], [ESP-IDF releases][idf-releases], [support roadmap][idf-roadmap], [MQTT API][mqtt-idf], [HTTP server][http-idf], and [OTA API][idf-ota].
- [Espressif LED strip component][led-component], [RMT guidance][rmt], [JSON parser][json-parser], [static parser implementation][json-static], and [mDNS component][mdns-component].
- [Preact][preact], [htm][htm], [petite-vue][petite], [Alpine][alpine], [Svelte][svelte], and [Lit][lit].
- [Adafruit gamma correction][gamma] and [NeoPixel power estimates][power].

[manual]: https://github.com/bigtreetech/docs/blob/master/docs/Panda_Status.md
[db-bambu]: https://github.com/justinh-rahb/dragon-core/blob/v0.35.2/components/dc_bambu/dc_bambu.c
[db-parser]: https://github.com/justinh-rahb/dragon-core/blob/v0.35.2/components/dc_bambu/include/dc_bambu_parse.h
[db-plan]: https://github.com/fbriceno97/DragonBreath/blob/main/plans/control-source-bambu-ha.md
[db-source]: https://github.com/fbriceno97/DragonBreath/blob/main/docs/control-source.md
[wled-show]: https://github.com/wled/WLED/blob/6ee67dec94f3cd3fb2b85b81abb9de380b924c48/wled00/FX_fcn.cpp#L1910-L1977
[wled-ddp]: https://github.com/wled/WLED/blob/6ee67dec94f3cd3fb2b85b81abb9de380b924c48/wled00/udp.cpp#L817-L820
[db-ha]: https://github.com/fbriceno97/DragonBreath/blob/71fe267d6700db8e96de07c9c7ef657a641431e1/components/pb_ha/pb_ha.c
[db-discovery]: https://github.com/justinh-rahb/dragon-core/blob/v0.35.2/components/dc_bambu/dc_bambu_discovery.c
[bambu-ports]: https://wiki.bambulab.com/en/general/printer-network-ports
[db-changelog]: https://github.com/fbriceno97/DragonBreath/blob/71fe267d6700db8e96de07c9c7ef657a641431e1/CHANGELOG.md
[pso-arch]: https://github.com/jeremykenedy/PandaStatusOS/blob/42809e68c594992ffd0bc9a5c9961aa0118aac15/docs/ARCHITECTURE.md
[bambu-protocol]: https://github.com/sksat/bambu-rs/blob/main/docs/protocol.md
[bambu-auth]: https://blog.bambulab.com/firmware-update-introducing-new-authorization-control-system-2/
[ha-bambu]: https://github.com/greghesp/ha-bambulab/blob/main/docs/entities.mdx
[hms-levels]: https://github.com/greghesp/ha-bambulab/blob/main/custom_components/bambu_lab/pybambu/const.py
[ha-mqtt]: https://www.home-assistant.io/integrations/mqtt/
[ha-light]: https://www.home-assistant.io/integrations/light.mqtt/#json-schema
[chip]: https://documentation.espressif.com/esp32-c3_datasheet_en.pdf
[idf-releases]: https://github.com/espressif/esp-idf/releases
[idf-roadmap]: https://github.com/espressif/esp-idf/blob/master/ROADMAP.md
[mqtt-idf]: https://docs.espressif.com/projects/esp-mqtt/en/latest/esp32/
[http-idf]: https://docs.espressif.com/projects/esp-idf/en/v5.5.5/esp32c3/api-reference/protocols/esp_http_server.html
[idf-ota]: https://docs.espressif.com/projects/esp-idf/en/v5.5/esp32c3/api-reference/system/ota.html
[idf-boot]: https://docs.espressif.com/projects/esp-idf/en/stable/esp32c3/api-guides/bootloader.html#bootloader-compatibility
[led-component]: https://components.espressif.com/components/espressif/led_strip/versions/3.1.0~1/readme
[rmt]: https://docs.espressif.com/projects/esp-faq/en/latest/software-framework/peripherals/rmt.html
[json-parser]: https://components.espressif.com/components/espressif/json_parser/versions/2.0.0/readme
[json-static]: https://github.com/espressif/idf-extra-components/blob/d7f20c44fbc89f893e11ce9f439413fcdca0f5e9/json_parser/src/json_parser.c
[mdns-component]: https://components.espressif.com/components/espressif/mdns/versions/1.14.0/readme
[preact]: https://github.com/preactjs/preact-www/blob/master/content/en/guide/v10/getting-started.md
[htm]: https://github.com/developit/htm/blob/master/README.md
[petite]: https://github.com/vuejs/petite-vue/blob/main/README.md
[alpine]: https://alpinejs.dev/
[svelte]: https://svelte.dev/docs/svelte/overview
[lit]: https://lit.dev/docs/
[gamma]: https://learn.adafruit.com/led-tricks-gamma-correction/the-quick-fix
[power]: https://learn.adafruit.com/adafruit-neopixel-uberguide/powering-neopixels
[cylon-helmet]: http://cylon-knight.com/helmet.htm
