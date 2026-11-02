# Panda Status web UI mockup

This is a static mockup of the web page that the new Panda Status V1 firmware will serve. It replaces the three earlier options (A Beacon, B Workbench, C Field guide) with one revised design. The design follows the user decisions in [`../DESIGN.md`](../DESIGN.md): approach C (a selectable printer-data source), no music mode in the first release, and UI option A with parts of B and C. The 2026-10-11 update adds the printer-address switch, sets the LED count to the V1 value of 25, and has no import of the stock firmware's settings.

`panda-status.html` is one self-contained file with inline CSS, inline JavaScript and an inline SVG icon sprite. It makes no network requests, so it also works on the captive portal. Open `index.html` or `panda-status.html` from disk or from any static server.

## Files

| Path | Content |
|---|---|
| `index.html` | Opens the mockup, with two thumbnails |
| `panda-status.html` | The revised mockup (build output) |
| `screenshots/` | PNG screenshots at 375 px and 1280 px CSS width (device scale factor 1.25) |
| `src/panda-status.html` | Page source with the markers `<!--@ICONS-->` and `/*@SHARED*/` |
| `src/shared.js` | Mock data, LED engine, data source, preview pin, theme, Advanced switch and helpers |
| `src/build.py` | Inlines `shared.js` and the used Lucide icons into `panda-status.html` |

To rebuild after an edit in `src/`, run `python3 src/build.py <path to lucide-static icons>`. The default icon path is `/tmp/lucide/package/icons`. The script prints the raw and gzip size.

## Mockup controls

A dashed **Mockup controls** box is at the bottom of the page. It is a review aid and is not part of the device UI. Use it to show these conditions:

- Printer: printing, preparing, paused, finished, idle, printer error, printer offline, wrong access code, and no printer set up.
- Printer data: Printer directly, Home Assistant, or None (manual lights).
- Home Assistant: connected, not set up, and broker not reachable.
- **Printer got a new IP**: a button that simulates a new printer address from the router. See [Printer address](#printer-address).
- First-use setup.

Settings persist in `localStorage` with the `ps-` prefix. The printer address and the switch use `ps-pip` and `ps-pauto`. Clear site data to start over.

## Chosen direction

A phone app that you use next to the printer. A drawn copy of the physical bar is at the top of every screen, and its glow spills onto the page in the color that the LEDs show. The page uses quiet, slightly warm workshop neutrals, so the LEDs stay the main source of color.

| From | What the revised mockup uses |
|---|---|
| A, Beacon (base) | Layout, navigation (bottom tabs on a phone, header tabs on a desktop), the Beacon light bar and glow, the caption under the bar, the preview pill, the setup flow that fills the bar step by step, the light test, the four theme cards with mini strips, plain-language notes, and the Advanced switch |
| B, Workbench | The print lifecycle diagram: Idle → Preparing → Printing → Finished, with Paused and Error as branches of Printing. It shows a NOW marker and a progress line, and it selects the state to edit |
| C, Field guide (subtle) | Warmer neutral surfaces and text, one ember accent, a serif heading face from the system stack, calmer heading weights, and sentence-case group labels |

Changes from option A:

- The main column is 880 px wide, the same as the light bar, which reduces the empty space on a 1280 px screen.
- On the Lights page in Advanced mode, the lifecycle diagram and one editor replace the list of expanding state rows.
- The Printer/Music switch and the music sensitivity slider are removed.
- The printer-data source choice is added in setup step 3, in a Printer data group on the Device page (Advanced), in a row on the Status page (Advanced), and in a row on the Home Assistant page (Advanced).

## Signature elements

**The Beacon.** A drawn light bar with a dark housing, a frosted highlight and a glow. It appears in these places:

1. The sticky header on every screen shows the live LEDs and a caption, for example "Printing · Solid, fills with progress".
2. The page glow and the brand dot take the average LED color.
3. Each theme card and each lifecycle node has a live mini strip.
4. A dashed preview pill with a countdown and a Stop button is attached to the bar.
5. During setup, the bar fills one segment for each step. In step 4 it plays each state for the light test.

**The print lifecycle diagram.** It appears in these places:

1. Status, Advanced on: a read-only list with a NOW marker on the current state and a progress line under Printing.
2. Lights, Advanced on: each node is a button that selects the state for the editor below. The node that is being previewed gets a dashed ember outline.

The layout adapts to the width of its panel with a container query:

- Below 560 px (phones): a vertical spine Idle → Preparing → Printing → Finished. Paused and Error sit to the right of Printing, joined by a dashed branch line.
- From 560 px: one row of four nodes. Paused and Error sit under Printing, joined by a dashed fork.

Paused and Error have dashed borders. Each has the hidden text ", can happen while printing" for screen readers.

## Design tokens

### Palette

All colors use `light-dark()`. The warmth is low in chroma, so the page reads as neutral gray with a hint of warmth, not beige.

| Token | Light | Dark | Use |
|---|---|---|---|
| `--chassis` | `#f6f4f1` | `#121110` | Page background |
| `--panel` | `#fffefc` | `#1b1a18` | Panels, cards, nodes |
| `--well` | `#efece7` | `#0c0b0a` | Inputs, tracks, selected rows |
| `--ink` | `#1f1c19` | `#f2efea` | Primary text, selection ring |
| `--ink-2` | `#4a453f` | `#cfc9c1` | Secondary text, labels |
| `--ink-3` | `#655e56` | `#a59e95` | Hints, group labels, metadata |
| `--ink-4` | `#958d83` | `#6c665f` | Decoration only, never text |
| `--seam`, `--seam-2` | `rgb(60 44 30/.11)`, `/.22` | `rgb(255 240 225/.08)`, `/.17` | Borders and dividers |
| `--ember` | `#b2461b` | `#ff9d66` | The one accent: primary buttons, switches, sliders, focus ring, step number, NOW marker, preview outline |
| `--ember-soft` | `#fbece3` | `#2e1c13` | NOW tag background, current-node halo |
| `--ok`, `--warn`, `--bad` | `#1c7646`, `#8a5300`, `#b42318` | `#64d394`, `#f2b84b`, `#ff8a80` | Status dots and notes, with matching `-bg` tints |
| `--glow` | set at run time | set at run time | Average LED color for the bar glow and brand dot |

### Type

| Token | Stack | Use |
|---|---|---|
| `--face` | `system-ui`, `-apple-system`, `Segoe UI`, Roboto, Noto Sans, PingFang SC, Microsoft YaHei | Body 15/1.5, weight 400. Labels 13 px, weight 600 |
| `--face-head` | `ui-serif`, New York, Iowan Old Style, Charter, Palatino Linotype, Noto Serif, Georgia, Songti SC | Brand, screen titles (26 px), the hero state word (30 px), setup titles (28 px), theme names, dialog titles. Weight 500 |
| `--face-num` | `ui-rounded`, then `system-ui` | Big numbers: progress 54 px and facts 20 px, weight 600, tabular figures |
| `--mono` | `ui-monospace`, SF Mono, Menlo, Consolas | Serial numbers, IP addresses, topics, the automation, the log |

The letter spacing is 0 everywhere. Spacing uses a 4 px base (4, 8, 12, 16, 24). Panels have 8 px corners. Buttons, switches and segmented controls are pills. Depth is a 1 px seam ring plus a very soft lift in light mode.

## Music placeholder

The first release has no music mode. The Lights page has one quiet line under the brightness panel: "Music mode, where the bar reacts to sound, comes in a later update." It has a small audio-lines icon. There are no disabled controls.

Music mode can be added later in the same place. It can be a "The bar follows: Printer / Music" segmented control in the top Lights panel, with a sensitivity slider in Advanced → Bar. The LED engine in `shared.js` no longer has a music effect. `liveCfg()` is the single place where a new mode chooses what the bar shows.

## Printer data source

The choice has three options. Each option has a short note:

| Option | Note in the UI | Result |
|---|---|---|
| Printer directly (recommended) | The light bar talks to your Bambu Lab printer on your Wi-Fi. You need the access code. | Default. Setup shows the printer search and the access code form. |
| Home Assistant | Home Assistant already watches your printer and passes its status on. Needs a small automation. | Setup shows broker fields, help text, and a "Show the automation" section with a YAML automation and a Copy button. Connect waits for the first status. |
| None (manual lights) | The bar does not follow a printer. You pick one light. | Status shows "Your light is on". Lights shows a "Your light" editor (effect, color, speed) and hides themes and states. |

Places:

- Setup step 3 shows the choice above the printer list. The default path stays the same as in option A: printer search, select, access code, connect.
- The Device page has a **Printer** group that changes with the source. In Advanced mode, a **Printer data** group shows the choice and its technical details: the MQTT connection for the direct source, or the topic `pandastatus/printer/input` and the 60-second freshness rule for the Home Assistant source.
- The Status page (Advanced) shows the source and the age of the last status.
- The Home Assistant page (Advanced) shows whether Home Assistant also supplies the printer status. The Home Assistant bar controls and discovery work with every source.

The automation sends the payload from `DESIGN.md` section 6 when the print status changes and every 30 seconds. The entity names `sensor.p1s_*` are placeholders. The UI tells the user to replace them.

## Printer address

The switch **Find the printer address automatically** is on by default. Its help line is "Recommended if your router can give the printer a new address." It applies to the direct printer source only.

| Switch | Printer IP address field | Firmware behavior shown |
|---|---|---|
| On (default) | Read-only, with a dashed border. It shows the current address and the note "Updated from the printer's announcements." | The light bar listens for the printer's SSDP announcements (UDP 2021). When the bound serial announces a new IP, it saves the IP and reconnects. |
| Off | Editable. The note is "Fixed. The light bar always uses this address." On the Device page a **Save** button appears. | The light bar never changes the address. |

Places:

- **Setup step 3, "Enter the details yourself" path.** The switch is under the serial number. When it is on, the IP field is empty with the placeholder "Found automatically", and the user does not type it. When it is off, the IP is required and checked as four numbers with dots. When the user picks the printer from the list, discovery fills in the IP and the switch is not shown.
- **Device → Printer.** The switch and the IP field are between the printer name and the Change printer button. The row under the name shows the model and serial. Turning the switch on or off adds a log line.

The address appears in the Status printer row, the setup printer list, the Device → Printer data connection row (Advanced) and the settings export.

**Mock event.** The **Printer got a new IP** button in the mockup controls moves the printer between `192.168.1.42` and `192.168.1.63`. The example uses `.63`, not `.57`, because `.57` is the light bar's own Wi-Fi address in the mock data.

- Switch on: the IP changes everywhere, the Status page shows a green note "Your printer moved to 192.168.1.63. The light bar followed it." with a dismiss button, and the log gets three lines: the announcement, the saved address, and the new connection. On another page, a toast shows the same text. If the printer was offline, it comes back online.
- Switch off: the address stays. The printer goes offline, the log gets a warning line "No reply from 192.168.1.42:8883. The address is fixed", and the offline note adds: "If its address changed, enter the new one in Printer settings, or turn on Find the printer address automatically."
- Source Home Assistant or None, or no printer set up: a toast says that the event has no effect.

## Feature coverage

| Feature | Where |
|---|---|
| Setup: language, Wi-Fi scan and join, printer-data source, printer discovery and bind (name, serial, IP, access code, manual entry with the printer-address switch), Home Assistant source with automation, light test with LED count, done | `#setup`, steps 1 to 5 |
| Status: printer name, address, link, state, progress, layer, time left, nozzle and bed, live bar, light on/off, "printer moved" note | `#status` |
| Status, Advanced: print lifecycle diagram with NOW marker, data source and age of the last status | `#status` with Advanced on |
| Lights simple: on/off, brightness, four themes (Classic, Calm, Party, Work light) | `#lights` |
| Lights advanced: lifecycle diagram as state picker; per-state effect, color, brightness and speed; progress fill and unlit color; Preview this state (15 s, countdown, Stop); reverse; turn off when idle; LED count (default 25, 1 to 100) | `#lights` with Advanced on |
| Manual light (source None) | `#lights` |
| Music mode | Later update. One hint on `#lights` |
| Home Assistant: broker address, port, user, password, discovery, discovery prefix (Advanced), status, entity list, printer-status row (Advanced) | `#ha` |
| Device: Wi-Fi, printer with the printer-address switch and IP field, printer-data source (Advanced), hotspot, hostname, language, light/dark/system theme, firmware upload, export and import of this firmware's own settings file, log (Advanced), restart, factory reset, run setup again. There is no import of the stock firmware's settings. | `#device` |
| Error states in plain language: printer offline (with a hint when the address is fixed), wrong access code, no printer set up, no status from Home Assistant, broker not reachable, Home Assistant not set up, discovery off, wrong access code length, Wi-Fi password missing, printer IP missing or not valid, printer refused the code in setup, no status from the automation in setup | Notes and inline messages |
| Loading states: Wi-Fi scan, printer search, connecting, waiting for the first Home Assistant status, firmware upload | Spinners and status text |
| Light and dark themes, English and Chinese switch (navigation labels only) | Header toggle, Device page |

## Mock data

- Printer `Workshop P1S` (P1S, `192.168.1.42`, serial `01P00A3B1234567`), printing, 47 %, layer 112 of 240, 1 h 23 min left, nozzle 220 °C, bed 60 °C. The mock event moves the printer to `192.168.1.63`. The light bar is at `192.168.1.57`.
- The LED count is 25, the V1 count from the owner. It is an Advanced setting from 1 to 100. Setup step 4 also shows it. The color channel order is not confirmed, and the mockup has no channel-order control yet.
- The LED engine renders the stock effects: static (shown as "Solid"), breathing, strobing, wave, marquee, color cycle and rainbow. Strobe is limited to 3 flashes per second (WCAG 2.3.1). With reduced motion, the bar shows one still frame.
- The theme follows the system by default. The header button switches to the opposite theme. The Device page has System, Light and Dark. A small inline script in the head prevents a flash of the wrong theme.

## Screenshots

All screenshots are in `screenshots/`. Each name has a `-375` and a `-1280` version. All 30 files were taken again on 2026-10-11, because the mockup controls box with the new button is in every screenshot. They were taken with reduced motion, so each one shows one still LED frame. For each screenshot, the viewport was made as tall as the page, so the phone tab bar is at the bottom of the image.

| Name | Content |
|---|---|
| `status` | Status, simple, light theme |
| `status-dark` | Status, simple, dark theme |
| `status-advanced` | Status, Advanced on, light theme, with the lifecycle diagram |
| `status-advanced-dark` | Status, Advanced on, dark theme |
| `lights-simple` | Lights, simple, with the music hint |
| `lights-advanced` | Lights, Advanced on, with the lifecycle diagram as state picker and the editor |
| `lights-manual` | Lights with the source None (manual lights) |
| `home-assistant` | Home Assistant, connected |
| `device-advanced` | Device, Advanced on, with the printer-address switch on and the Printer data group |
| `setup-printer` | Setup step 3 with the source choice and the printer list |
| `setup-printer-manual` | Setup step 3, "Enter the details yourself", with the printer-address switch on and the IP field read-only |
| `setup-printer-ha` | Setup step 3 with the Home Assistant source |
| `error-offline` | Status with the printer offline |
| `error-wrong-code` | Status with the wrong access code |
| `printer-ip-moved` | Status after the mock event with the switch on: the "Your printer moved to 192.168.1.63" note and the new IP in the printer row |

## Validation

All results are from headless Chromium, served from `127.0.0.1`.

### 2026-10-11 update

- **Console and network.** A script loaded the page at 375 px and at 1280 px with cleared storage. It did these steps:
  - Device: checked the switch default, turned it off, saved a wrong and a valid fixed IP, ran the mock event with the switch off, turned it on, ran the mock event again, opened Status and dismissed the note, and ran the event with the Home Assistant source.
  - Setup step 3: opened "Enter the details yourself", checked the switch default, turned it off, pressed Connect with no IP, then bound with a typed IP.
  - Took all 30 screenshots.

  Result: 0 page errors, 0 console warnings or errors, and 0 requests other than the HTML document and inline `data:` URIs.
- **Acceptance checks.** At both widths, the switch is on by default on the Device page and in setup. On: the IP field is read-only and shows the current address (`192.168.1.42` on the Device page, empty with "Found automatically" in setup). Off: the field is editable, and on the Device page the Save button shows. The mock event with the switch on changes the IP in the Status row, the Device field and the connection row, and adds three log lines. With the switch off, the address stays, the printer goes offline, and the log adds one warning line. A setup bind with the switch off saves the typed IP and the switch state.
- **Accessibility.** axe-core 4.13 in light and dark, at 375 px and 1280 px. Runs covered the Device page with the switch on, off, and off with an IP error; setup step 3 manual with the switch on and off; Status with the "printer moved" note; and Status offline with a fixed address. Result: 0 violations in 28 runs. The check includes WCAG AA color contrast.
- Not repeated in this update: the full setup run, the 9 × 3 scenario sweep and the 40-press keyboard check below.

### Earlier round

- **Console and network.** A script loaded the page at 375 px and at 1280 px. It did these steps:
  - Ran setup end to end with the direct source: language, Wi-Fi join, printer bind with an access code, light test, and done.
  - Ran setup step 3 again with the Home Assistant source (connect and wait for the first status) and with None.
  - Turned on Advanced, selected Paused in the Lights diagram, changed its effect, previewed it and stopped the preview.
  - Applied a theme, changed the LED count, and saved Home Assistant settings.
  - Changed the source on the Device page, opened and canceled the restart dialog, and toggled the color theme.
  - Went through all 9 printer scenarios with each of the 3 sources, and all 3 Home Assistant scenarios.

  Result: 0 page errors, 0 console warnings or errors, and 0 requests other than the HTML document and inline `data:` URIs.
- **Acceptance checks.** At both widths, the Status diagram (Advanced on) is visible with 6 nodes and NOW on Printing, and the Lights diagram is visible with 6 state buttons. Setup step 3 and Device → Printer data each show the three source options. The built file contains the word "music" once, in the hint, and no music or microphone control.
- **Accessibility.** axe-core 4.13 was run in light and dark. At 1280 px with Advanced on, the runs covered Status, Lights, Home Assistant, Device, setup step 3 with the direct source, setup step 3 with the Home Assistant source and the automation open, Lights with the manual source, and Device with the Home Assistant source. At 375 px, the runs covered printer offline, wrong access code, no printer, no status from Home Assistant, manual source, Lights, broker not reachable, and Home Assistant not set up. Result: 0 violations in 32 runs. The check includes WCAG AA color contrast.
- **Keyboard focus.** 40 Tab presses each on Status, Lights, Device (all with Advanced on) and setup step 3. Every focus stop matched `:focus-visible` and had a visible ember outline.

## Size

| Part | Raw | gzip -9 |
|---|---|---|
| `panda-status.html` | 102,712 bytes | 29,632 bytes (about 28.9 KiB) |
| Of that: CSS | 20,748 bytes | 5,886 bytes |
| Of that: `shared.js` | 16,679 bytes | 6,426 bytes |
| Of that: icon sprite (41 Lucide icons) | 7,837 bytes | 2,078 bytes |

The file is about 7 KB gzip larger than option A (22.2 KB). The increase comes from the lifecycle diagram, the source choice, the Home Assistant automation help, the manual light and the printer-address switch. The 2026-10-11 update added 6,984 bytes raw and 2,118 bytes gzip. A firmware build drops the mock data, the scenario list and the mockup controls.

## Known limits and risks

- The screenshot machine has no CJK font, so "中文" shows as empty boxes in the screenshots. Phones and desktops with CJK fonts render it.
- The serif heading face depends on the system. It is New York on Apple devices, Noto Serif or DejaVu Serif on Linux and Android, and Georgia or Palatino on Windows. The size and weight stay the same, but the letter shapes differ.
- The CSS uses `light-dark()` (Baseline 2024), `:has()` (Baseline 2023) and container queries (Baseline 2023). Captive-portal web views that are not up to date, for example iOS before 17.5, may not support them. The firmware build should add a plain light palette before the `light-dark()` tokens and a vertical diagram as the default without container queries.
- Native `<select>`, radio and `<input type="color">` controls are used on purpose. They are small, accessible, and work offline on phones.
- The Copy button uses the Clipboard API. On a plain `http://` device address the browser can block it. The button then selects the text so the user can copy it with the keyboard.
- The Home Assistant automation is an example. The real entity names and print-status values depend on the user's Bambu Lab integration. The firmware must map the values it accepts.
- The LED simulation is approximate. Real WS2812 brightness and gamma still need measurement on the device. The V1 count of 25 comes from the owner; the color channel order is not confirmed.
- The toast is centered at the bottom. On a 1280 px screen it can cover the mockup controls for about 2.6 s.
- The Chinese translation covers only the navigation labels.
