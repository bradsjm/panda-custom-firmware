<!--
SPDX-FileCopyrightText: 2026 Jonathan Bradshaw
SPDX-License-Identifier: GPL-3.0-or-later
-->

# UI review and redesign

This review covers the device UI of the three product families outside the setup wizard. It orders each page by user task and shows physical state in one hero picture per family. The design stays inside the current Preact framework, bundle limits, and hardware.

The chosen design of each family:

| Family | Design | Mockup |
|---|---|---|
| Light (Status, Jetpack) | Light instrument | [`light.html#o=b`](light.html#o=b&s=printing) |
| Power (PWR) | Energy flow | [`power.html#o=b`](power.html#o=b&s=print) |
| Heater (Breath) | Thermostat dial | [`heater.html#o=b`](heater.html#o=b&s=heat) |

Serve this directory over HTTP (for example with `python3 -m http.server`), then open a link. The harness bar of each mockup changes the scenario, the frame width, the theme, and motion.

This is a design exploration. The firmware does not embed these files, and no product code changed.

## Method and evidence

- **Current UI.** Built with `bun run build` and served by `ui/devserver.py`. Captured with headless Chromium 155 at 390 × 844 and 1280 px, light and dark. Products: `status`, `jetpack`, `pwr`, `breath`. Scenarios: printing, printer offline, PWR relay on, `tripped`, Breath `auto-heating`, `fault-sensor_open`, `dry-running`.
- **Bundles at `HEAD` (`ui/pack.cjs` output):** light 86.5 KiB, power 60.5 KiB, heater 71.5 KiB. The limit is 96 KiB per family. Headroom: light 9.5 KiB, power 35.5 KiB, heater 24.5 KiB.
- **Hardware facts the designs use.**
  - Panda Status bar: 25 LEDs (`docs/hardware-status.md`).
  - Jetpack V2: a 12-LED ring and a 4-LED logo (`docs/hardware-jetpack-v2.md`).
  - PWR: a metered AC output (C13), USB1 switched by firmware, USB2 always on, and one status LED (`docs/hardware-pwr.md`).
  - Breath: four keys, left to right Auto, On, Dry, Power. Their lights are green, yellow, blue, and red (owner bench test 2026-11-21, `docs/hardware-breath.md`).
- **Platform guidance.** `modern-web-guidance` guides `switch`, `slider`, `progress`, `progress-ring`, `component-specific-light-dark-theme`, `icons`, `motion`, `size-aware-styling`, `same-document-transitions`, `animate-to-intrinsic-sizes`, `accordion`, `anchor-positioning-tab-underline`, `dark-mode`, `color`, `visual-effects`, `form-factor-adaptation`, and `css`.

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
| P4 | Medium | The faceplate tiles read "Relay", an engineering term, for the printer outlet. They do not show which output the meter measures. |
| P5 | Low | Panda Touch status uses jargon ("Last message no update yet · Channel -, Wi-Fi channel 6"). |

### Heater family (Breath)

| # | Severity | Finding |
|---|---|---|
| H1 | Medium | The hero says "Heating" while the facts say "Heater ● Off". Both are true (the element cycles to hold the target), but together they read as a contradiction. |
| H2 | Medium | In a fault, the temperature slot shows "Unavailable" in the hero number type, the largest text on the page. |
| H3 | Medium | Auto mode is a chain of rules, shown as two sentences. A bed above 30 °C filters, a bed above 70 °C heats, the material sets the target, and the maximum caps it. Users cannot see why the unit heats or waits. |
| H4 | Low | The key strip mirrors the red Power light of the unit while it runs. On a screen, a red light next to normal state reads as an error. |

## Direction

1. **Order each page by task.** Top to bottom:
   - Prompts that need action (faults, trips, a due filter).
   - Now: the hero picture, the reading, and the controls of the hero.
   - This session: the countdown, the drying timer, or the print facts.
   - Investigate: graphs and usage.
   - Status rows that open the Settings group that changes them.

   Setup tasks (limits, pairing, triggers, the lifecycle editor) move to Settings or Lights.
2. **Keep the stop action for a hazard in the header on every screen.** PWR gets Emergency off. Breath gets Turn off.
3. **Show physical state in the hero.** The light instrument mirrors the live LED frame. The energy flow shows which outputs are energized and which output carries the metered load. The thermostat dial shows the chamber temperature against the target.
4. **Separate live values from last known values.** Values without a recent update are muted, hatched, or labeled "Last known".
5. **Show each fact once.** A prompt states the problem and its action. The hero shows the state word only.
6. **Use the platform with fallbacks.** Every feature below degrades to a working static UI. The floor is Safari 17.5, Chrome 123, and Firefox 120, the current `cssTarget`.

### Emergency off: interaction decision

The PWR Emergency off moves to the header on every screen. The first press arms it for 3 s and shows "Press again" with a draining bar. The second press acts. A blur or the timeout disarms it. An assertive live region tells screen reader users to press again.

- **Reason.** Mainsail and Fluidd put e-stop in the top bar and act on one press by default. Each has an optional confirm, off by default (`confirmOnEmergencyStop`, `confirmOnEstop`). A Fluidd user report describes a fat-fingered e-stop during a 12-hour print. Arm-then-act keeps the stop under one second without a modal. A stray tap does nothing.
- **Alternatives.** One press acts (fastest, accidental stops possible). One press opens the existing confirm dialog (two steps, modal, slowest).
- **Breath Turn off.** One press acts. Switching a heater off is always the safe direction.

## Design per family

Costs are measured on the mockup markup and CSS: comments stripped, whitespace collapsed, gzip -9, standalone. A standalone fragment compresses worse than inside the bundle, so these are upper bounds. The render logic is extra.

### Light: light instrument

- **Hero.** The bar at full width, painted from the live frame like the current Beacon. Under it, a ruler has one tick per LED and a marker at the progress ("12 of 25 LEDs"). The fill lines up with the percentage. A rail lists the light of each printer state and marks the current one with `aria-current`. Paused and Error sit apart as branch states.
- **Jetpack.** A large ring of 12 cells with an outer progress arc, and the 4 logo cells under it.
- **Under the hero.** The light switch and the brightness slider (Jetpack adds the logo switch). Then the print facts, a Theme row that opens Lights, and a printer row that opens its Settings group.
- **Lights screen.** A wrapping grid of printer states replaces the sideways chip row. Effect tiles with live previews replace the effect `select`, and color swatches follow.
- **Answers.**
  - L1 and L4: the Lights screen.
  - L2: the ruler. L3: the large ring.
  - S2: while offline, the hero number is muted and the facts read "Last known".
  - S6: the header dot takes the light color.
- **Cost.** Hero 1.2 KiB, Lights effect tiles 0.9 KiB. Both fit the 9.5 KiB headroom of the light bundle.
- **Tradeoffs.** It is the smallest step from the current Beacon and reuses its frame painter. The printer itself is not drawn.

### Power: energy flow

- **Hero.** An HTML map from Mains (voltage and frequency) through the PWR hub to three outputs. The hub shows the reading in watts. It also shows the status light color and its meaning ("Green · AC output on"). The AC output and USB1 nodes are the switches (`role=switch`). USB2 is a static node.
- **Wires.** A wire is lit while its output is energized. The wires of the AC output flow while it carries the metered load. USB loads are not metered, so their wires stay lit without flow.
- **Page order.** Emergency off in the header. Then the flow map, Auto power-off with the flip countdown, and Usage (meter facts, the 60 s graph, energy). Protection and Panda Touch are status rows that open their Settings groups. Settings holds the limit fields on one scale with the reading, the peak, and both limits.
- **Flip countdown.** Split-flap digits for hours, minutes, and seconds:
  - Only a changed digit folds. Without motion, the digits swap.
  - The digits turn amber in the last minute and dim while idle.
  - "Requires Auto power-off" shows when the countdown cannot tick.
  - The end time shows as a clock time ("AC output off at 4:04 PM").
  - Presets (15 min, 30 min, 1 h, 2 h) replace the seconds field.
  - A `role=timer` text carries the value for screen readers.
- **Answers.**
  - P1: the header stop. P2: the flip countdown. P3: the limit scale in Settings.
  - P4: outputs named for what they power, and flow marks the metered output.
  - P5: a plain Touch status row. S6: the status light meaning in words.
- **Cost.** Flow map 1.1 KiB. Flip countdown 2.5 KiB and header stop 0.7 KiB, each including its script.
- **Tradeoffs.** It is the cheapest hero and every node is a native control. The device shape and the physical port order are not shown. The hub states the blink pattern in words and does not animate it.

### Heater: thermostat dial

- **Hero.** A 270° dial from 15 to 60 °C. The ring fills from cool to warm up to the chamber temperature, and a knob marks the target. The center shows the chamber reading, the operation word, and a stepper:
  - In Auto, the stepper changes the maximum target.
  - In On, it changes the target.
  - In Dry, it shows the drying target, which the preset sets. An inner ring shows the drying time.
- **Mode control.** A segmented control for Auto, On, and Dry, and a Power button beside it.
- **Page order.** Turn off in the header. Prompts for a fault or a due filter. Then the dial, the panel of the selected mode, the temperature graph, the filter row, and a printer status row. The Printer tab holds the printer details.
- **Auto rule scale.** The panel of Auto shows the bed temperature against the filter and heat triggers.
- **Answers.**
  - H1: the dial shows the operation word. The graph legend shows "Heater on 44% of 2 min".
  - H2: the dial shows `--` and "Fault". The prompt carries the fault text once (S3).
  - H3: the rule scale.
- **Cost.** Dial and mode control 1.4 KiB, Auto rule scale 0.5 KiB, plus the header stop styles.
- **Tradeoffs.** A familiar thermostat model with one control surface for target and mode. The keys of the unit are not drawn, so the page does not mirror the key lights.

## Platform features and fallbacks

| Feature | Use | Fallback in the mockups |
|---|---|---|
| Container queries (`container: app`) | Phone and desktop layouts follow the app width, not the viewport | Widely available. None needed. |
| `light-dark()` with `color-scheme` | Tokens. The hero stage forces `color-scheme: dark` and sets its text color again. | `@supports not` block with a light palette and a `prefers-color-scheme: dark` palette |
| `@property` registered numbers | The Jetpack progress arc and the dial values (chamber, target, drying time) ease between readings | The value jumps without easing |
| Anchor positioning with `anchor-scope` | The pill of the mode, countdown preset, and graph window controls follows the checked option | The checked label paints its own background |
| `:has()` | Selected theme, state, and effect tiles | Baseline since 2023 |
| `details` with `::details-content` and `interpolate-size` | Settings groups open with an animated height | Groups open at once (Firefox, Safari) |
| View transitions | Screen changes cross-fade | Instant update. Off under reduced motion. |
| `dialog` with `closedby` | Confirmations: clear the lockout, switch off under load | `Esc` still closes the dialog |
| `field-sizing: content` | Stepper fields fit their value | Fixed width |
| `prefers-reduced-motion` and the harness Motion switch | Opt-in motion: wire flow, LED animation, effect previews, flip folds, and dial easing | Still LED frame. Lit wires without flow. Flip digits swap. |

Nothing in the three designs flashes. The fastest light breathing period is 2 s.

## Risks and open questions

- **Heater state detail.** The dial shows the operation word only. Blower state and element temperature do not show near the hero. The heater share shows only in the graph legend. Add heater and blower chips under the dial.
- **Heater Power button color (H4).** The Power button keeps the red ring of the Power key. H4 stays open. The accent color is the alternative.
- **PWR status light.** The LED color order is still marked unverified in `pwr_indicator_logic.h`. The hub text must follow `power.indicator`, not a guess from the color.
- **Budget.** The light design fits the 9.5 KiB headroom. The render logic is extra. An implementation plan needs a measured build after each step.
- **Accessibility.**
  - The mockups use native controls, `role=switch`, `role=timer`, `aria-current`, and visible focus.
  - Screen reader and forced-colors testing were not done.
- **Copy.** Mockup strings follow the project copy rules. New strings need `zh` entries and a review before they ship.

## Recommendation

1. **Task order first, in every family.** It answers P1, L1, S1, and S3. It moves existing controls and needs no new rendering.
   - Move PWR Emergency off to the header.
   - Move protection limits and Touch pairing to Settings.
   - Move the lifecycle editor to Lights.
2. **Then the heroes, power first.**
   - **Power:** the energy flow and the flip countdown. They answer P2, the remaining high finding.
   - **Heater:** the thermostat dial, the Auto rule scale, and heater and blower chips under the dial.
   - **Light:** the light instrument and the Lights screen tiles.

The next step is a phased implementation plan for these three designs, beginning with the task order and the header stop.
