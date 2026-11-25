# Panda product interface design system

`ui/style.css` is the visual reference and holds the tokens. If this file and the CSS disagree, the CSS wins. Update this file to match the CSS.

The device UI uses these tokens since version 0.1.7.

This system applies to every product under `products/<name>/`.

## Direction

Soft precision adapted to a workshop light bar. The page is calm, clear, and precise. It is technical without looking like a control room.

- **User:** a maker next to a Bambu Lab printer, usually on a phone.
- **Color:** the LEDs and the drawn bar are the main color. The page uses calm cool neutrals with one blue accent.
- **Rejected:** warm beige, serif headings, decorative gradients, heavy glass, sparkle glyphs, multiple accents, and uppercase tracked labels.

## Platform and devices

- **Devices:** phones from 320px wide are the primary target, including captive-portal web views. Tablets and desktops are also supported.
- **Input:** support touch and keyboard. Do not make a control work only on hover.
- **Touch:** standard buttons, inputs, selects, header icon buttons, and rows are 44px or more. Slider hit areas are 44px. Compact exceptions are small buttons (36px), segments (38px inside a 44px track), stepper buttons (42px), and quick color swatches (34 by 44px with 2px gaps, so seven fit the editor row of a 320px phone). Switches are 64 by 32px and labelled by their row. A switch spells its state in its track (the on/off text switch pattern): the word On or Off (开 or 关) from the `on` and `off` copy keys sits in the free half in 12px weight 700, `--text-2` on the `--fill-2` off track and `--on-accent` on the `--accent` on track, and the 26px thumb covers the other half. The thumb slides 32px in 0.3s with a slight overshoot (`cubic-bezier(.25,.9,.3,1.1)`), and the new word fades and slides 6px in; reduced motion turns both off. The word repeats the checked state, so it is hidden from screen readers. New controls must be 44px unless they live inside a 44px row or track. Input text is 16px, so iOS does not zoom on focus.
- **Assets:** no web fonts and no network requests. The page works offline, and the firmware image stays small.
- **Native controls:** native `<select>`, radio, and color inputs stay. A range slider stays a native input with a custom track and thumb, and the quick color swatches are native radios and a native color input under drawn discs.
- **Breakpoints:** Panda Status uses 560px for the lifecycle container query, 592px for the state chip row of Customize printer lights, 640px for wider grids, and 900px for header tabs. These are reference patterns, not fixed values for every product.
- **Older web views:** `ui/style.css` has the `@supports not (color: light-dark(#000, #fff))` fallback, which gives a plain light palette with the same token names. A product UI that ships on a device must have it.

## Products

Every product under `products/<name>/` must use the same tokens, type, control looks, states, responsive behavior, and copy rules.

The container queries and breakpoints above, the Beacon composition, and the tab set are Panda Status reference patterns. They are not a required information architecture. A new product may use different navigation and artwork.

A new product with a light output draws its own physical device in the sticky header. Panda Status draws the Beacon bar. The drawing keeps a dark housing in both themes. Its glow uses the average LED color at run time. The glow alpha follows the master brightness: brightness divided by 100, with a 25% floor while the light is on, and full alpha while it is off, where the dark frame already clears the glow. The light dot of the header brand uses the same glow. The alpha reads the live power from the state document, so a power change shows at once.
While the Beacon bar or ring animates a settings profile locally, it carries `data-local` and has no 0.45 s LED color transition, so the 30 fps frames stay sharp. The glow then updates about four times per second. Other lights keep the eased device-frame drawing.

## Tokens

Most colors are `light-dark(<light>, <dark>)` values. `--accent`, `--on-accent`, and the three status dot colors have one value for both themes. Surfaces are `--canvas`, `--panel`, `--fill`, `--fill-2`, and `--well`. Text runs from `--text` to `--text-4`. `--line` and `--line-strong` are hairlines. `--accent` is the one accent. `--ok`, `--warn`, and `--bad` mark outcomes. `--data` and `--heat` are signal colors for graphics only.

| Token | Light | Dark | Use |
|---|---|---|---|
| `--canvas` | `#EFF1F4` | `#0D0F12` | Page background |
| `--panel` | `#FFFFFF` | `#16191E` | Panels, cards, nodes, inputs, secondary buttons |
| `--fill` | `#F3F5F8` | `#25282D` | Hover rows and buttons, entity kind chips |
| `--fill-2` | `#EBEEF2` | `#2D3137` | Pressed states (`:active`), segmented and switch tracks |
| `--well` | `#EBEEF2` | `#101216` | Recessed wells: progress, meter, load, and scale tracks, graph plots, code and log blocks |
| `--edge` | `transparent` | `rgb(255 255 255/.05)` | The 1px top edge of a dark panel and a settings summary |
| `--text` | `#1D1F23` | `#ECEDEF` | Primary text, progress fill |
| `--text-2` | `#4B5059` | `#B9BDC4` | Secondary text, field labels |
| `--text-3` | `#60666F` | `#8D939C` | Hints, group labels, metadata, placeholders (4.7:1 or more on every light surface, the well included) |
| `--text-4` | `#A9AEB6` | `#5E646D` | Decoration only, never text or placeholders |
| `--on-text` | `#FFFFFF` | `#141518` | Text on a `--text` fill (toast, pin pill button) |
| `--line` | `rgb(17 24 39/.08)` | `rgb(255 255 255/.08)` | Hairlines |
| `--line-strong` | `rgb(17 24 39/.14)` | `rgb(255 255 255/.14)` | Input and control borders, diagram spine |
| `--accent` | `#1F63E6` | `#1F63E6` | Primary buttons, switch on, slider fill, upload meter, setup step track, selected quick color ring, focus outline, selection border, preview outline |
| `--accent-hover` | `#1A55C8` | `#1A55C8` | Primary button and checked switch hover. It is darker than `--accent` in both themes, so white text keeps 4.5:1 (`#3A78EE` gave 4.1:1). |
| `--on-accent` | `#FFFFFF` | `#FFFFFF` | Text on `--accent` |
| `--thumb` | `#FFFFFF` | `#8D939C` | Off switch thumb. A token, so the plain light fallback covers it. |
| `--accent-fill` | `#2F74F5` at 10% over `#FFFFFF` (opaque) | `#2F74F5` at 18% over `#16191E` (opaque) | Selected fills: active desktop tab, phone tab pill, NOW tag, selected node, selected theme and language cards |
| `--accent-soft` | `rgb(47 116 245/.10)` | `rgb(47 116 245/.18)` | Current-node halo and selected choice rows |
| `--accent-text` | `#1F63E6` | `#7AA7F5` | Accent-colored text: step number, NOW tag, active tab label |
| `--ok` / `--warn` / `--bad` | `#2FA35A` / `#E59A0B` / `#E0453A` | Same | Status dots and note icons (non-text) |
| `--ok-text` / `--warn-text` / `--bad-text` | `#1B7A41` / `#8A5A00` / `#C4362C` | `#5CC487` / `#E59A0B` / `#FF7B70` | Status text: `.msg.ok`, `.msg.bad`, `.btn.danger`, `.log .w` |
| `--ok-soft` / `--warn-soft` / `--bad-soft` | Base color at 10% alpha | Base color at 16% alpha | Note backgrounds |
| `--data` | `#1B9BC0` | `#4CC3E0` | Telemetry strokes and fills: power graph line and area, chamber line, blower dot. Never text. |
| `--heat` | `#E8662A` | `#FF8A4C` | Active heating: element line, heater band, chamber scale fill, heater dot, heat-up bars. Never text. |
| `--glow` | Set at run time | Set at run time | Average LED color (unchanged) |

Selected fills use `--accent-fill`, an opaque color equal to `--accent-soft` drawn over `--panel`. This keeps `--accent-text` at 4.5:1 or more. Plain `--accent-soft` on `--canvas` gives 4.31:1. The active desktop tab, the NOW tag, the selected node, and the selected theme and language cards use `--accent-fill`. `--accent-soft` stays for the node halo and selected choice rows.

The earlier tokens map as follows: `--chassis` becomes `--canvas`, `--well` becomes `--fill`, `--ink` to `--ink-4` become `--text` to `--text-4`, `--on-ink` becomes `--on-text`, `--seam` and `--seam-2` become `--line` and `--line-strong`, and `--ember`, `--on-ember`, and `--ember-soft` become `--accent`, `--on-accent`, and `--accent-soft`. The status `-bg` tints become `-soft`. `--panel` keeps its name.

Three values differ from the Shapeweaver system, for contrast:

- `--text-3` light is `#60666F`, not `#7A808A`. The old value reaches 3.7:1 on `--canvas`. The new value reaches 4.7:1 or more on `--canvas`, `--panel`, `--fill`, and `--well`.
- `--accent` is `#1F63E6`, not `#2F74F5`. White text on `#2F74F5` reaches 4.25:1. White text on `#1F63E6` reaches 5.3:1.
- Focus is a 2px solid `--accent` outline, not a 35% accent ring.

## Dark mode

- The page follows `prefers-color-scheme` until the user chooses a theme. The header theme button switches between light and dark appearance; its tooltips read "Switch to light appearance" and "Switch to dark appearance". The Device settings page has System, Light, and Dark under **Appearance and language**.
- The choice persists. A small script in the head of `ui/index.html` applies the saved theme before the first paint, so the page does not flash the wrong theme.
- Tokens use `light-dark(<light>, <dark>)` values.
- `--accent` and the three status dot colors keep their values. `--accent-text`, `--ok-text`, `--warn-text`, and `--bad-text` carry text colors that reach 4.5:1 on the dark panel.
- The Beacon housing stays dark in both themes. Its body is the neutral cool gradient `#2B2E33` to `#121316`. Mini strip backgrounds are `#121316`.
- The sticky Beacon header is the only translucent surface. It uses `color-mix(in srgb, var(--canvas) 85%, transparent)` with `backdrop-filter: blur(12px)`.

## Typography

- `--face: -apple-system, BlinkMacSystemFont, "SF Pro Text", "Inter", "Segoe UI", system-ui, Roboto, "Noto Sans", "PingFang SC", "Microsoft YaHei", sans-serif`. The page loads no font.
- `--mono: ui-monospace, "SF Mono", "JetBrains Mono", Menlo, Consolas, monospace`.
- `--face-head` (serif) and `--face-num` are removed. Headings use `--face` weight 600. Big numbers use `--face` weight 600 with `tabular-nums`.
- Sizes: body 15/1.5, labels 13 (600), and metadata 12. Inputs are 16 for the iOS zoom rule. The brand is 17 and the screen title is 22. The hero state word is 26. The hero readout (print progress, power in W, chamber °C) is 48 with a 20px weight 500 `--text-3` unit; one per page. The setup title is 24. Editor and dialog titles are 17. Theme card names are 15.
- Letter-spacing is 0 everywhere. Use sentence case. Do not use uppercase labels.
- Small text on a selected surface uses `--text-2`, not `--text-3`.

## Depth, radius, spacing, motion

- **Depth:** `--shadow-1` in light is `0 1px 2px rgb(17 24 39/.05)`. In dark it is none. Panels and cards use `--shadow-1` plus a `0 0 0 1px var(--line)` ring. Panels and settings summaries add a 1px inset top `--edge`, a faint highlight in dark only.
- **Popovers:** `--shadow-pop` in light is `0 12px 32px rgb(17 24 39/.16)`. In dark it is `0 12px 32px rgb(0 0 0/.5)`. The dialog and the toast use it.
- **Translucency:** only the sticky Beacon header is translucent. No other surface is translucent, and there are no decorative gradients. The housing gradient and its frosted highlight are part of the device drawing.
- **Radius:** `--r-sm` is 4px for kind chips, mini strips, and tracks. `--r-md` is 6px for inputs, buttons, segmented controls, header icon buttons, desktop tabs, diagram nodes, and device keys and tiles. `--r-lg` is 8px for panels, notes, theme cards, consoles, and the upload box. `--r-xl` is 12px for the dialog. Device drawings keep the radius of the physical part: the bar housing 16px, the ring round.
- **Pill:** 999px only for switches, status pills, the preview pin pill, the NOW tag, the toast, the slider track, the phone tab icon pill, and the header tab track and its sliding pill.
- **Spacing:** 4px base (4, 8, 12, 16, 24). Rows and fields use 16px side padding. Rows are at least 56px high. The main column is 880px, the setup column is 560px.
- **Interaction:** hover fills apply only with `@media (hover:hover)`, so a tap leaves no fill behind. A press shows `:active` with `--fill-2` (a primary button `--accent-hover`, a dark device key or tile a lighter gray). There is no press scale, because a bounce would suggest that the device accepted a command. The browser tap highlight is off.
- **Motion:** 150 to 200ms ease-out. The exceptions are the 0.5s slide of the header tab pill and the 0.5s morph of the appearance icon. With `prefers-reduced-motion`, all transitions and the spinner turn off and every preview shows one still frame at a position where the light is on: Breathing stills at its peak and Strobe in its on phase, so a preview never reads as off. Scrolls that a focus move starts are instant.

## Focus

`:focus-visible` gets `outline: 2px solid var(--accent); outline-offset: 2px`.

This is a deliberate deviation from the Shapeweaver 35% ring, because a pale ring fails as a focus indicator on a phone.

The page root scroll padding uses the measured Beacon height at the top. On phones it also uses the measured tab bar height at the bottom, and while an action toast shows it clears the toast too: the tab bar, the 8px toast offset, the measured toast height, and 8px for the focus ring. A focus move or a `scrollIntoView` call therefore keeps its control clear of the Beacon, the phone tab bar, and the toast. The `keepClearOfToast` helper also scrolls the page just enough when a shown toast covers a control, for example the Customize printer lights link under the theme cards. The clearance holds while the toast shows: each later size change of the page checks again, for example when the Now showing text takes a second line, the page scrolls up only by the overlap plus 8px, and the next toast or the hide ends the clearance. `<main>` takes `tabindex="-1"` and shows no outline, so the skip link moves the focus to the content without a container ring.

While the state chip row shows on Customize printer lights, the top padding also clears its measured height (`--chips-h`), so a focus move into the editor never lands under the row.

## App shell

- **Header:** the family icon, the device light dot, the product name, the device hostname, tabs, and the theme button. The family icon (`lightbulb`, `power`, or `flame`) uses `--text-2`. The 10px dot beside it mirrors the light of the device: the Beacon `--glow` on a light product; on a power product the PWR status LED from `power.indicator` (green relay on, amber Touch link error, white blink hotspot, blue blink pairing, blue pulse firmware update, red blink alert, steady red trip, an unlit lens when off), drawn over an unlit `#4A4E55` lens with a 1px ring and blinking in CSS at the firmware periods; on a heater product the Power key LED. The device sends no state while it receives a firmware upload and then restarts, so the page that uploads shows the update pulse itself while it uploads and waits for the restart (until the device answers, or until the restart checks end after about 95 s), unless the last light was a trip or an alert. Reduced motion shows a blinking or pulsing light as a ring in its color. Without a state document the dot is a hollow `--text-3` ring, except during the firmware update of this page (above). A power firmware without `power.indicator` shows the icon alone. On a power product the icon and the dot form one 44px button, because the power page draws no other copy of its LED: its name and tooltip state the light, such as "Status light green. Relay on.", and a tap or Enter shows the same text in a toast, so touch and keyboard users can read it. The brand is 17px weight 600. The product name shortens with an ellipsis, and the hostname sits on a second line under it in 12px mono `--text-3` and shortens with an ellipsis too. The page title is `<hostname> · <product name>`, so several devices are easy to tell apart. The theme button is a 44px square secondary icon button with `--r-md`. Its icon (`ThemeIcon.tsx`) is one SVG that morphs between the moon (in the light appearance) and the sun (in the dark one), a variation of the morphing sun-to-moon pattern: the eight rays retract along their length with a 30ms stagger, a mask circle slides in to cut a crescent from the disc, the disc grows 1.5 times, and the icon turns 25 degrees, in 0.5s with a slight overshoot. It uses the text color, and reduced motion swaps the icons at once. In the Setup wizard after the first setup, a close icon button of the same look leaves the wizard. Its tooltip is "Leave the setup wizard".
- **Tabs (Panda Status reference):** four tabs: Status, Lights, Home Assistant, and Settings. On phones they are a fixed bottom bar on `--panel` with a top hairline and one equal column per tab, with the icon over a 12px weight 600 label. A two-word label wraps to two centered lines. From 900px they sit in the header row as sliding pill tabs on one line: a 16px icon and a 14px weight 600 label in each tab, on a 4px-padded `--accent-soft` track with 999px corners. One solid `--accent` pill sits under the current tab and slides to the next one when the page changes (0.5s, `cubic-bezier(.65,0,.35,1)`, the easing of the sliding pill pattern; the first placement has no motion, and reduced motion turns the slide off). The current label is `--on-accent` (5.3:1), the others `--text-2`, with `--text` on pointer hover. On phones the active label and icon use `--accent-text`, and the active icon sits on a 28px `--accent-fill` pill, a shape cue beside the color. A sub-page has no tab of its own. Its parent tab stays marked, so Customize printer lights marks Lights. Setup hides the tabs. Below 900px the tab bar renders after `<main>` in the DOM, so the focus order matches the bar at the bottom of the screen.
- **Skip link:** the first focusable element of the page. It is hidden until it takes focus, then it is a 44px secondary link at the top left with `--shadow-pop`. Its text is "Skip to content". It moves the focus to `<main>`, which takes `tabindex="-1"`.
- **Beacon (Panda Status reference):** a sticky band under the header. It holds the drawn bar and a caption. A polite live region in the caption holds the Now showing title and effect, or "Setup wizard" in setup, then an optional connection pill, the save status, and a one-shot preview announcement. The setup caption keeps no step number, because the step number shows above the step title. An optional preview pill with a countdown and a Stop button sits outside that region, so the preview start and its end are each announced once and the countdown is not. The shown Now showing text sits outside the live region, so a state change speaks once and only on Status or Lights, where the light is the subject of the page; other pages stay silent. A product without a light output, such as the power product, draws no Beacon. The band uses 85% `--canvas` with a 12px blur and a bottom hairline. The housing is 32px high with a 16px radius, a dark cool gradient, and a glow in `--glow` at the master brightness. The radius matches the physical bar. The caption is 13px `--text-3` with the state in 14px weight 600 `--text`. The preview pill has a dashed `--accent` border. Its Stop button is a 21.5px pill with a `--text` fill and `--on-text` text, so the pill fits the 28px caption line. The Stop hit area is 44px and overflows the caption without changing the band height. On the ring layout the caption parts sit in the ring row, and the preview pill wraps to its own line when it does not fit.
- **Main column:** 880px. Setup uses a 560px column. The Beacon keeps the device drawing in setup, and its caption reads "Setup wizard".

## Component patterns

- **Panels and rows:** panels use `--panel`, `--r-lg`, `--shadow-1`, and a `0 0 0 1px var(--line)` ring. Rows put an icon, text, and a control in one line. Each row has 14px by 16px padding and a 56px minimum height. A hairline separates rows. Values align right in `--text-2`.
- **Groups:** a group has a 24px bottom margin and a sentence-case label in 13px weight 600 `--text-3`, inset 4px.
- **Fields:** a 13px weight 600 `--text-2` label sits over the control. Inputs and selects use `--panel`, `--r-md`, 16px text, and a 44px minimum height. The border is 1px `--line-strong`. Hover changes the border to `--text-4`. Read-only fields are transparent with a dashed `--line-strong` border. An invalid field uses a `--bad` border. Password fields keep the eye button. Placeholders use `--text-3`, because they carry meaning and need 4.5:1. `--text-4` is not a placeholder color. The stepper frame is 44px high: 42px buttons inside a 1px border. A saved password or access code shows the placeholder "Saved". A hint under the field tells that an empty field keeps the saved value. A field with a hint or an error is a `div.field` with a `label.lbl for` that holds only the field name; hints and errors sit outside the label and describe the field through `aria-describedby`, so they never join its name. A shown error sits 6px under its field, like a hint, and the field takes the focus. An empty error keeps its place as a live region with no height, so the layout does not move. In a `div.pair` of two fields side by side, such as port and user, the error spans both columns, so it does not wrap in the narrow column. An edit of a field clears its own error, so an error never stays after the form returns to the saved values. A printer refusal of an access code in setup stays until the next Connect. A wrong field in a settings or setup form never shows its error in a toast alone: the error shows under the field, and one save shows every wrong field at once.
- **Form save line:** every settings form on the Device settings, Home Assistant, and Power pages uses one save line component (`SaveLine`): a 44px primary Save, a Discard that shows only while a change waits, and the hint "Unsaved changes". While the saved values change elsewhere during an edit, the hint turns into the warning "Changed elsewhere" in `--warn-text` and Reload, with a refresh icon, replaces Discard; Reload runs the same action as Discard. Save keeps its place and is disabled until a field differs from the saved value, compared as the save sends it, and it shows a spinner in its place while the save runs. A typed password or access code counts as a change, because the saved one never shows. The light data source and the fixed IP show the line only with the field that it saves; the other forms keep it under their last field. Form-specific text follows the hint, such as the hotspot consequence hint or the broker status line. Discard returns the fields to the saved values and moves the focus to the first field.
- **Buttons:** primary uses `--accent`, `--on-accent` text, and `--accent-hover` on hover. Secondary uses `--panel`, a 1px `--line-strong` border, `--shadow-1`, and `--fill` on hover. Danger uses `--bad-text` and a `--bad` border at 35%. Minimum height is 44px. The small size is 36px. Buttons use `--r-md` and weight 600.
- **Segmented control:** an `--fill-2` track with `--r-md` and 3px padding, 44px high in total. Segments are 38px high. Unpressed labels use `--text-2`. The pressed segment is `--panel` with `--shadow-1`, a `--line` ring, `--r-sm`, and `--text`.
- **Wide segmented control:** a segmented control that fills its row and splits the width into equal segments, with 7px by 4px segment padding. A label that does not fit wraps inside its segment and is never cut. It sits in a panel block with 12px by 16px padding and a hint under it. Between prints uses it: "Idle light" and "Music".
- **Switch:** a 48px by 28px pill. Off is an `--fill-2` track with a 1px `--line-strong` border and a thumb with a small shadow. The off thumb is `--thumb`: white in light and gray in dark, so it does not look like a hole. On is an `--accent` track with a white thumb. A disabled switch has 45% opacity, a not-allowed cursor, and no hover change. The hint in its row tells why it is disabled.
- **Notes:** notes use the matching `-soft` background and `--r-lg`. A 1px inset ring uses the status color at 22%. The icon uses the base status color. Info notes use `--panel` with a normal panel ring and a `--text-3` icon. A dismiss button stays secondary and compact. A failure note ends with a collapsed "What to check" disclosure after its action: a native `details.how` with a 44px summary and a bulleted list in 13px `--text-2`, aligned to the note text. The checks list the documented causes only, so the failure text and its recovery action stay first.
- **Wait counter:** a wait shows `N s of M s` with its status, in `--text-3` with tabular digits, so its width stays the same each second. It sits outside the live region and is `aria-hidden`, so a screen reader does not read each second. The status region speaks the fixed limit once with the start of the wait, as "Time limit N s.". The Wi-Fi join, the printer bind, the broker connect, and the first update use it, against 20 s, 20 s, 15 s, and 20 s.
- **Setup steps:** the step text "Step n of m" sits beside a segmented track of up to 160px: one 4px `--well` segment per step, filled with `--accent` up to the shown step. The text names the step, so the track is hidden from screen readers. The setup region is named by the heading of the shown step, and each step heading carries its step number as a description through `aria-describedby`, so the region name and the spoken step agree on every step.
- **Source choice rows:** a radio or a pressed button in a 56px row with an icon, a bold name, and a note. The light data source picker and "What the bar shows" (Custom color or Music) use them. The selected row gets `--accent-soft` and a 3px inset `--accent` bar. The note turns to `--text-2` in a selected row. The radio stays native at 20px. Setup shows Printer directly (Bambu Lab) and Home Assistant as two equal top-level rows, and keeps the DDP receiver and none under the Other data sources disclosure. All four radios sit in one labelled fieldset, and the disclosure sits inside it. The pane of the picked source follows the group, and a pick moves the focus to the first field of that pane. Rows at the panel edge follow the panel's outer corners.
- **Failed setup summary:** the last setup step lists the Wi-Fi and light data results as rows with a status dot. A failed row shows its result in `--bad-text` and a 44px primary **Fix connection** that returns to that step; the button wraps below the result when the row is narrow. A row that is only incomplete keeps the 36px secondary **Change**. After a failed setup, **Go to status** is a text link at the right of the navigation row, so it does not compete with the fix. A broker failure in the step 3 Home Assistant form shows the native What to check disclosure under its status line: the broker address and port, the Mosquitto add-on, the broker user name and password, and the shared network.
- **Lifecycle diagram:** below a 560px container it is a vertical spine: Idle, Preparing, Heating, Printing, Finished. Paused and Error sit to the right of Printing on a dashed branch. From 560px it is one row of five nodes, with Paused and Error under Printing on a dashed fork. Nodes use `--panel`, `--r-md`, and a hairline. Branch nodes have a dashed `--text-4` border. The NOW node keeps a `--panel` fill unless it is also selected. It has a 1.5px `--accent` border, a 3px `--accent-soft` halo, and a 12px weight 600 `--accent-text` Now tag on `--accent-fill`. A selected node has an `--accent-fill` fill and a 1.5px `--accent` border, with no halo. State precedence: NOW, then selected, then preview. A node can show the NOW and selected looks together. A previewed node adds a 2px dashed `--accent` outline at 4px offset. The Printing progress is a 3px inner track inside the node padding, clear of the border, filled with `--text` and the rest `--fill-2`. Each node previews its light as a dark mini strip on a bar product, or on a ring product as a dark 36px ring (`#121316`, no glow) of the product LED count, centered between the stage name and the summary instead of the strip. In the wide layout all nodes share one height, the tallest node, so a two-line summary does not make one node taller; each spine row sizes to its own content. The DOM order is the reading and focus order: Idle, Preparing, Heating, Printing, Paused, Error, Finished, with the two branches right after Printing. A small preview of a dark-phase effect keeps a 25% brightness floor on its lit LEDs, so Breathing and Strobe never read as off. The node head wraps: when the state name and the Now tag do not fit on one line, the Now tag moves to a second line, so the name is never cut. The summary clamps to two lines. On Status a configured printer makes each node a link to that state's editor on the Customize printer lights page; the diagram is then a group, not a list. Customize printer lights shows the diagram as its state picker from a 592px panel, where the diagram is always the 560px row layout and never the spine.
- **State chip row:** the compact state picker of Customize printer lights below a 592px panel. Seven 44px chips in the diagram order, Idle, Preparing, Heating, Printing, Paused, Error, and Finished, sit in one row that scrolls sideways to the screen edge. A chip uses `--panel`, a 1px `--line-strong` border, `--r-md`, `--shadow-1`, and 14px `--text-2` text, and holds a 12px LED swatch in the dark housing ring, the state name in weight 600, and the Now tag on the current state. The picked chip has an `--accent-fill` fill and a 1.5px `--accent` border, with `aria-pressed`. The Paused and Error chips keep the dashed `--text-4` border of their diagram nodes. The swatch shows the still state light at the device brightness, a hue wheel for an effect that ignores the color, and an off LED at brightness 0. The row is sticky under the Beacon, spans the screen over the 16px side padding, and has an opaque `--canvas` fill with a bottom hairline, so the editor scrolls under it. "Undo changes" sits at its trailing end, outside the scroller, so it keeps its place while the chips scroll, and the picked chip stays whole when that button appears and narrows the scroller.
- **Theme cards:** four theme cards, only on the Lights page with a printer source. There is no Custom card. On a phone they use two columns. From 640px all four sit in one row. Each card is a `<button>` that applies a theme preset, in a `role="group"` labelled by the Theme heading. Every card is in the Tab order, and Space, Enter, a click, and a tap pick it. The card whose theme matches the printer lights carries `aria-current="true"`. When the lights match no theme, no card is current, and the hint under the group, which describes the group, says that a theme replaces them. With matching lights, a pick of another theme saves at once and offers Undo in a toast that stays 8 s. With custom lights, a pick first opens the confirm dialog "Replace your printer lights?" with the danger action "Replace lights"; Cancel and Escape change nothing, and either answer returns the focus to the card. Picks made while that toast shows form one run, and Undo restores the lights from before the first pick, then moves the focus to the current card, or to the first card when the lights match no theme. After the toast closes, the next pick starts a new run. A pick of the theme that already matches the lights changes nothing and shows no toast. Cards use `--panel`, `--r-lg`, `--shadow-1`, and a hairline ring. Each card previews its Idle, Printing, and Error light in three rows: a 10-LED dark mini strip (`#121316`), or a 28px dark ring (`#121316`, no glow) of the product LED count on a ring product, with the state name beside it. The previews repeat what the card name and description already tell a screen reader, so the block is hidden from it. The card name is 15px weight 600 and its note 12px `--text-3`. The current card gets `--accent-fill` and a 1.5px `--accent` ring drawn with `box-shadow`, so the layout does not shift. Its note turns to `--text-2`. The language cards in setup use the same selected look. A small secondary link button with a chevron sits under the cards at the right: "Customize printer lights".
- **Settings sections:** a Device settings group is a native `<details class="sect">` whose `<summary>` is the page index: a 56px row with the group name in 15px weight 600 `--text`, a one-line current value in 13px `--text-2` under it that ends with an ellipsis and shows whole while open, and a chevron at the right that turns down while open. A 20px `--text-3` category icon leads each summary and spans both lines. A status dot leads the value only where a live health signal exists: the Wi-Fi link (green only while connected) and the printer link of the Light data source; the value text names the state, so the dot is hidden from screen readers. Collapsed summaries sit 8px apart; an open group keeps 24px below its content. A deep link to a hidden group opens the nearest shown group. The groups and this look apply to both the light and the power family.
- **Back link row:** `div.pagebar` holds the back link and an optional page action. The back link is a left chevron and the parent name in weight 600 `--accent-text`, 44px high, with a `--fill` hover and `--r-md`. The action on the right is a small secondary button, such as "Undo changes" on a wide Customize printer lights panel; on a narrow panel that button sits in the state chip row instead, and the back link stands alone. Below 380px the action shows a short word with its icon, for example "Undo", while its button name stays the full "Undo changes". The back link and the action never wrap, and the action has no block padding, so the row measures exactly 44px at 320, 360, 390, and 1280. The row keeps its 44px height when the action shows or hides, so the title and the page do not move. The title under it has no top margin. Undo changes saves the lights and timers of the page opening, then hides and moves the focus to the page heading under the row, or to the picked chip on a narrow panel.
- **Ring and Logo tabs:** a product with a logo light splits the Lights page with `.ltabs`, a text tab strip on a 1px `--line-strong` bottom hairline. Each tab is 44px high with 14px weight 600 `--text-2`, a `--fill` hover, and `--r-md` top corners. The selected tab uses `--accent-text` and a 2px `--accent` underline inset 8px, so it reads as a tab and not as a segmented mode toggle. Arrow keys move between the tabs, and the focus ring sits inside the tab.
- **Text link:** `.lnk` is a text button that reads as a link: 14px weight 600 `--text`, an underline in `--accent` at 3px offset, 44px minimum height, `--r-sm`, and `--accent-text` on hover. It sits in a `p.lnkrow`, which takes 16px side padding inside a panel. A disabled link dims like a disabled button. Setup uses it for **Continue without a connection** under the What to check list, and for **Go to status** in the navigation row after a failed setup.
- **Now showing row:** the last row of the Lights top panel. An eye icon, a 13px weight 600 `--text-3` "Now showing" label, and the reason as one small hint sentence under it. The Beacon caption names the source and its effect, so the row does not repeat them. A preview or the color test adds a small secondary Stop button at the right.
- **Save status:** the at-once save state of the Lights page and of Customize printer lights, in the Beacon caption. It is plain weight 600 text with a 16px icon and no fill or border. "Saving…" has a spinning loader in `--text-3`. "Saved" has a check in `--ok-text` and shows for 2 s. "Not saved" has an alert icon in `--bad-text` and shows for 5 s, with a toast that gives the reason. It sits at the right edge of the caption unless the connection pill is there, and the live part keeps a 16px slot for it while the words hide, so a save never wraps the caption. Below 360px it shows only its icon, the spinner, the check, or the alert, and the words stay for screen readers. Setup hides it.
- **LED strip section:** a group on the Device settings page, titled "LED strip" on a bar product and "LED ring" on a ring product. Its rows are the number of LEDs with a stepper, the color order select with a Test button beside it, the Reverse direction switch, and the power limit slider with its mA value and a hint. A disabled stepper button has 45% opacity and no hover change. The section uses the form save line, with Save disabled until a field changes and a Discard that shows only with changes. The hint beside them reads "Unsaved strip changes", or "Unsaved ring changes" on a ring product, and shows only while a change waits.
- **Entity list:** three columns for the kind chip, the name, and the value. The kind chip uses `--fill`, `--r-sm`, and 12px weight 600 `--text-3`. The entity id uses `--mono` in `--text-3`. The value uses `--text-2` with tabular numbers. Rows are separated by hairlines. A value that is a raw wire value, such as `auto_wait` or `none`, uses `--mono`, so it reads as the state that Home Assistant shows. On a power or heater product the list sits in a collapsed settings section with the entity count as its value, and its rows have no hint, so the kind chip and the value take one grid row.
- **Range slider:** a native range input (`Range.tsx`) in a 44px hit area with a 6px pill track: `--accent` up to the value and `--well` after it, from the `--p` share that the component sets, and a 24px white thumb with a soft shadow in both themes.
- **Quick colors:** the main color of a light editor (Custom color, a printer state, music, and the logo) is a fieldset of six LED presets (White, Warm white, Amber, Red, Green, Blue) as native radios under 28px discs, then the native color picker as a seventh disc, then the hex value in `--mono`. The arrow keys move between the presets. The picked disc gets a 2px panel gap and a 2px `--accent` ring; the custom disc shows a hue wheel until it holds a color that no preset matches, then that color with the ring. The rest color stays a plain native color input.
- **Level meter:** the sound level of the music block is 12 segments, `--text` for the level and `--well` for the rest, with no green, amber, or red zones, because the level follows the sensitivity setting and has no clipping range. It keeps `role=meter` with the percent as its value text.
- **Status hero:** the light switch is the footer row of the hero (`.herofoot`) in every hero variant: the light named by the product, the logo hint on a ring with a logo, and the switch. During heat-up, when a hotend or bed reading is more than 2 °C below a target above 0, a 4px bar under the reading shows its share of the target in `--heat` on `--well`; the bar is hidden from screen readers.
- **Instrument console (power and heater):** the dark device drawing docks flush on the hero panel, with shared outer corners and no gap, so the device and its readout read as one object. The hero follows the Status hero pattern: a context line, the state word at the left and one 48px readout at the right (`flex-wrap`, so a long state word moves the readout to its own line), an optional bar, the facts, and an optional footer row (`.herofoot`) under a hairline. From 900px the groups under the console use two columns (`.hcols`).
- **Power page:** the faceplate is a dark housing with three 80px tiles in the physical order of the unit: Relay (the outlet cable), USB2, and USB1. Relay and USB1 are `role=switch` buttons that show only the reported state, with a spinner and `aria-busy` while a command runs; an on output has a 2px `#7AA7F5` ring. USB1 is `aria-disabled` and reads "Follows relay" while it follows the relay. USB2 is static text, "Always on". The hero shows the meter freshness, Relay on or Relay off (Protection tripped during a lockout), the power in W (one decimal below 100 W), a load bar against the lowest configured limit when a limit is on (`--text`, `--warn` from 80%, `--bad` from 100%, a tick at the limit), the Voltage, Current, Frequency, and Energy facts, the 96px power graph on a `--well` with a `--data` line, the peak and 1-minute average in its header, a dashed limit line when the limit is within 1.5 times the data top, and a dot on the newest point, then Reset energy, and a countdown footer while a countdown runs. The groups follow: Auto power-off and Output behavior (USB1 follows relay, Relay after restart), then Protection and Panda Touch.
- **Heater page:** the panel housing with the mode and Power keys spans the content width and docks on the hero. The mode result line sits at the top of the hero and takes no space while empty. The context line adds the active tray. The hero shows the chamber °C as its readout, then a 15 to 60 °C chamber scale on a `--well` with a `--heat` fill while the heater runs and a tick at the target, the target line, and the Heater and Blower facts with a `--heat` or `--data` dot. The graph draws the chamber in `--data` and the element and the heater band in `--heat`. Heater section headings and the standalone Printer page headings use the group label look: 13px weight 600 `--text-3`, inset 4px.
- **Setup language step:** a language card changes the language at once and stays on the step. Next advances, as on every other step.
- **Log and code blocks:** `--mono` at 12px on `--well`. Code uses `--r-md` and `--text-2`. The log uses the bottom corners of its panel and a top hairline. Log warnings use `--warn-text`.
- **Dialog:** a native `<dialog>` with `--panel`, `--r-xl`, 24px padding, a 420px maximum width, and `--shadow-pop` plus a hairline ring. The title is 17px weight 600. The scrim is neutral at `rgb(17 24 39/.45)`. The body puts 8px between its blocks, so each paragraph reads as its own part. Actions align right: Cancel is secondary. Restart is primary. Reset is danger.
- **Toast:** a centered pill 8px above the phone tab bar, using the measured tab bar height with an 85px fallback plus the safe-area inset, and 24px from the bottom from 900px. It uses `--text` as its fill, `--on-text` text, `--shadow-pop`, and weight 600. A plain message stays 3.2 s. With an action, such as Undo, it stays 8 s, the message takes 6px above and below so a two-line message clears the pill edge, and the action is an underlined 44px text button in `--on-text` that shows while the message shows. A toast with an action closes when the page changes, because its action belongs to the page that showed it; a plain message keeps its timer. A pointer over the toast and the keyboard focus in it pause the hide timer as two separate pauses, and the timer restarts only when both have left; a toast that replaces another while either pause holds stays paused. A plain message does not pause on hover. After the action runs, the focus returns to the control that opened the toast.

## Status semantics

- Dots and note icons use `--ok`, `--warn`, and `--bad`.
- Text uses `--ok-text`, `--warn-text`, and `--bad-text`.
- Notes use `--ok-soft`, `--warn-soft`, and `--bad-soft`.
- Green marks only a confirmed good outcome.
- `--data` and `--heat` mark telemetry and active heating in graphs, bars, and dots. They never color text and never replace `--warn` or `--bad`.

## Copy

These rules apply to all user-facing text in every product and every locale. This includes labels, hints, descriptions, status messages, notices, errors, confirmations, dialogs, toasts, and setup wizard text.

### Tone

Write concise, neutral, factual, and direct text. State the fact, the state, or the action. This tone overrides conversational or spoken-style guidance, including the `ux-writing` skill tone advice and ASD-STE100 sentence rules. STE applies to documentation, not UI strings.

- Use exact verbs: "returns", "requires", "increases", "requested", not "answered", "brings back", or "asked".
- Remove redundant narration. Do not repeat what the title, label, icon, or diagram already shows, and do not describe where the text appears ("from this page").
- Do not omit words that grammar or clarity needs. A short sentence must still read as correct language.
- Preserve named controls, quantities, conditions, consequences, safety warnings, and recovery actions. Shorter text keeps all of them.
- Do not use praise, filler, or exclamation marks.

### Form

- Use sentence case and active voice.
- Buttons name the action or the result.
- Errors state what happened and what to do next, with no apology.
- Status messages and notices state the current state, then the condition or the next change.
- Confirmations state the action and its consequence.
- Do not use em dashes or en dashes in visible text. English text uses straight quotes, not curly quotes.

### Locales

Apply the same tone in every locale, for example `ui/src/i18n/en.ts` and `ui/src/i18n/zh.ts`.

- Use natural grammar and the standard punctuation of each language. Chinese uses full-width punctuation and “” around control names.
- Translate the meaning, not the English word order or the English article rules.
- Keep each placeholder, such as `{0}`, and keep each named control consistent with its label in that locale.

### Products

A product with a different physical light uses product variants of the same keys, not separate copy per screen. On a power product `t()` reads the key's `_power` variant first, so shared text names the device and not a light; otherwise it reads the `_noaudio` variant first when the product has no audio, then the `_ring` variant when that variant exists. Every screen then shows the right wording automatically. A key whose `_ring` variant already omits music has no `_noaudio` variant, because the only product without audio is a ring. A variant names the main light "ring", says "the device" where a bar product says "the light bar", and keeps every placeholder, quantity, and named control. Each locale file holds the same variants.

Name each control by the product's physical light. The strip section is "LED strip" on a bar product and "LED ring" on a ring product, and its unsaved hint follows. A power-limit hint states the consequence in the product nouns: "The bar dims all colors to stay under this current." or "The ring dims all colors to stay under this current." A branch state name keeps its parenthetical: "Paused (can happen while printing)". An automatic-address hint says what the setting does without jargon: "Finds the printer again when its address changes (printer on the same Wi-Fi)."

### Hints and descriptions

A hint or description is helper text under a control, option, effect, printer state, or Home Assistant entity.

Write hints in a compact technical register, like a settings panel in professional software.

- Use one sentence when possible. State the behavior, then the related control or condition in parentheses.
- Name each quantity fully: "effect speed", "fan speed", not a bare "speed" or "the fan".
- A field label does the same: "Effect speed", not "Speed".
- Prefer exact terms: "minimum", "maximum", "increases", "decreases", "requires".
- In English, noun phrases without articles are fine when the meaning stays clear, for example "fan speed" or "Print in progress."
- Point to a related control by its label ("set minimum speed above").

### Examples

Hints:

- Not: "Speed rises with the fan. The speed above is the slowest it goes."
  Write: "Effect speed increases with fan speed (set minimum speed above)."
- Not: "Only the direct printer connection reports the fan."
  Write: "Fan speed requires the direct printer connection."
- Not: "Heater still below target temperature."
  Write: "Heater is below target temperature."

Status messages, notices, and errors:

- Not: "A firmware update from this page is running."
  Write: "A firmware update is running."
- Not: "Paused and Error can happen while printing. Each state has its own light. Change them on the Printer lights page."
  Write: "Each state has its own light. Change them on the Customize printer lights page." The diagram already shows the Paused and Error branch.
- Not: "The light bar answered with error {0}."
  Write: "The light bar returned error {0}."
- Not: "Asked the printer for a full report" or "Requested printer full report"
  Write: "Requested a full printer report"
- Not: "The bar shows idle lighting until first print state received."
  Write: "The bar shows the Idle light until the first print state arrives."
