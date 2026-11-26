<!--
SPDX-FileCopyrightText: 2026 Jonathan Bradshaw
SPDX-License-Identifier: GPL-3.0-or-later
-->

# UI review and redesign options

This review covers the device UI of the three product families outside the setup wizard. It proposes a direction that orders each page by user task and shows physical state with SVG and modern CSS. The direction stays inside the current Preact framework, bundle limits, and hardware. The mockups in this directory show three hero options per family over one shared state model.

Open [`index.html`](index.html) from this directory (for example with `python3 -m http.server`). Each mockup has a harness bar to change the option, the scenario, the frame width, the theme, and motion.

This is a design exploration. The firmware does not embed these files, and no product code changed.

## Method and evidence

- **Current UI.** Built with `bun run build` and served by `ui/devserver.py`. Captured with headless Chromium 155 at 390 × 844 and 1280 px, light and dark. Products: `status`, `jetpack`, `pwr`, `breath`. Scenarios: printing, printer offline, PWR relay on, `tripped`, Breath `auto-heating`, `fault-sensor_open`, `dry-running`.
- **Bundles at `HEAD` (`ui/pack.cjs` output):** light 86.5 KiB, power 60.5 KiB, heater 71.5 KiB. The limit is 96 KiB per family. Headroom: light 9.5 KiB, power 35.5 KiB, heater 24.5 KiB.
- **Hardware facts used for the pictures.**
  - Panda Status bar: 25 LEDs, mounted on the front of the heated bed (BTT docs, `Panda_Status.md`).
  - Jetpack V2: toolhead front cover with a 12-LED ring and a 4-LED logo (`docs/hardware-jetpack-v2.md`).
  - PWR: front ports in the order USB-C, USB2, USB1, with the C13 output cable at the back left (owner photo, `.plans/ui-redesign-phase-0-2-plan.md`). One status LED and a Bind key (`docs/hardware-pwr.md`).
  - Breath: four keys, left to right Auto, On, Dry, Power. Their lights are green, yellow, blue, and red (owner bench test 2026-11-21, `docs/hardware-breath.md`). 300 W PTC heater, HEPA and carbon filters (BTT docs).
- **Platform guidance.** `modern-web-guidance` guides `switch`, `slider`, `progress`, `progress-ring`, `component-specific-light-dark-theme`, `icons`, `motion`, `size-aware-styling`, `same-document-transitions`, `animate-to-intrinsic-sizes`, `accordion`, `interest-triggered-tooltips`, `anchor-positioning-tab-underline`, `dark-mode`, `color`, `contrast-color`, `visual-effects`, `form-factor-adaptation`, `scoped-component-transitions`, and `css`.

## Findings on the current UI

Severity: **high** blocks or delays a task that has consequences, **medium** slows a frequent task or misleads, **low** is polish.

### All families

| # | Severity | Finding | Evidence |
|---|---|---|---|
| S1 | High | Pages follow firmware feature groups, not user tasks. Setup controls (protection limits, Touch pairing, the lifecycle editor) sit on the pages that users open to check or act. | PWR, Status, and Heater main pages, 390 px |
| S2 | Medium | The current state of a value is not separated from its last known value. With the printer offline, Status shows "Hotend 220 °C, target 220 °C" at full emphasis. | Status, `--link offline`, 390 px |
| S3 | Medium | The same message shows twice. A Breath fault prints its title, body, and a Turn off button in the note and again in the hero. The Status offline note repeats "breathes magenta" in the hero. | Breath `fault-sensor_open` and Status `--link offline`, 390 px |
| S4 | Medium | Long prose describes state that a picture or a chip can show. Example from the Heater page: "That device holds the printer connection · relay signal −54 dBm · this device −55 dBm · last update 2 s ago · sends material data". | Breath `auto-heating` and Status printing, 390 px |
| S5 | Low | On a phone the Beacon (89 px, sticky) and the tab bar (70 px, fixed) stay on every page. Together they keep 159 px, 19% of an 844 px screen. | DOM measurement, 390 × 844 |
| S6 | Low | The header device dot is 10 px and is the only place that mirrors the device light. Its meaning is available only as a `title`. | `BrandMark.tsx` |

### Light family (Status, Jetpack)

| # | Severity | Finding |
|---|---|---|
| L1 | Medium | The Status page holds the print lifecycle editor (seven state cards, about 650 px on a phone). Editing the look is a Lights task. The Status page is for a glance and quick control. |
| L2 | Medium | The light depiction and the print progress are separate. The bar "fills with progress" in the Beacon, and a second progress bar fills in the hero, with no visual link. |
| L3 | Medium | On Jetpack, the 12-LED ring, the hero of the product, is drawn about 60 px wide beside the caption. |
| L4 | Medium | Customize printer lights scrolls the state chips sideways and cuts them at both edges at 390 px, so some states are not visible. Effects are a `select` of 10 effects (13 on Jetpack) with no preview, although the preview engine (`lib/fx.ts`) exists. |
| L5 | Low | The caption uses effect jargon ("Solid, fills with progress") where the picture could show it. |

### Power family (PWR)

| # | Severity | Finding |
|---|---|---|
| P1 | **High** | Emergency off sits at the bottom of the Protection group. On a 390 px phone it is 2,535 px down a 3,051 px page, about three screens of scrolling. An action for a hazard must be reachable at once from any position. |
| P2 | High | Auto power-off exposes the raw model: a gate switch, Touch limits, a state line, a duration field in seconds, and three buttons. The countdown is the most visible part of the task, but it is one line of text. |
| P3 | Medium | Protection limits are four number fields with no view of the load they limit. Peak and 1 min average are text under the fields. |
| P4 | Medium | The faceplate tiles read "Relay", an engineering term, for the printer outlet. They do not look like the ports they control. |
| P5 | Low | Panda Touch status uses jargon ("Last message no update yet · Channel -, Wi-Fi channel 6"). |

### Heater family (Breath)

| # | Severity | Finding |
|---|---|---|
| H1 | Medium | The hero says "Heating" while the facts say "Heater ● Off". Both are true (the element cycles to hold the target), but together they read as a contradiction. |
| H2 | Medium | In a fault, the temperature slot shows "Unavailable" in the hero number type, the largest text on the page. |
| H3 | Medium | Auto mode is a chain of rules, shown as two sentences. A bed above 30 °C filters, a bed above 70 °C heats, the material sets the target, and the maximum caps it. Users cannot see why the unit heats or waits. |
| H4 | Low | The key strip mirrors the red Power light of the unit while it runs. On a screen, a red light next to normal state reads as an error. |

## Proposed direction

1. **Order each page by task.** Top to bottom:
   - Prompts that need action (faults, trips, a due filter).
   - Now: the picture, the reading, and the controls of that picture.
   - This session: the countdown, the drying timer, or the print facts.
   - Investigate: graphs and usage.
   - Status rows that open the Settings group that changes them.

   Setup tasks (limits, pairing, triggers, the lifecycle editor) move to Settings or Lights.
2. **Keep the stop action for a hazard in the header on every screen.** PWR gets Emergency off. Breath gets Turn off.
3. **Show physical state with a device twin.** An SVG or HTML picture mirrors what the unit shows. It shows LEDs with their real blink patterns and energized ports. It also shows current flow, heat, airflow, and the bed position. The picture is a status display first. Where the unit has a control (Breath keys, PWR outputs), the same control works on the picture or beside it.
4. **Separate live values from last known values.** Values that the device has not refreshed are muted, hatched, or labeled "Last known".
5. **Show each fact once.** A prompt states the problem and its action. The hero shows the state word only.
6. **Use the platform with fallbacks.** Every feature below degrades to a working static UI. The floor is Safari 17.5, Chrome 123, and Firefox 120, the current `cssTarget`.

### Emergency off: interaction decision

The PWR Emergency off moves to the header on every screen. The first press arms it for 3 s and shows "Press again" with a draining bar. The second press acts. A blur or the timeout disarms it. An assertive live region tells screen reader users to press again.

- **Reason.** Mainsail and Fluidd put e-stop in the top bar and act on one press by default. Each has an optional confirm, off by default (`confirmOnEmergencyStop`, `confirmOnEstop`). A Fluidd user report describes a fat-fingered e-stop during a 12-hour print. Arm-then-act keeps the stop under one second without a modal. A stray tap does nothing.
- **Alternatives.** One press acts (fastest, accidental stops possible). One press opens the existing confirm dialog (two steps, modal, slowest).
- **Breath Turn off.** One press acts. Switching a heater off is always the safe direction.

## Options per family

Costs are measured on the mockup markup and CSS of each option: comments stripped, whitespace collapsed, gzip -9, standalone. A standalone fragment compresses worse than inside the bundle, so these are upper bounds. The render logic is extra.

### Light (Status and Jetpack)

| Option | What it shows | Cost | Fit |
|---|---|---|---|
| A · Printer twin | Printer front with the bar on the bed front. The bed lowers and the part rises with the layer. The light spills into the chamber, and the nozzle and bed glow. Jetpack: a loupe on the toolhead with the ring and logo. | 1.3 KiB | Explains where the light is and what the print does in one picture. Largest option for the tightest bundle. |
| B · Light instrument | Full-width bar with a ruler of one tick per LED, so the fill lines up with the percentage. Lifecycle rail with the current state. Jetpack: large ring with an outer progress arc. | 1.2 KiB | Smallest step from the current Beacon. Printer not drawn. |
| C · Ambient | The page takes the light color. A large percentage, and the live frame as a slim strip. | 0.5 KiB | Wall tablet use. Tinted colors need a contrast check per theme. |

The Lights screen (one design for all options) replaces the sideways chip row with a wrapping state grid. It replaces the effect `select` with tiles that preview each effect, and adds color swatches (0.9 KiB).

### Power (PWR)

| Option | What it shows | Cost | Fit |
|---|---|---|---|
| A · Device twin | The PWR between the wall and the printer. The status light blinks in its real pattern, current flows faster at higher load, and USB ports light. The outputs list sits directly under it, and hover or focus outlines the port. | 2.0 KiB | Most recognizable. Port order follows the unit. Body and key position are illustrative. |
| B · Energy flow | Mains → PWR → outputs as an HTML map. The output nodes are the switches. Wires flow only while they carry the metered load. | 1.1 KiB | Cheapest. Shows which output is metered. Device shape not shown. |
| C · Gauge and rocker | 240° gauge with ticks for the configured limits, colored by load. A physical I/O rocker for the AC output. | 1.4 KiB | Best quick glance. Limits are visible where the load is shown. |

Shared by all options:

- **Flip countdown (2.5 KiB, including its script).** Split-flap digits for hours, minutes, and seconds. Only a changed digit folds. The digits turn amber in the last minute and dim while idle. "Requires Auto power-off" shows when the countdown cannot tick. The end time is a clock time ("AC output off at 4:04 PM"). Presets replace the seconds field. A `role=timer` text carries the value for screen readers, and the digits swap without motion.
- **Header stop (0.7 KiB).**

### Heater (Breath)

| Option | What it shows | Cost | Fit |
|---|---|---|---|
| A · Device twin | The unit with its four keys as real buttons that show the `leds` values, blink patterns included. The blower turns, the element glows with its temperature, and the air rises warm or cool. | 1.6 KiB | Page and unit read the same. Body and grille are illustrative. |
| B · Thermostat dial | 270° dial from cool to warm, a knob at the target, and a stepper for the target of the mode. In Dry, an inner ring shows the drying time. | 1.4 KiB | Familiar model with one control surface. Keys not drawn. |
| C · Chamber cutaway | Printer chamber with the unit inside, a warm layer that rises toward the target, and the air loop through the filter. | 1.1 KiB | Best explanation of Auto. |

Shared by all options:

- **Auto rule scale (0.5 KiB).** The bed temperature against the filter and heat triggers, which answers H3.
- **Heater chip.** It shows "Heater 44% of 2 min" while the unit heats, which answers H1.
- **Prompts.** A fault prompt shows once at the top (S3). A due filter becomes a prompt with its reset action.

## Platform features and fallbacks

| Feature | Use | Fallback in the mockups |
|---|---|---|
| Container queries (`container: app`) | Phone and desktop layouts follow the app width, not the viewport | Widely available. None needed. |
| `light-dark()` with `color-scheme` | Tokens. The device stage forces `color-scheme: dark` and sets its text color again. | `@supports not` block with a light palette and a `prefers-color-scheme: dark` palette |
| `@property` registered numbers | Gauge, dial, ring, and progress values ease between readings | The value jumps without easing |
| Anchor positioning with `anchor-scope` | Segmented control pill follows the checked option | The checked label paints its own background |
| `:has()` | A control outlines its port on the twin. Selected cards. | Baseline since 2023 |
| `details` with `::details-content` and `interpolate-size` | Settings groups open with an animated height | Groups open at once (Firefox, Safari) |
| View transitions | Option, scenario, and screen changes cross-fade | Instant update. Off under reduced motion. |
| `popover` and `dialog closedby` | Toggletips and the confirm dialog | `beforetoggle` switches `hint` to `auto`. `Esc` still closes the dialog. |
| `animation-timeline: scroll()` | Light option C shrinks the number on scroll | Behind `@supports`. Static number. |
| `field-sizing: content` | Stepper fields fit their value | Fixed width |
| `prefers-reduced-motion` and the harness Motion switch | All decorative motion is opt-in | Blinking LEDs show a ring or an outline instead. Flip digits swap. |

All motion stays at or below 2 flashes per second. The fastest are the PWR `bind` and Breath `blink2` patterns at 0.5 s.

## Risks and open questions

- **Picture accuracy.**
  - The PWR port order and the Breath key order and colors come from owner evidence.
  - The PWR body, the Bind key position, and the Breath housing and grille are drawn, not measured. Mark them illustrative until a photo confirms them.
  - The PWR LED color order is still marked unverified in `pwr_indicator_logic.h`.
- **Breath key light meaning.** `blink1` and `blink2` come from `h.leds`. The mockup uses `blink1` for a slow blink and `blink2` for a fast blink. Which firmware state uses which pattern was not checked.
- **Budget.** Each light option fits the 9.5 KiB headroom. The render logic and the Lights tiles are extra. An implementation plan needs a measured build after each step.
- **Accessibility.**
  - The mockups use native controls, `aria-pressed`, `role=switch`, `role=timer`, and visible focus.
  - Screen reader and forced-colors testing were not done.
  - Light option C tints the page with the light color. It needs a contrast check per theme color.
- **Copy.** Mockup strings follow the project copy rules. New strings need `zh` entries and a review before they ship.

## Recommendation

1. **Task order first, in every family.** It answers P1, P2, L1, S1, and S3. It costs little and does not depend on the option choice.
   - Move PWR Emergency off to the header.
   - Move protection limits and Touch pairing to Settings.
   - Move the lifecycle editor to Lights.
2. **Pick one hero per family.**
   - **Power A** with the flip countdown. The twin makes ports and the status light concrete, and power has the most headroom.
   - **Heater A** with the Auto rule scale: the keys are the controls of the unit.
   - **Light B**: the closest step from the current Beacon at the lowest cost in the tightest bundle. Revisit A when the light bundle has room.

The next step is a phased implementation plan, beginning with the task order and the header stop. Ordering the pages first carries the least risk, because it moves existing controls without new rendering.
