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
- **Touch:** standard buttons, inputs, selects, header icon buttons, and rows are 44px or more. Slider hit areas are 44px. Compact exceptions are small buttons (36px), segments (38px inside a 44px track), and stepper buttons (42px). Switches are 48 by 28px and labelled by their row. New controls must be 44px unless they live inside a 44px row or track. Input text is 16px, so iOS does not zoom on focus.
- **Assets:** no web fonts and no network requests. The page works offline, and the firmware image stays small.
- **Native controls:** native `<select>`, radio, and color inputs stay.
- **Breakpoints:** Panda Status uses 360px for the Advanced word in the header, 560px for the lifecycle container query, 640px for wider grids, and 900px for header tabs. These are reference patterns, not fixed values for every product.
- **Older web views:** `ui/style.css` has the `@supports not (color: light-dark(#000, #fff))` fallback, which gives a plain light palette with the same token names. A product UI that ships on a device must have it.

## Products

Every product under `products/<name>/` must use the same tokens, type, control looks, states, responsive behavior, and copy rules.

The 360px, 560px, 640px, and 900px breakpoints, the Beacon composition, and the tab set are Panda Status reference patterns. They are not a required information architecture. A new product may use different navigation and artwork.

A new product with a light output draws its own physical device in the sticky header. Panda Status draws the Beacon bar. The drawing keeps a dark housing in both themes. Its glow uses the average LED color at run time.
While the Beacon bar or ring animates a settings profile locally, it carries `data-local` and has no 0.45 s LED color transition, so the 30 fps frames stay sharp. The glow then updates about four times per second. Other lights keep the eased device-frame drawing.

## Tokens

Most colors are `light-dark(<light>, <dark>)` values. `--accent`, `--on-accent`, and the three status dot colors have one value for both themes. Surfaces are `--canvas`, `--panel`, `--fill`, and `--fill-2`. Text runs from `--text` to `--text-4`. `--line` and `--line-strong` are hairlines. `--accent` is the one accent. `--ok`, `--warn`, and `--bad` mark outcomes.

| Token | Light | Dark | Use |
|---|---|---|---|
| `--canvas` | `#F5F6F8` | `#141518` | Page background |
| `--panel` | `#FFFFFF` | `#1C1E22` | Panels, cards, nodes, inputs, secondary buttons |
| `--fill` | `#F3F5F8` | `#25282D` | Tracks, hover rows, code and log blocks, entity kind chips |
| `--fill-2` | `#EBEEF2` | `#2D3137` | Pressed states, segmented and switch tracks |
| `--text` | `#1D1F23` | `#ECEDEF` | Primary text, progress fill |
| `--text-2` | `#4B5059` | `#B9BDC4` | Secondary text, field labels |
| `--text-3` | `#676D77` | `#8D939C` | Hints, group labels, metadata, placeholders (4.5:1 on canvas, panel, fill) |
| `--text-4` | `#A9AEB6` | `#5E646D` | Decoration only, never text or placeholders |
| `--on-text` | `#FFFFFF` | `#141518` | Text on a `--text` fill (toast, pin pill button) |
| `--line` | `rgb(17 24 39/.08)` | `rgb(255 255 255/.08)` | Hairlines |
| `--line-strong` | `rgb(17 24 39/.14)` | `rgb(255 255 255/.14)` | Input and control borders, diagram spine |
| `--accent` | `#1F63E6` | `#1F63E6` | Primary buttons, switch on, sliders (`accent-color`), meter, focus outline, selection border, preview outline |
| `--accent-hover` | `#1A55C8` | `#1A55C8` | Primary button and checked switch hover. It is darker than `--accent` in both themes, so white text keeps 4.5:1 (`#3A78EE` gave 4.1:1). |
| `--on-accent` | `#FFFFFF` | `#FFFFFF` | Text on `--accent` |
| `--thumb` | `#FFFFFF` | `#8D939C` | Off switch thumb. A token, so the plain light fallback covers it. |
| `--accent-fill` | `#2F74F5` at 10% over `#FFFFFF` (opaque) | `#2F74F5` at 18% over `#1C1E22` (opaque) | Selected fills: active desktop tab, NOW tag, selected node, selected theme and language cards |
| `--accent-soft` | `rgb(47 116 245/.10)` | `rgb(47 116 245/.18)` | Current-node halo and selected choice rows |
| `--accent-text` | `#1F63E6` | `#7AA7F5` | Accent-colored text: step number, NOW tag, active tab label |
| `--ok` / `--warn` / `--bad` | `#2FA35A` / `#E59A0B` / `#E0453A` | Same | Status dots and note icons (non-text) |
| `--ok-text` / `--warn-text` / `--bad-text` | `#1E7F43` / `#8A5A00` / `#C4362C` | `#5CC487` / `#E59A0B` / `#FF7B70` | Status text: `.msg.ok`, `.msg.bad`, `.btn.danger`, `.log .w` |
| `--ok-soft` / `--warn-soft` / `--bad-soft` | Base color at 10% alpha | Base color at 16% alpha | Note backgrounds |
| `--glow` | Set at run time | Set at run time | Average LED color (unchanged) |

Selected fills use `--accent-fill`, an opaque color equal to `--accent-soft` drawn over `--panel`. This keeps `--accent-text` at 4.5:1 or more. Plain `--accent-soft` on `--canvas` gives 4.31:1. The active desktop tab, the NOW tag, the selected node, and the selected theme and language cards use `--accent-fill`. `--accent-soft` stays for the node halo and selected choice rows.

The earlier tokens map as follows: `--chassis` becomes `--canvas`, `--well` becomes `--fill`, `--ink` to `--ink-4` become `--text` to `--text-4`, `--on-ink` becomes `--on-text`, `--seam` and `--seam-2` become `--line` and `--line-strong`, and `--ember`, `--on-ember`, and `--ember-soft` become `--accent`, `--on-accent`, and `--accent-soft`. The status `-bg` tints become `-soft`. `--panel` keeps its name.

Three values differ from the Shapeweaver system, for contrast:

- `--text-3` light is `#676D77`, not `#7A808A`. The old value reaches 3.7:1 on `--canvas`. The new value reaches 4.8:1 on `--canvas`, 5.2:1 on `--panel`, and 4.8:1 on `--fill`.
- `--accent` is `#1F63E6`, not `#2F74F5`. White text on `#2F74F5` reaches 4.25:1. White text on `#1F63E6` reaches 5.3:1.
- Focus is a 2px solid `--accent` outline, not a 35% accent ring.

## Dark mode

- The page follows `prefers-color-scheme` until the user chooses a theme. The header theme button switches between light and dark. The Device settings page has System, Light, and Dark.
- The choice persists. A small script in the head of `ui/index.html` applies the saved theme before the first paint, so the page does not flash the wrong theme.
- Tokens use `light-dark(<light>, <dark>)` values.
- `--accent` and the three status dot colors keep their values. `--accent-text`, `--ok-text`, `--warn-text`, and `--bad-text` carry text colors that reach 4.5:1 on the dark panel.
- The Beacon housing stays dark in both themes. Its body is the neutral cool gradient `#2B2E33` to `#121316`. Mini strip backgrounds are `#121316`.
- The sticky Beacon header is the only translucent surface. It uses `color-mix(in srgb, var(--canvas) 85%, transparent)` with `backdrop-filter: blur(12px)`.

## Typography

- `--face: -apple-system, BlinkMacSystemFont, "SF Pro Text", "Inter", "Segoe UI", system-ui, Roboto, "Noto Sans", "PingFang SC", "Microsoft YaHei", sans-serif`. The page loads no font.
- `--mono: ui-monospace, "SF Mono", "JetBrains Mono", Menlo, Consolas, monospace`.
- `--face-head` (serif) and `--face-num` are removed. Headings use `--face` weight 600. Big numbers use `--face` weight 600 with `tabular-nums`.
- Sizes: body 15/1.5, labels 13 (600), and metadata 12. Inputs are 16 for the iOS zoom rule. The brand is 17 and the screen title is 22. The hero state word is 26. The progress number is 48 with letter-spacing -0.02em. The setup title is 24. Editor and dialog titles are 17. Theme card names are 15.
- Letter-spacing is 0 everywhere else. Use sentence case. Do not use uppercase labels.
- Small text on a selected surface uses `--text-2`, not `--text-3`.

## Depth, radius, spacing, motion

- **Depth:** `--shadow-1` in light is `0 1px 2px rgb(17 24 39/.05)`. In dark it is none. Panels and cards use `--shadow-1` plus a `0 0 0 1px var(--line)` ring.
- **Popovers:** `--shadow-pop` in light is `0 12px 32px rgb(17 24 39/.16)`. In dark it is `0 12px 32px rgb(0 0 0/.5)`. The dialog and the toast use it.
- **Translucency:** only the sticky Beacon header is translucent. No other surface is translucent, and there are no decorative gradients. The housing gradient and its frosted highlight are part of the device drawing.
- **Radius:** `--r-sm` is 6px for kind chips and mini strips. `--r-md` is 8px for inputs, buttons, segmented controls, header icon buttons, desktop tabs, and diagram nodes. `--r-lg` is 12px for panels, notes, theme cards, and the upload box. `--r-xl` is 16px for the dialog.
- **Pill:** 999px only for switches, status pills, the preview pin pill, the NOW tag, and the toast.
- **Spacing:** 4px base (4, 8, 12, 16, 24). Rows and fields use 16px side padding. Rows are at least 56px high. The main column is 880px, the setup column is 560px.
- **Motion:** 150 to 200ms ease-out. With `prefers-reduced-motion`, all transitions and the spinner turn off, and the bar shows one still frame.

## Focus

`:focus-visible` gets `outline: 2px solid var(--accent); outline-offset: 2px`.

This is a deliberate deviation from the Shapeweaver 35% ring, because a pale ring fails as a focus indicator on a phone.

## App shell

- **Header:** brand dot and name, the device hostname, tabs, the Advanced switch, and the theme button. The brand is 17px weight 600. The hostname sits on a second line under the name in 12px mono `--text-3` and shortens with an ellipsis. The page title is `<hostname> · <product name>`, so several devices are easy to tell apart. The dot is 10px and takes `--glow`. The theme button is a 44px square secondary icon button with `--r-md`. In the Setup wizard after the first setup, a close icon button of the same look leaves the wizard. Its tooltip is "Leave the setup wizard".
- **Advanced switch:** the word "Advanced" and a switch. Below 360px a sliders icon replaces the word, so the brand keeps its room. The word stays for screen readers, and the tooltip reads "Advanced".
- **Tabs (Panda Status reference):** four tabs: Status, Lights, Home Assistant, and Settings. On phones they are a fixed bottom bar on `--panel` with a top hairline and one equal column per tab, with the icon over a 12px weight 600 label. A two-word label wraps to two centered lines. From 900px they sit in the header row as text-only tabs on one line, with no icons. The active label and icon use `--accent-text`. On desktop the active tab also gets `--accent-fill` and `--r-md`. A sub-page has no tab of its own. Its parent tab stays marked, so Customize printer lights marks Lights. Setup hides the tabs and the Advanced switch.
- **Beacon (Panda Status reference):** a sticky band under the header. It holds the drawn bar and a caption. The caption shows the Now showing title and effect, or "Setup wizard" and the step in setup. After it come an optional connection pill, the save status, and an optional preview pill with a countdown and a Stop button. The band uses 85% `--canvas` with a 12px blur and a bottom hairline. The housing is 32px high with a 16px radius, a dark cool gradient, and a glow in `--glow`. The radius matches the physical bar. The caption is 13px `--text-3` with the state in 14px weight 600 `--text`. The preview pill has a dashed `--accent` border. Its Stop button is a pill with a `--text` fill and `--on-text` text.
- **Main column:** 880px. Setup uses a 560px column and fills the Beacon one segment per step.

## Component patterns

- **Panels and rows:** panels use `--panel`, `--r-lg`, `--shadow-1`, and a `0 0 0 1px var(--line)` ring. Rows put an icon, text, and a control in one line. Each row has 14px by 16px padding and a 56px minimum height. A hairline separates rows. Values align right in `--text-2`.
- **Groups:** a group has a 24px bottom margin and a sentence-case label in 13px weight 600 `--text-3`, inset 4px.
- **Fields:** a 13px weight 600 `--text-2` label sits over the control. Inputs and selects use `--panel`, `--r-md`, 16px text, and a 44px minimum height. The border is 1px `--line-strong`. Hover changes the border to `--text-4`. Read-only fields are transparent with a dashed `--line-strong` border. An invalid field uses a `--bad` border. Password fields keep the eye button. Placeholders use `--text-3`, because they carry meaning and need 4.5:1. `--text-4` is not a placeholder color. The stepper frame is 44px high: 42px buttons inside a 1px border.
- **Buttons:** primary uses `--accent`, `--on-accent` text, and `--accent-hover` on hover. Secondary uses `--panel`, a 1px `--line-strong` border, `--shadow-1`, and `--fill` on hover. Danger uses `--bad-text` and a `--bad` border at 35%. Minimum height is 44px. The small size is 36px. Buttons use `--r-md` and weight 600.
- **Segmented control:** an `--fill-2` track with `--r-md` and 3px padding, 44px high in total. Segments are 38px high. Unpressed labels use `--text-2`. The pressed segment is `--panel` with `--shadow-1`, a `--line` ring, `--r-sm`, and `--text`.
- **Wide segmented control:** a segmented control that fills its row and splits the width into equal segments, with 7px by 4px segment padding. A label that does not fit wraps inside its segment and is never cut. It sits in a panel block with 12px by 16px padding and a hint under it. Between prints uses it: "Idle light" and "Music".
- **Switch:** a 48px by 28px pill. Off is an `--fill-2` track with a 1px `--line-strong` border and a thumb with a small shadow. The off thumb is `--thumb`: white in light and gray in dark, so it does not look like a hole. On is an `--accent` track with a white thumb. A disabled switch has 45% opacity, a not-allowed cursor, and no hover change. The hint in its row tells why it is disabled.
- **Notes:** notes use the matching `-soft` background and `--r-lg`. A 1px inset ring uses the status color at 22%. The icon uses the base status color. Info notes use `--panel` with a normal panel ring and a `--text-3` icon. A dismiss button stays secondary and compact.
- **Source choice rows:** a radio or a pressed button in a 56px row with an icon, a bold name, and a note. The light data source picker and "What the bar shows" (My color or Music) use them. The selected row gets `--accent-soft` and a 3px inset `--accent` bar. The note and the recommended tag turn to `--text-2`. The radio stays native at 20px. Rows at the panel edge follow the panel's outer corners.
- **Lifecycle diagram:** below a 560px container it is a vertical spine: Idle, Preparing, Heating, Printing, Finished. Paused and Error sit to the right of Printing on a dashed branch. From 560px it is one row of five nodes, with Paused and Error under Printing on a dashed fork. Nodes use `--panel`, `--r-md`, and a hairline. Branch nodes have a dashed `--text-4` border. The NOW node keeps a `--panel` fill unless it is also selected. It has a 1.5px `--accent` border, a 3px `--accent-soft` halo, and a 12px weight 600 `--accent-text` Now tag on `--accent-fill`. A selected node has an `--accent-fill` fill and a 1.5px `--accent` border, with no halo. State precedence: NOW, then selected, then preview. A node can show the NOW and selected looks together. A previewed node adds a 2px dashed `--accent` outline at 4px offset. The Printing progress is a 3px `--text` line along the bottom edge. Each node previews its light as a dark mini strip on a bar product, or on a ring product as a dark 36px ring (`#121316`, no glow) of the product LED count, centered between the stage name and the summary instead of the strip.
- **Theme cards:** four theme cards, only on the Lights page with a printer source. There is no Custom card. On a phone they use two columns. From 640px all four sit in one row. A card is selected when the printer lights match its theme. When they match no theme, no card is selected and a hint under the cards says that a theme replaces them. A pick saves at once. Cards use `--panel`, `--r-lg`, `--shadow-1`, and a hairline ring. Each card previews the theme's Printing light as a dark mini strip (`#121316`) on a bar product, or on a ring product as a dark 56px ring (`#121316`, no glow) of the product LED count instead of the strip, with a 15px weight 600 name and a 12px `--text-3` note. The selected card gets `--accent-fill` and a 1.5px `--accent` ring drawn with `box-shadow`, so the layout does not shift. Its note turns to `--text-2`. The language cards in setup use the same selected look. A small secondary link button with a chevron sits under the cards at the right: "Customize printer lights".
- **Back link:** a sub-page starts with a link to its parent above the title, for example "Back to Lights". It is a left chevron and the parent name in weight 600 `--accent-text`, 44px high, with a `--fill` hover and `--r-md`. The title under it has no top margin.
- **Now showing row:** the last row of the Lights top panel. An eye icon, a 13px weight 600 `--text-3` "Now showing" label, then the bold source in `--text` and " · " with the effect in `--text-2`. The reason is one small hint sentence under it. A preview or the color test adds a small secondary Stop button at the right. A live printer error shows the bold source in `--bad-text`.
- **Save status:** the at-once save state of the Lights page, in the Beacon caption. It is plain weight 600 text with a 16px icon and no fill or border. "Saving…" has a spinning loader in `--text-3`. "Saved" has a check in `--ok-text` and shows for 2 s. "Not saved" has an alert icon in `--bad-text` and shows for 5 s, with a toast that gives the reason. It sits at the right edge of the caption unless the connection pill is there. Setup hides it.
- **Save bar:** a page with a draft, such as Customize printer lights, shows a floating save bar while the draft has edits. It is sticky 88px above the bottom on phones, over the tab bar, and 16px from 900px. It uses `--panel`, `--r-lg`, `--shadow-pop`, a `--line-strong` ring, and weight 600. It reads "Unsaved changes" with Discard and a primary Save. When the saved settings change elsewhere, it reads "Changed elsewhere" in `--warn-text` and Reload replaces Discard.
- **LED strip section:** a group on the Device settings page that shows only with Advanced. Its rows are the number of LEDs with a stepper, the color order select with a Test button beside it, the Reverse direction switch, and the power limit slider with its mA value and a hint. A disabled stepper button has 45% opacity and no hover change. The section has its own small primary Save, disabled until a field changes, and a Discard that shows only with changes. The hint beside them reads "Unsaved strip changes" while a change waits.
- **Entity list:** three columns for the kind chip, the name, and the value. The kind chip uses `--fill`, `--r-sm`, and 12px weight 600 `--text-3`. The entity id uses `--mono` in `--text-3`. The value uses `--text-2` with tabular numbers. Rows are separated by hairlines.
- **Log and code blocks:** `--mono` at 12px on `--fill`. Code uses `--r-md` and `--text-2`. The log uses the bottom corners of its panel and a top hairline. Log warnings use `--warn-text`.
- **Dialog:** a native `<dialog>` with `--panel`, `--r-xl`, 24px padding, a 420px maximum width, and `--shadow-pop` plus a hairline ring. The title is 17px weight 600. The scrim is neutral at `rgb(17 24 39/.45)`. Actions align right: Cancel is secondary. Restart is primary. Reset is danger.
- **Toast:** a centered pill at the bottom. It uses `--text` as its fill, `--on-text` text, `--shadow-pop`, and weight 600.

## Status semantics

- Dots and note icons use `--ok`, `--warn`, and `--bad`.
- Text uses `--ok-text`, `--warn-text`, and `--bad-text`.
- Notes use `--ok-soft`, `--warn-soft`, and `--bad-soft`.
- Green marks only a confirmed good outcome.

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

### Hints and descriptions

A hint or description is helper text under a control, option, effect, printer state, or Home Assistant entity.

Write hints in a compact technical register, like a settings panel in professional software.

- Use one sentence when possible. State the behavior, then the related control or condition in parentheses.
- Name each quantity fully: "effect speed", "fan speed", not a bare "speed" or "the fan".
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
