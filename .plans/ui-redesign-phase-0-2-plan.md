# UI redesign, phases 0 to 2: per-family bundles, device-first instruments, shared controls

## Context

### Goal

Implement the approved visual redesign of the device UI ("Device first, quiet instrument around it") in three phases:

- **Phase 0, budget split.** Each family bundle carries only its own strings and CSS.
- **Phase 1, instruments.** CSS token pass for all families. A header brand mark with the family icon and a device light dot for every family. A new `power.indicator` firmware field. The Power instrument block. The Heater console.
- **Phase 2, light and shared controls.** Custom range sliders. The Status hero power footer and heat-up bars. Quick color swatches. A segmented level meter. Device settings summary icons and status dots. A setup progress track.

### User decisions (binding)

- The header shows the **family icon, then the device light dot**, for every family. Light family: icon `lightbulb`, dot `--glow`. Power: icon `power`, dot mirrors the PWR status LED. Heater: icon `flame`, dot mirrors the Power key LED (`h.leds.power`).
- The firmware exposes **`power.indicator`** in the web state document. The UI must not copy the firmware priority logic.
- The fixed P2 ceiling (8.1 A) is **not** exposed. The Power load bar shows only when the user configured `limit_w` or `sustained_w`.
- **Physical port order** (user photo of the unit, front port face, left to right): USB-C (input, not drawn), USB2, USB1. The AC outlet (C13) is a cable at the back left. Faceplate tile order: **Relay (AC outlet), USB2, USB1**.
- `--accent` `#1F63E6` stays the only interactive color in all families.
- Scope boundary: the lifecycle NOW connector and the theme-card mini housing were not assigned to phases 0 to 2. They are not in this plan.

### Constraints

- Each family bundle is limited to 96 KiB gzip (`ui/pack.cjs`). Run 1 baseline: light 87.0 KiB, power 70.6 KiB, heater 71.5 KiB. Step 0.1 measures the real baseline.
- WebSocket state arrives at a maximum of 4 Hz. All blink, pulse, and transition motion runs in CSS on the client.
- No web fonts, images, or extra HTTP requests. Keep the `@supports not (color:light-dark(#000,#fff))` fallback complete.
- Touch targets are 44 px (`.interface-design/system.md`). Letter-spacing is 0. No `vw` font sizes.
- Project rules (`AGENTS.md`):
  - Every new file starts with the SPDX lines and a purpose comment.
  - Every added or modified declaration gets a comment.
  - All UI copy lives in `ui/src/i18n/en.ts` and `zh.ts` and follows the Copy rules (no em or en dashes, straight quotes).
  - Use bun only.
  - Never flash, OTA, or install to a device.
- Test rules: `/home/dev/.pi/agent/instructions/tests.md`. Each test file header states the contract, the defect, and why no stronger test exists.
- Risk class:
  - `power.indicator` adds a member to a public wire format: **critical**. It needs an independent reviewer pass and focused validation after review.
  - The UI work is **complex**.
- Work on branch `main`. Commit at the end of each phase. Stage only the files of that phase. Leave `.plans/` untracked.

### Key code facts

- Family build switch: `__PD_FAMILY__` (`ui/vite.config.ts` define; `ui/src/env.d.ts`). `heater.css` loads as `import heaterCss from './heater.css?inline'` and renders as `<style>{heaterCss}</style>` only in the heater build (`ui/src/app.tsx`). Phase 0 uses the same mechanism for `light.css` and `power.css`.
- `ui/src/i18n/en.ts` structure:
  - Lines 5 to 419: unconditional keys.
  - Lines 420 to 956: one block gated `!== 'heater'`. Lines 423 to 823 hold light keys. Line 824 is `ha_state_topic`. Lines 825 to 954 hold power keys.
  - Lines 957 to 1249: the heater block.
  - `ui/src/i18n/zh.ts` has the same blocks at lines 417 and 950.
- Usage analysis of the `!== 'heater'` block (done during planning):
  - Exactly six keys are used by both the light and power builds: `ha_connecting`, `ha_cant`, `chk_ha_addr`, `chk_ha_run`, `chk_ha_user`, `chk_ha_lan`. `Setup.tsx` and `PowerSetup.tsx` use them.
  - `ha_state_topic` is used only in the power branch of `HomeAssistant.tsx`.
  - Every other key in lines 423 to 823 is light-only. Every key in lines 825 to 954 is power-only.
- PWR LED priority: `pwr_indicator_state(const pwr_snapshot_t *s, bool hotspot)` in `products/pwr/main/pwr_indicator_logic.c:32-53`. `hotspot` is `net.ap_on && !net.sta_connected` (`pwr_indicator.c:118-119`).
- `pwr_state_add_json()` (`products/pwr/main/pwr_web.c:227`) feeds both `/api/state` and the Home Assistant state topic (`pwr_ha.c:283`). The indicator goes in `pd_ext_state_json()` (`pwr_web.c:257-262`), so the HA payload does not change.
- Breath chamber scale maximum: `BREATH_TARGET_MAX_C` = 60 (`products/breath/main/breath_board.h:138`).
- The Status printer-link dot tone map is at `ui/src/screens/Status.tsx:201`. The Wi-Fi tone is `wfTone` at `ui/src/screens/Device.tsx:183`.

## Steps

### Phase 0: per-family bundles

1. **Record the baseline.**
   - Run `cd ui && bun install --frozen-lockfile && bun run build` on the unmodified tree.
   - Record the three `gzip N bytes` lines.
   - Start `python3 ui/devserver.py --product status` and `cd ui && bun run dev`. Save screenshots at 390 px and 1280 px, light theme, of Status, Lights, Customize printer lights (`#plights`), Settings with every group open, and Setup (`#setup`).
   - Repeat with `--product pwr` (`bun run dev:power`: Power, Settings, Setup) and `--product breath` (`bun run dev:heater`: Heater, Settings).
   - Done when: three byte counts and the screenshot set exist in the session notes.

2. **Split `ui/src/i18n/en.ts` into light, power, and heater blocks.**
   - Move `ha_connecting`, `ha_cant`, `chk_ha_addr`, `chk_ha_run`, `chk_ha_user`, `chk_ha_lan` into the unconditional part, directly before the current line 420 comment. Add the comment `/* Home Assistant setup copy of the light and power wizards. */`.
   - Replace the `!== 'heater'` block with two blocks, in this order:
     - `...(typeof __PD_FAMILY__ === 'undefined' || __PD_FAMILY__ === 'light' ? { ... } : {}),` holding the remaining keys of lines 423 to 823. Comment: `/* Light-only copy: only the light build and the unit tests keep it. */`.
     - `...(typeof __PD_FAMILY__ === 'undefined' || __PD_FAMILY__ === 'power' ? { ... } : {}),` holding `ha_state_topic` and lines 825 to 954. Comment: `/* Power-only copy: only the power build and the unit tests keep it. */`.
   - Keep the key order and the per-key comments inside each block.
   - Done when: `bunx tsc --noEmit` passes, and `rg -n "__PD_FAMILY__ !== 'heater'" ui/src/i18n/en.ts` returns nothing.

3. **Apply the same split to `ui/src/i18n/zh.ts`.**
   - Put each zh entry in the block that holds the same key in `en.ts`. The six shared setup keys go to the unconditional part.
   - Done when: `bunx tsc --noEmit` passes, and the test of step 4 passes its zh check.

4. **Add `ui/src/lib/familyCopy.test.ts`.**
   - Model it on `ui/src/lib/heaterCopy.test.ts`. Use `// @ts-nocheck`, the `matchMedia` save and restore, and a `familyBuild(file, fam)` helper. The helper compiles with `Bun.build` and `define: { __PD_FAMILY__: JSON.stringify(fam) }`, then imports the output through a data URL.
   - Header comment:
     - Contract: every dictionary key that a light-only or power-only file names as a string literal resolves in the dictionary of its own family build, and every zh key of a family build has an en key in that build.
     - Defect: a key in the wrong family block renders as its raw key name, or a zh entry in the wrong block silently falls back to English.
     - Why no stronger test: `heaterCopy.test.ts` covers only the heater build, and `tsc` sees every gated key.
   - Fixtures:
     - `LIGHT_FILES`: `../screens/Status.tsx`, `../screens/Lights.tsx`, `../screens/PrinterLights.tsx`, `../screens/Setup.tsx`, `../parts/Beacon.tsx`, `../parts/Lifecycle.tsx`, `../parts/ThemeCards.tsx`, `../parts/MusicBlock.tsx`, `../parts/StripSettings.tsx`, `../parts/LightDeviceSettings.tsx`, `../parts/ProfileFields.tsx`, `../parts/LedStrip.tsx`, `../parts/SourcePicker.tsx`, `../parts/PowerSwitch.tsx`, `../parts/Automation.tsx`, `../parts/PrinterAddress.tsx`, `./fx.ts`, `./now.ts`, `./autoLight.ts`, `./themes.ts`, `./fwError.ts`.
     - `POWER_FILES`: `../screens/Power.tsx`, `../screens/PowerSetup.tsx`, `../parts/MeterGraph.tsx`, `../parts/TouchLink.tsx`, `../parts/Protection.tsx`, `./power.ts`.
   - Test 1, per family:
     - Read each file as text.
     - Collect every match of `/'([a-z][a-z0-9_]*)'/g` whose capture is a key of the unit-test `en` import, which holds every block.
     - Assert each key resolves in that family's built `en`: light requires `k in dict`; power requires `k in dict || k + '_power' in dict`.
     - On failure, report the file and the key.
     - If a literal that is not a `t()` key fails, add it to `const IGNORE: string[]`, with a comment that names the call site.
   - Test 2, per family: every key of the built `zh` dictionary is a key of the built `en` dictionary.
   - Prove the test can fail:
     - Move `pw_relay` temporarily into the light block: Test 1 must fail for power.
     - Move one light zh entry into the power block: Test 2 must fail.
     - Restore both.
   - Done when: `cd ui && bun test src/lib` passes, and both break checks failed as expected.

5. **Move light-only and power-only rules out of `ui/style.css`.**
   - Create `ui/src/light.css` and `ui/src/power.css`, each with the SPDX header and a purpose comment. Pattern: `ui/src/heater.css`.
   - Move each rule with its comment. Keep the source order inside each file.
   - Move to `light.css` (current `ui/style.css` lines):
     - Lines 100 to 121: `.beacon`, `.housing`, `.strip`, `.cap`, `.capmain`, `.caplive`, `.pinpill`.
     - Lines 157 to 161: `input[type=range]`. Every range input lives in a light file.
     - Lines 221 to 270: lifecycle, from `.lifewrap` to the end of the `@container` block.
     - Lines 272 to 293: `.themes`, `.theme`, `.mini`, `.thst`.
     - Lines 294 to 305: `.editor`, `.edhead`, `.form2`, `.color`, `input[type=color]`, `.inrow`.
     - Line 313: `.srcs`.
     - Lines 378 to 383: `.setup details.srcmore`.
     - Lines 395 to 398: `.navhint`.
     - Lines 431 to 435: `.strip i` transition and `.connpill`.
     - Lines 448 to 449: `.warnchip`.
     - Lines 451 to 455: `.row.sumrow`.
     - Lines 458 to 477: `.nowrow` through the `.savepill` 359 px media query.
     - Lines 482 to 483: `.segrow`.
     - Lines 488 to 489: `.hint.strong`.
     - Lines 492 to 510: `.mini.edstrip` through `.micstate`.
     - Lines 513 to 521: `.tsel`, `.ctlpair`, `.row:has(>.ctlpair)`, `.inrow .val`, `.inrow.wrap`.
     - Lines 524 to 571: `.srcdetail` through `html[data-screen=plights]`.
     - Lines 574 to 619: ring products, `.logohouse`, `.mini.logostrip`, `.ltabs`.
   - Keep in `style.css`: `.row>select,.ctlpair select` (line 512), `.panel .topline`, `.linkrow`, `.fieldhint`, `.hint.pad`, `.seg.wide`, `.stepper` rules, `.choice` rules, `.lnk`, `.hero`, `.pct`, `.track`, `.facts`, `.gtop`/`.gbot`/`.gx`/`.gempty`, `.pwgrid`, `.pwmsg`.
   - Move to `power.css`: `.pwbig`, `.pwfacts`, `.pwgraph`, `.pwgraph .plot`, `.pwgraph svg`, `.pwgraph .gline`, `.pwgraph .garea`.
   - In `ui/src/app.tsx`:
     - Add `import lightCss from './light.css?inline';` and `import powerCss from './power.css?inline';`.
     - Render `{__PD_FAMILY__ === 'light' && fam === 'light' ? <style>{lightCss}</style> : null}` and `{__PD_FAMILY__ === 'power' && fam === 'power' ? <style>{powerCss}</style> : null}` next to the heater `<style>`. Comment each line.
   - Done when:
     - `bun run build` passes.
     - The light page HTML in `ui/dist/light/index.html` contains `.pwgraph` zero times.
     - The power and heater pages contain `.beacon` zero times. Check with `rg -c`.
     - For each class in `light.css`, the command `rg -l "class(Name)?=[^>]*\b<class>\b" ui/src --glob '!**/{Status,Lights,PrinterLights,Setup,Beacon,Lifecycle,ThemeCards,MusicBlock,StripSettings,LightDeviceSettings,ProfileFields,LedStrip,SourcePicker,PowerSwitch}.tsx'` returns nothing.

6. **Verify Phase 0 and commit.**
   - Run `bunx tsc --noEmit`, `bun test src/lib`, and `bun run build`.
   - Retake the step 1 screenshots and compare them. Each page must look the same. Any difference is a cascade-order defect from the move: fix it by placing the moved rule correctly.
   - Commit `ui: split strings and styles per product family`.
   - Done when: every bundle is smaller than its baseline, the report lists the byte differences, and the screenshots match.

### Phase 1: tokens, brand mark, indicator, power and heater instruments

7. **Add the indicator wire name to the pure PWR logic.**
   - In `products/pwr/main/pwr_indicator_logic.h`, declare: `/** Returns the wire word of a state for power.indicator: "off", "relay_on", "link_error", "hotspot", "bind", "ota", "alert", or "trip". A value outside the enum returns "off". */ const char *pwr_indicator_name(pwr_ind_state_t state);`
   - In `pwr_indicator_logic.c`, implement it as a `switch` that returns those literals, with `default: return "off";`.
   - In `test/host/pwr_indicator/test_pwr_indicator.c`:
     - Add `test_names`. Assert each of the eight literals with `strcmp`, and assert `(pwr_ind_state_t)99` returns `"off"`.
     - Add invariant (5) to the file header: the wire words are frozen API (`products/pwr/API.md`, `power.indicator`).
     - Add `RUN(test_names);`.
   - Done when: `bash test/host/pwr_indicator/run.sh` passes, and a swapped return value makes it fail.

8. **Add `indicator` to the web state document only.**
   - In `products/pwr/main/pwr_web.c`:
     - Include `pwr_indicator_logic.h`.
     - Rewrite `pd_ext_state_json()`:
       1. Call `pwr_state_add_json(root, &capture->power)`. On false, return false.
       2. Call `pd_net_status(&net)`.
       3. Get the power object with `cJSON_GetObjectItemCaseSensitive(root, "power")`.
       4. Return `power != NULL && cJSON_AddStringToObject(power, "indicator", pwr_indicator_name(pwr_indicator_state(&capture->power, net.ap_on && !net.sta_connected))) != NULL`.
     - Comment the locals. Update the function comment: the indicator is the last member of `power`, and the HA state topic does not carry it.
   - In `test/host/pwr_web/stubs/stubs.c`, add `pd_net_status_t fake_net;` and `void pd_net_status(pd_net_status_t *out) { *out = fake_net; }`, each with a doc comment.
   - In `test/host/pwr_web/run.sh`, add `"$PWR/pwr_indicator_logic.c"` to the gcc sources.
   - In `test/host/pwr_web/test_pwr_web.c`, add `test_state_indicator` with the contract, defect, and why-no-stronger-test comment, then `RUN(test_state_indicator);`. Cases:
     - Zero snapshot, zero `fake_net`: `"off"`.
     - `relay=true`, `fake_net.ap_on=true`, `sta_connected=false`: `"hotspot"`.
     - The same with `sta_connected=true`: `"relay_on"`.
     - `lockout=true` with the hotspot: `"trip"`.
     - In each case, `indicator` is the last child of `power`.
     - `pwr_state_add_json()` alone yields no `indicator` member.
   - Done when:
     - `bash test/host/pwr_web/run.sh` and `bash test/host/pwr_ha/run.sh` pass.
     - `./tools/build.sh pwr` passes when Docker is available. If Docker is not available, report that the firmware build is unverified.

9. **Document and mock the field.**
   - In `products/pwr/API.md`, "State document":
     - Add `"indicator": "off"` after `"relay_persist_ok": true` in the JSON example.
     - In the `relay_persist_ok` row, remove "Last member of the `power` object.".
     - Add the row: `` | `indicator` | Last member of the `power` object, in `GET /api/state` and the WebSocket `state` message only. The status LED state as one word, highest priority first: `trip`, `alert`, `ota`, `bind`, `hotspot`, `link_error`, `relay_on`, `off`. `hotspot` means the hotspot runs and the station is not connected. The Home Assistant state topic does not carry it. | ``.
   - In `ui/devserver.py`:
     - Add `def indicator(self, touch: dict) -> str` with a docstring that names `pwr_indicator_logic.c`. Apply the same priority: `self.lockout`; `self.alerts`; `self.ota`; `touch["state"] == "binding"`; `self.ap_on and not self.wifi["connected"]`; `(touch["state"] == "lost" or touch["channel_conflict"]) and not touch["reachable"]`; `self.relay`.
     - In `power_doc`, compute `touch = self.touch_doc(now)` once. Use it for `"touch"` and add `"indicator": self.indicator(touch)` as the last key.
   - In `ui/src/api/types.ts`:
     - Add `export type PwrIndicator = 'off' | 'relay_on' | 'link_error' | 'hotspot' | 'bind' | 'ota' | 'alert' | 'trip';` with a comment.
     - Add `indicator: PwrIndicator;` as the last member of `PowerSnap`, with a comment.
   - Done when: `python3 test/host/pwr_web/test_mock.py` passes, `bunx tsc --noEmit` passes, and `curl -s localhost:8080/api/state` on `--product pwr` shows `"indicator"`.

10. **Apply the token pass in `ui/style.css`, including the fallback block.**
    - Tokens:
      - `--canvas:light-dark(#EFF1F4,#0D0F12)`.
      - `--panel:light-dark(#FFFFFF,#16191E)`.
      - `--text-3:light-dark(#60666F,#8D939C)`.
      - `--ok-text:light-dark(#1B7A41,#5CC487)`.
      - `--accent-fill` dark becomes `color-mix(in srgb,#2F74F5 18%,#16191E)`.
      - `--r-sm:4px;--r-md:6px;--r-lg:8px;--r-xl:12px`.
    - New tokens, each with a comment:
      - `--well:light-dark(#EBEEF2,#101216)`: recessed tracks, meters, graph plots, code, and logs.
      - `--edge:light-dark(transparent,rgb(255 255 255/.05))`: the dark top edge of panels and summaries.
      - `--data:light-dark(#1B9BC0,#4CC3E0)`: telemetry strokes and fills, never text.
      - `--heat:light-dark(#E8662A,#FF8A4C)`: active heating, never text.
    - Fallback block: `--canvas:#EFF1F4;--text-3:#60666F;--ok-text:#1B7A41;--well:#EBEEF2;--edge:transparent;--data:#1B9BC0;--heat:#E8662A`.
    - Use `--well` instead of `--fill` in `.track`, `.meter`, `.code`, and `.log`. Add `background:var(--well)` to `.pwgraph svg` (`power.css`) and `.hband svg` (`heater.css`, which replaces its `--fill`).
    - Add `inset 0 1px 0 var(--edge)` as the last shadow of `.panel` and `.sect>summary`.
    - `.pct`: remove `letter-spacing:-.02em`, and remove `letter-spacing:0` from `.pct small`.
    - `.hero-row`: add `flex-wrap:wrap`.
    - Hover gating:
      - Wrap every `:hover` rule in place as `@media (hover:hover){<rule>}` on one line. This covers `style.css`, `light.css`, `power.css`, and `heater.css` (`.hkey:hover`).
      - Inside `@media (min-width:900px)`, nest the same wrapper.
    - Add `html{-webkit-tap-highlight-color:transparent}`.
    - Add `:active` rules, each beside its hover rule in the file that holds it:
      - `background:var(--fill-2)`: `.btn:active:not(:disabled):not([aria-disabled=true])`, `.iconbtn:active`, `.stepper button:active:not(:disabled)`, `.choice:active`, `.note .dismiss:active`, `.sect>summary:active`, `.backlink:active`, `.ltabs button:active`, `.chip:active`, `.theme:active`, `.big2 button:active`, `button.node:active`, `a.node:active`.
      - `.btn.primary:active:not(:disabled):not([aria-disabled=true]){background:var(--accent-hover)}`.
      - `.seg button:active:not([aria-pressed=true]){background:var(--fill)}`.
      - `.toastact:active{background:color-mix(in srgb,var(--on-text) 22%,transparent)}`.
      - `.hkey:active{background:#3A3E45}`.
    - Phone tab pill:
      - `.tabs a .ic{box-sizing:content-box;padding:4px 16px;border-radius:999px}`.
      - `.tabs a[aria-current=page] .ic{background:var(--accent-fill)}`.
      - Measure the tab bar at 375 px with two-line labels. Replace every `77px` fallback (`rg -n '77px' ui/style.css`) with the measured height.
    - Add shared instrument rules, each with a comment:
      - `.console{margin-bottom:24px}`.
      - `.console>:first-child{border-radius:var(--r-lg) var(--r-lg) 0 0}`.
      - `.console>.hero{margin-bottom:0;border-radius:0 0 var(--r-lg) var(--r-lg)}`.
      - `.herofoot{margin:20px -20px -20px;border-top:1px solid var(--line)}`.
    - Move `@media (min-width:900px){.hcols{display:grid;grid-template-columns:1fr 1fr;gap:24px;align-items:start}}` from `heater.css` to `style.css`. Keep `.hcols>.hgrp{margin-top:24px}` in `heater.css`.
    - Done when:
      - `rg -n ':hover' ui/style.css ui/src/*.css | rg -v 'hover:hover'` returns nothing.
      - `rg -n 'letter-spacing:-' ui/style.css ui/src/*.css` returns nothing.
      - `bun run build` passes.

11. **Add the brand mark for every family.**
    - Create `ui/src/parts/BrandMark.tsx` with `export function BrandMark(): JSX.Element | null`. It reads `family`, `reach`, `powerState`, and `heaterState` from the store.
      - `loading` and `bad`: return null.
      - `light`: `<Icon i={lightbulb} />`, then `<i class="bdot glow" aria-hidden="true" />` while `reach.value`. Otherwise `<i class="bdot" data-off="" aria-hidden="true" />`.
      - `power` (guard: `__PD_FAMILY__ === 'power'`):
        - `<Icon i={power} />`, then nothing until `powerState.value` exists.
        - While `reach.value`: `<i class="bdot" data-ind={p.indicator} role="img" aria-label={label} title={label} />`, where `label = indLabel(p.indicator, p.protect.alerts)`.
        - While unreachable: `<i class="bdot" data-off="" role="img" aria-label={t('ind_unknown')} title={t('ind_unknown')} />`.
      - `heater` (guard: `__PD_FAMILY__ === 'heater'`):
        - `<Icon i={flame} />`, then nothing until `heaterState.value` exists.
        - While `reach.value`: `<i class="led" aria-hidden="true" data-l={h.leds.power} style={{ '--c': '#FF5A4F' }} />`.
        - While unreachable: the `data-off` dot.
    - In `ui/src/lib/power.ts`:
      - Add `export function alertName(a: string): string`. It returns `t('al_welded_relay')` or `t('al_meter_fail')` for those two words, else `t('al_other', a)`. Use it in the alert notes of `Power.tsx`.
      - Add `export function indLabel(k: PwrIndicator, alerts: string[]): string`. It maps each value to `ind_<value>`; `alert` passes `alertName(alerts[0] ?? '')`.
    - In `ui/src/app.tsx`, replace the brand ternary with `<BrandMark />` before `<span class="bname">`. Remove the unused icon imports.
    - CSS, each rule with a comment:
      - `style.css`:
        - Replace `.brand i{...}` and `.brand{min-width:0}.brand i{flex:none}` with `.brand{min-width:0}`.
        - Replace the `html[data-family=power] .brand .ic,...` rule with `.brand .ic{color:var(--text-2)}`.
        - Add `.bdot{position:relative;flex:none;width:10px;height:10px;border-radius:50%}`.
        - Add `.bdot[data-off]{background:transparent;box-shadow:inset 0 0 0 1.5px var(--text-3)}`.
      - `light.css`: `.bdot.glow{background:var(--glow);box-shadow:0 0 10px var(--glow)}`.
      - `power.css`:
        ```css
        .bdot[data-ind]{background:#4A4E55;box-shadow:inset 0 0 0 1px var(--line-strong)}
        .bdot[data-ind]::after{content:"";position:absolute;inset:0;border-radius:50%;background:var(--c);box-shadow:0 0 10px var(--c),inset 0 0 0 1px var(--line-strong);opacity:0}
        .bdot[data-ind=trip],.bdot[data-ind=alert]{--c:#FF5A4F}
        .bdot[data-ind=ota],.bdot[data-ind=bind]{--c:#4DABF7}
        .bdot[data-ind=hotspot]{--c:#F1F3F5}
        .bdot[data-ind=link_error]{--c:#FFA94D}
        .bdot[data-ind=relay_on]{--c:#3DDC84}
        .bdot:is([data-ind=trip],[data-ind=link_error],[data-ind=relay_on])::after{opacity:1}
        .bdot[data-ind=bind]::after{animation:pblink .5s steps(1,end) infinite}
        .bdot[data-ind=alert]::after{animation:pblink 1s steps(1,end) infinite}
        .bdot[data-ind=hotspot]::after{animation:pblink 2s steps(1,end) infinite}
        .bdot[data-ind=ota]::after{animation:ppulse 1.5s linear infinite}
        @keyframes pblink{0%{opacity:1}50%{opacity:0}100%{opacity:0}}
        @keyframes ppulse{0%{opacity:0}50%{opacity:1}100%{opacity:0}}
        @media (prefers-reduced-motion:reduce){.bdot:is([data-ind=bind],[data-ind=alert],[data-ind=hotspot],[data-ind=ota])::after{animation:none;opacity:0}.bdot:is([data-ind=bind],[data-ind=alert],[data-ind=hotspot],[data-ind=ota]){box-shadow:inset 0 0 0 2px var(--c)}}
        ```
    - Copy: add to the en power block, and add the zh entries to the zh power block:
      | Key | en | zh |
      |---|---|---|
      | `ind_trip` | `Status light red. Protection tripped.` | `状态灯红色。保护已跳闸。` |
      | `ind_alert` | `Status light blinking red. {0}.` | `状态灯红色闪烁。{0}。` |
      | `ind_ota` | `Status light pulsing blue. Firmware update running.` | `状态灯蓝色呼吸闪烁。固件更新中。` |
      | `ind_bind` | `Status light blinking blue. Touch pairing window open.` | `状态灯蓝色闪烁。Touch 配对窗口已打开。` |
      | `ind_hotspot` | `Status light blinking white. Hotspot on without Wi-Fi.` | `状态灯白色闪烁。热点已开启，未连接 Wi-Fi。` |
      | `ind_link_error` | `Status light amber. Touch not reachable.` | `状态灯琥珀色。无法连接 Touch。` |
      | `ind_relay_on` | `Status light green. Relay on.` | `状态灯绿色。继电器已开。` |
      | `ind_off` | `Status light off. Relay off.` | `状态灯熄灭。继电器已关。` |
      | `ind_unknown` | `Status light unknown. Can't reach the device.` | `状态灯未知。无法连接设备。` |
    - Add `../parts/BrandMark.tsx` to `POWER_FILES` in `familyCopy.test.ts`.
    - Done when:
      - `tsc`, `bun test src/lib`, and `bun run build` pass.
      - On devserver `--product pwr` with `--pwr-scenario` `tripped`, `touch-lost`, and `ota`, the dot shows red steady, amber, and a blue pulse.
      - Stopping the mock shows the hollow ring.
      - Each family header shows the icon, the dot, and the name at 320 px without overlap.

12. **Add the pure power helpers, with tests.**
    - In `ui/src/lib/power.ts`:
      - `export function wattsText(w: number): string`. Comment: whole watts from 100 W, one decimal below. Body: `const r = Math.round(w * 10) / 10; return r < 100 ? r.toFixed(1) : String(Math.round(w));`.
      - `export interface Load { ref: number; pct: number; fill: number; tone: '' | 'warn' | 'bad' }`.
      - `export function loadLevel(w: number | null, limits: (number | null)[]): Load | null`.
        - Return null when `w === null` or no limit is a positive number.
        - Otherwise: `ref` = the smallest positive limit; `pct = Math.round(w * 100 / ref)`; `fill = Math.min(100, w * 100 / (ref * 1.25))`; `tone` is `'bad'` when `w >= ref`, `'warn'` when `w >= ref * 0.8`, else `''`.
    - In `ui/src/lib/graph.ts`:
      - Move `MIN_TOP`, `STEPS`, and `graphTop` from `MeterGraph.tsx`.
      - Add `export function powerAxis(max: number, limit: number | null): { top: number; line: number | null }`.
        - With `base = graphTop(max)`: when `limit !== null && limit > 0 && limit <= base * 1.5`, return `{ top: graphTop(Math.max(max, limit)), line: limit }`.
        - Otherwise return `{ top: base, line: null }`.
    - Tests, appended to `ui/src/lib/power.test.ts` and `ui/src/lib/graph.test.ts`, with header contract lines:
      - `wattsText`: `0` gives `'0.0'`; `99.94` gives `'99.9'`; `99.96` gives `'100'`; `1234.4` gives `'1234'`.
      - `loadLevel(500, [null, null])` gives null. `loadLevel(null, [1000])` gives null.
      - `loadLevel(799, [1000, null])` gives tone `''`. `800` gives `'warn'`. `1000` gives `'bad'`.
      - `loadLevel(500, [2000, 1000])` gives `ref` 1000, `pct` 50, `fill` 40.
      - `powerAxis(40, null)` gives `{ top: 50, line: null }`.
      - `powerAxis(40, 60)` gives `{ top: 80, line: 60 }`.
      - `powerAxis(40, 1500)` gives `{ top: 50, line: null }`.
      - `powerAxis(0, null)` gives `{ top: 10, line: null }`.
    - Check each new test by breaking the threshold or the 1.5 factor once.
    - Done when: `bun test src/lib` passes, and each break made a test fail.

13. **Rebuild the Power page as an instrument block.**
    - Rewrite the JSX of `ui/src/screens/Power.tsx`. Keep the hooks, `relay()`, `savePwr()`, `checkDur()`, and the trip text logic.
    - `<h1 id="h-pw" class="vh">`.
    - The trip, alert, and persist notes stay first. Alerts use `alertName()`.
    - `<div class="console">` holds:
      - **Faceplate** `<div class="pface" role="group" aria-label={t('pw_outputs')}>`, with tiles in this order:
        1. **Relay tile:** `<button type="button" class="ptile" role="switch" aria-checked={p.relay} aria-labelledby="pwRelL" aria-busy={C.busy.relay ? 'true' : undefined} aria-disabled={C.busy.relay ? 'true' : undefined} onClick={() => { if (!C.busy.relay) void relay(!p.relay); }}>`. Content:
           - `<span class="ptop"><Icon i={C.busy.relay ? loaderCircle : powerIc} spin={C.busy.relay} /><span id="pwRelL">{t('pw_relay')}</span></span>`.
           - `<small aria-hidden="true">{t(p.relay ? 'on' : 'off')}</small>`.
        2. **USB2 tile:** `<div class="ptile">` with `<span class="ptop"><Icon i={cable} /><span>{t('pw_usb2')}</span></span><small>{t('pw_always_on')}</small>`.
        3. **USB1 tile:** the same structure as the relay tile, with `id="pwUsbL"` and `C.busy.usb`. `aria-disabled` is true while `p.usb1_follow || C.busy.usb`. The click sends `C.run('usb', 'usb1_set', { on: !p.usb1 })` only when not disabled. The state word is `p.usb1_follow ? t('pw_follows') : t(p.usb1 ? 'on' : 'off')`.
      - **Hero** `<div class="panel hero pwhero">` holds, in order:
        1. `<Msg l={C.line.relay} />` and `<Msg l={C.line.usb} />`.
        2. `<p class="file">{t(M.valid ? 'm_valid' : 'm_invalid')} · {t('m_age', fmtAgo(M.age_s))}</p>`.
        3. `<div class="hero-row">`. Left: `<h2>`, with the `last_known · ` prefix while `!reach.value`, then `t(P.lockout ? 'pw_trip_t' : p.relay ? 'pw_hero_on' : 'pw_hero_off')`. Right: `<p class="pct">`, either `{wattsText(M.power_w)}<small>W</small>` or `t('unavail')` when null.
        4. When `L = loadLevel(M.power_w, [pc.pwr.protect.limit_w, pc.pwr.protect.sustained_w])` is not null: `<div class="pload" aria-hidden="true"><span data-tone={L.tone || undefined} style={{ '--p': `${L.fill}%` }} /><i /></div><p class="hint">{t('pw_load', L.pct, L.ref)}</p>`. The limits are `PowerSettings.pwr.protect.limit_w` and `.sustained_w` (`ui/src/api/types.ts:150-167`); `null` means the limit is off.
        5. The existing `<dl class="facts">` with V, A, Hz, and kWh, without `pwfacts`.
        6. The `en_null` hint as `<p class="hint">`.
        7. `<MeterGraph limit={L ? L.ref : null} />`. Without a valid reading, the graph draws no limit line.
        8. `<div class="btns pwbtns">` with Reset energy, then `<Msg l={C.line.en} />`.
        9. While `p.countdown === 'running'`: `<div class="row herofoot"><Icon i={timer} /><div class="grow"><b>{t('cd_running')}{left === null ? '' : ' · ' + t('cd_left_v', fmtDur(left))}</b></div></div>`.
    - `<div class="hcols"><div>` holds:
      - The Auto power-off group, unchanged.
      - A new group `<h2>{t('pw_behavior')}</h2>` with the USB1-follows row and the Relay-after-restart row, moved unchanged with their `Msg` lines.
    - `</div><div>` holds `<Protection />` and the `TouchLink`, unchanged. Close with `</div></div>`.
    - `MeterGraph.tsx`:
      - Add the prop `limit: number | null`. Use `powerAxis(maxPoint, limit)`.
      - Draw `<path class="glim" d={`M0 ${y}H${SPAN - 1}`} />` when `line !== null`, with `y = 100 - (line / top) * 100`.
      - Render `<span class="gdot" style={{ top: `${yLast}%` }} />` inside `.plot` when the last point is not null.
      - Replace `<span class="gtop">` with `<span class="gtop"><span>{top} W</span>{peak}</span>`.
        - `peak` joins the parts with ` · `: `t('pw_peak', fmtVal(peak_w, 1, 'W'))` when `peak_w !== null`, and `t('pw_avg1m', fmtVal(avg_1m_w, 1, 'W'))` when `avg_1m_w !== null`.
        - Read both values from `powerState.value?.power.protect.profile`. Omit the span when both are null.
    - `power.css`:
      - Delete `.pwbig` and `.pwfacts`.
      - Change `.pwgraph` padding to `16px 0 0`.
      - Change the svg height to `96px`.
      - `.gline{stroke:var(--data)}`.
      - `.garea{fill:color-mix(in srgb,var(--data) 14%,transparent)}`.
      - Add, each with a comment:
        ```css
        .gtop{display:flex;justify-content:space-between;gap:8px}
        .glim{fill:none;stroke:var(--text);stroke-width:1;stroke-dasharray:6 4;vector-effect:non-scaling-stroke}
        .gdot{position:absolute;right:-4px;width:8px;height:8px;margin-top:-4px;border-radius:50%;background:var(--data)}
        .pface{display:grid;grid-template-columns:repeat(3,minmax(0,1fr));gap:6px;padding:6px;background:linear-gradient(#2B2E33,#121316 60%);box-shadow:var(--shadow-1)}
        .ptile{display:flex;flex-direction:column;justify-content:space-between;align-items:flex-start;gap:4px;height:80px;min-width:0;padding:10px;border:0;border-radius:var(--r-md);background:#2B2E33;color:#ECEDEF;font:600 14px/1.2 var(--face);text-align:left}
        .ptop{display:flex;align-items:center;gap:6px;min-width:0;max-width:100%}
        .ptop .ic{width:18px;height:18px;color:#9EA3AA}
        .ptile small{font:500 13px/16px var(--face);color:#9EA3AA;display:-webkit-box;-webkit-box-orient:vertical;-webkit-line-clamp:2;line-clamp:2;overflow:hidden}
        button.ptile{cursor:pointer}
        .ptile[aria-checked=true]{box-shadow:inset 0 0 0 2px #7AA7F5}
        .ptile[aria-checked=true] small{color:#ECEDEF}
        .ptile[aria-checked=true] .ptop .ic{color:#7AA7F5}
        .ptile[aria-disabled=true]{cursor:not-allowed}
        .ptile:focus-visible{outline:2px solid #7AA7F5;outline-offset:2px}
        @media (hover:hover){button.ptile:not([aria-disabled=true]):hover{background:#34383E}}
        button.ptile:not([aria-disabled=true]):active{background:#3A3E45}
        .pwhero .pwmsg{padding:0 0 8px}
        .pload{position:relative;height:8px;margin:4px 0 6px;border-radius:var(--r-sm);background:var(--well);box-shadow:inset 0 0 0 1px var(--line)}
        .pload span{display:block;height:100%;width:var(--p);border-radius:var(--r-sm);background:var(--text)}
        .pload span[data-tone=warn]{background:var(--warn)}
        .pload span[data-tone=bad]{background:var(--bad)}
        .pload i{position:absolute;top:-3px;bottom:-3px;left:80%;width:2px;background:var(--text)}
        .pwbtns{padding:16px 0 0}
        ```
    - Copy: add to the en and zh power blocks:
      | Key | en | zh |
      |---|---|---|
      | `pw_usb2` | `USB2` | `USB2` |
      | `pw_always_on` | `Always on` | `常开` |
      | `pw_follows` | `Follows relay` | `跟随继电器` |
      | `pw_hero_on` | `Relay on` | `继电器已开` |
      | `pw_hero_off` | `Relay off` | `继电器已关` |
      | `pw_behavior` | `Output behavior` | `输出行为` |
      | `pw_load` | `Load {0}% of the {1} W limit` | `负载为 {1} W 限值的 {0}%` |
      | `pw_peak` | `Peak {0}` | `峰值 {0}` |
      | `pw_avg1m` | `1 min average {0}` | `1 分钟平均 {0}` |
    - After the rewrite, check `pw_meter` and `pw_usb1_follow_h` with `rg -n "'<key>'" ui/src --glob '!i18n/*'`. Delete each key that has no use from `en.ts` and `zh.ts`.
    - Done when:
      - `tsc`, `bun test src/lib`, and `bun run build` pass.
      - On devserver `--product pwr`:
        - A tile click with `--pwr-scenario pending` never flips the tile before the state changes.
        - A relay click in `tripped` opens the lockout confirm.
        - USB1 with follow on is `aria-disabled` and reads "Follows relay".
        - The load bar shows only with a configured limit and turns warn and bad at 80% and 100%.
        - The countdown footer shows only while running.
        - The keyboard order is relay tile, USB1 tile, hero, then the groups.
        - At 320 px the three tiles fit one row. From 900 px the groups use two columns.

14. **Rebuild the Heater page top as one console.**
    - In `ui/src/screens/Heater.tsx`:
      - Wrap `.hhous` and the hero in `<div class="console">`.
      - Move `<div class="hmsg">` into the hero as its first child.
      - Hero order:
        1. `.hmsg`.
        2. `<p class="file">{ctx}</p>`, where `ctx` appends ` · ` and the tray text when `P.tray.kind !== 'none'`. Tray text: `P.tray.kind === 'ams' ? t('hp_tray_ams', (P.tray.ams ?? 0) + 1, (P.tray.slot ?? 0) + 1) : t('hp_tray_ext')`.
        3. `<div class="hero-row">` with the existing `<h2>`, then the existing `.pct` span (keep `aria-describedby="htLine"`).
        4. `.hline`.
        5. `<div class="hscale" aria-hidden="true"><span data-on={h.heater_on ? '' : undefined} style={{ '--p': `${fill}%` }} /><i style={{ left: `${tick}%` }} /></div>`. Render it only when `h.chamber.valid && h.chamber.c !== null`. Omit the tick when `h.target.eff_c === null`.
        6. `<span class="htgt">` with the existing text.
        7. Facts: in the Heater and Blower facts, put `<i class="fdot" data-k="heat|air" data-on={on ? '' : undefined} />` before the word.
        8. `PrinterDataRow`.
      - Add `/* The chamber scale in °C: the lowest shown value, and the highest target (breath_board.h BREATH_TARGET_MAX_C). */ const SCALE_MIN_C = 15, SCALE_MAX_C = 60;`.
      - `fill` and `tick` are clamped to 0 to 100: `(v - SCALE_MIN_C) * 100 / (SCALE_MAX_C - SCALE_MIN_C)`.
      - Remove the `.hrow` wrapper.
    - In `BrandMark.tsx`, nothing changes. The heater dot is the `.led` of step 11.
    - In `heater.css`:
      - `.hmsg{margin:0 0 8px;min-height:20px}`.
      - `.htgt{display:block;margin:6px 0 0;font-size:13px;color:var(--text-3)}`.
      - Delete `.hrow`.
      - `.hbig` font size `26px`.
      - `.hg .lc,.hleg .lc{stroke:var(--data)}`, `.hg .le,.hleg .le{stroke:var(--heat)}`, `.hband .bh{fill:var(--heat)}`.
      - Add:
        ```css
        .hscale{position:relative;height:8px;margin:12px 0 0;border-radius:var(--r-sm);background:var(--well);box-shadow:inset 0 0 0 1px var(--line)}
        .hscale span{display:block;height:100%;width:var(--p);border-radius:var(--r-sm);background:var(--text-3)}
        .hscale span[data-on]{background:var(--heat)}
        .hscale i{position:absolute;top:-3px;bottom:-3px;width:2px;margin-left:-1px;background:var(--text)}
        .fdot{display:inline-block;width:10px;height:10px;margin-right:8px;border-radius:50%;vertical-align:1px;background:var(--text-4);transition:background-color .2s ease-out}
        .fdot[data-k=heat][data-on]{background:var(--heat)}
        .fdot[data-k=air][data-on]{background:var(--data)}
        ```
    - Done when:
      - `tsc`, `bun test src/lib` (including `heaterCopy.test.ts`), and `bun run build` pass.
      - On devserver `--product breath`, the keys and the hero form one block with no gap, at 320 px and 1280 px.
      - The scale fill is `--heat` only while the heater is on.
      - The graph shows the chamber in `--data` and the element and heater band in `--heat`.

15. **Update the documents for Phase 1.**
    - In `.interface-design/system.md`:
      - Tokens table: the new values, plus `--well`, `--edge`, `--data`, and `--heat`.
      - Radius: 4, 6, 8, and 12.
      - Typography: the progress number has letter-spacing 0.
      - Depth: the dark panel edge.
      - App shell:
        - Header: family icon, device light dot, and name. The dot rules per family. The hollow ring without a state document.
        - Phone tabs: the active pill.
        - The `--tabs-h` fallback value.
      - Status semantics: `--data` and `--heat` are for non-text graphics only.
      - Interaction: hover only with `(hover:hover)`, and `:active` uses `--fill-2`.
      - New Power page and Heater console paragraphs that describe steps 13 and 14.
    - In `products/pwr/API.md`, "Power page": replace the panel list with the faceplate (tile order and the follow state), the hero (readout, load bar, facts, graph with peak, average, and limit line, Reset energy, countdown footer), then Auto power-off and Output behavior, then Protection and Panda Touch. Two columns from 900 px.
    - Done when: each changed token, rule, and layout in steps 10 to 14 has a matching sentence. Check with `rg` for every new token name in `system.md`.

16. **Verify Phase 1 and commit.**
    - Run every command of the Verification section that applies to Phase 1.
    - Run the browser matrix of the Verification section on all three families.
    - Give the Phase 1 diff, `products/pwr/API.md`, and `pwr_indicator_logic.h` to one independent reviewer. Use the brief `/home/dev/.pi/agent/instructions/roles/reviewer.md` and the model from `/home/dev/.pi/agent/instructions/role-models.json` `reviewer.primary`.
    - Fix each evidence-backed finding, then re-run the affected checks.
    - After the final reviewer pass, re-run `bash test/host/pwr_indicator/run.sh`, `bash test/host/pwr_web/run.sh`, and `python3 test/host/pwr_web/test_mock.py`.
    - Commit `ui, pwr: power.indicator, brand mark, token pass, power and heater instruments`.
    - Done when: the reviewer returns pass, and every Phase 1 check passes.

### Phase 2: light and shared controls

17. **Add custom range sliders.**
    - Create `ui/src/parts/Range.tsx`: `export function Range(props: Omit<JSX.HTMLAttributes<HTMLInputElement>, 'type' | 'value' | 'min' | 'max'> & { value: number; min: number; max: number }): JSX.Element`.
      - It renders `<input type="range" {...rest} min={min} max={max} value={value} style={{ '--p': `${p}%` }} />`.
      - `p` is `(value - min) * 100 / (max - min)`, or 0 when `max <= min`.
    - Replace the nine range inputs: `ui/src/screens/Lights.tsx` lines 123, 147, and 234; `ui/src/parts/MusicBlock.tsx` lines 158, 163, and 170; `ui/src/parts/ProfileFields.tsx` lines 55 and 62; `ui/src/parts/StripSettings.tsx` line 105. Pass `min`, `max`, and `step` as numbers. Keep every other attribute.
    - `light.css`: replace the moved `input[type=range]` rules with:
      ```css
      input[type=range]{appearance:none;-webkit-appearance:none;width:100%;height:44px;margin:-2px 0 -8px;background:transparent;cursor:pointer;--tr:linear-gradient(90deg,var(--accent) var(--p,0%),var(--well) var(--p,0%))}
      input[type=range]::-webkit-slider-runnable-track{height:6px;border-radius:999px;background:var(--tr);box-shadow:inset 0 0 0 1px var(--line)}
      input[type=range]::-moz-range-track{height:6px;border-radius:999px;background:var(--tr);box-shadow:inset 0 0 0 1px var(--line)}
      input[type=range]::-webkit-slider-thumb{-webkit-appearance:none;width:24px;height:24px;margin-top:-9px;border:0;border-radius:50%;background:#FFFFFF;box-shadow:0 1px 3px rgb(17 24 39/.3),0 0 0 1px rgb(17 24 39/.12)}
      input[type=range]::-moz-range-thumb{width:24px;height:24px;border:0;border-radius:50%;background:#FFFFFF;box-shadow:0 1px 3px rgb(17 24 39/.3),0 0 0 1px rgb(17 24 39/.12)}
      input[type=range]:focus-visible{outline-offset:0}
      input[type=range]:disabled{opacity:.45;cursor:not-allowed}
      ```
    - Add `../parts/Range.tsx` to `LIGHT_FILES`.
    - Done when: `rg -n 'type="range"' ui/src` returns only `Range.tsx`, and on devserver `--product status` each slider shows its fill, drags, steps with the arrow keys, and keeps a 44 px hit area at 320 px.

18. **Add quick color swatches.**
    - Create `ui/src/parts/ColorPick.tsx`: `export function ColorPick({ value, onPick }: { value: string; onPick: (c: string) => void }): JSX.Element`.
      - Add `/* The quick colors: six LED presets with their name keys. */ const PRESETS = [['#ffffff', 'sw_white'], ['#fff1dc', 'sw_warm'], ['#ffb000', 'sw_amber'], ['#ff1a1a', 'sw_red'], ['#00c853', 'sw_green'], ['#0066ff', 'sw_blue']] as const;`.
      - Markup: `<fieldset class="full swatches"><legend class="lbl">{t('color')}</legend><div class="swrow">…</div></fieldset>`.
      - Inside `.swrow`:
        - Six `<label class="sw" style={{ '--c': c }} title={t(k)}><input type="radio" name={id} value={c} checked={v === c} aria-label={t(k)} onChange={() => onPick(c)} /></label>`.
        - Then `<label class="sw swc" data-on={custom ? '' : undefined} style={custom ? { '--c': value } : undefined} title={t('sw_custom')}><input type="color" value={value} aria-label={t('sw_custom')} onInput={e => onPick(e.currentTarget.value)} /></label>`.
        - Then `<span class="mono" data-hex>{value}</span>`.
      - `id` comes from `useId()`. `v = value.toLowerCase()`. `custom` is true when `v` matches no preset.
    - Use it for:
      - The main color in `ProfileFields.tsx`: `onPick={c => set({ color: c })}`, replacing the `<label>` of `t('color')`.
      - The music color in `MusicBlock.tsx`: `set({ color: c }, true)`.
      - The logo color in `Lights.tsx`: `set({ logo: { color: c } }, true)`.
      - The `rest` color inputs stay native.
    - `light.css`, each rule with a comment:
      ```css
      .swatches{border:0;margin:0;padding:0;min-width:0}
      .swrow{display:flex;flex-wrap:wrap;align-items:center;gap:4px}
      .sw{position:relative;display:grid;place-items:center;width:36px;height:44px;cursor:pointer}
      .sw::before{content:"";width:28px;height:28px;border-radius:50%;background:var(--c,conic-gradient(#ff1a1a,#ffb000,#00c853,#00e5ff,#0066ff,#ff00aa,#ff1a1a));box-shadow:inset 0 0 0 1px var(--line-strong)}
      .sw:has(input:checked)::before,.swc[data-on]::before{box-shadow:0 0 0 2px var(--panel),0 0 0 4px var(--accent)}
      .sw input{position:absolute;inset:0;width:100%;height:100%;margin:0;padding:0;border:0;opacity:0;cursor:pointer}
      .sw:has(input:focus-visible){outline:2px solid var(--accent);outline-offset:-2px;border-radius:var(--r-md)}
      .swrow .mono{margin-left:4px;color:var(--text-3)}
      ```
    - Copy: add to the en and zh light blocks:
      | Key | en | zh |
      |---|---|---|
      | `sw_white` | `White` | `白色` |
      | `sw_warm` | `Warm white` | `暖白色` |
      | `sw_amber` | `Amber` | `琥珀色` |
      | `sw_red` | `Red` | `红色` |
      | `sw_green` | `Green` | `绿色` |
      | `sw_blue` | `Blue` | `蓝色` |
      | `sw_custom` | `Custom color` | `自定义颜色` |
    - Check `color_of` with `rg -n "'color_of'" ui/src --glob '!i18n/*'`. If nothing remains, delete the key from both dictionaries.
    - Add `../parts/ColorPick.tsx` to `LIGHT_FILES`.
    - Done when: on devserver `--product status`, in the manual editor, a Customize printer lights state editor, the music block, and the jetpack (`--product jetpack`) logo editor:
      - A preset click saves that color.
      - The native picker saves any color and gets the ring.
      - Arrow keys move between the presets.
      - The seven swatches fit one row at 320 px.

19. **Replace the sound level bar with a 12-segment meter.**
    - In `MusicBlock.tsx`, replace the `<div class="meter" role="meter" …><span …/></div>` with `<div class="vu" role="meter" aria-labelledby="lvlL" aria-valuemin={0} aria-valuemax={100} aria-valuenow={pct} aria-valuetext={word}>{SEGS.map(i => <i key={i} data-on={i < lit ? '' : undefined} />)}</div>`.
    - Add `/* The segment indexes of the level meter. */ const SEGS = Array.from({ length: 12 }, (_, i) => i);` and `/* lit: the lit segments for the level. */ const lit = Math.round((pct * 12) / 100);`.
    - `light.css`:
      ```css
      .vu{display:grid;grid-template-columns:repeat(12,minmax(0,1fr));gap:2px;height:8px}
      .vu i{border-radius:1px;background:var(--well);box-shadow:inset 0 0 0 1px var(--line)}
      .vu i[data-on]{background:var(--text);box-shadow:none}
      ```
      Delete `.lvl .meter{margin:0}`.
    - Done when: on devserver `--product status` in music mode, the segments follow the level, and a screen reader query of the meter returns its percent text.

20. **Move the light power switch into the Status hero.**
    - In `ui/src/lib/conn.ts`, add `/* Returns the status dot class of a printer link: ok while live, warn while stale or offline, bad after an access refusal, else none. */ export function linkTone(link: Link): '' | 'ok' | 'warn' | 'bad'`, with the map from `Status.tsx:201`. Replace that line with `const tone = linkTone(link);`.
    - In `Status.tsx`:
      - Add a local `HeroPower()` component: `<div class="row herofoot" id="powerGroup"><Icon i={power} /><div class="grow"><b>{t(features.value.ring ? 'ring' : 'light_bar')}</b>{features.value.logo ? <small>{t('ring_power_hint')}</small> : null}</div><PowerSwitch label={features.value.ring ? t('ring_on') : undefined} /></div>`.
      - Render `<HeroPower />` as the last child of all three hero variants.
      - Delete the `#powerGroup` group.
    - In `Temp`, add `/* heat: true during heat-up: the reading is more than 2 °C below a target above 0. */ const heat = tg !== null && tg > 0 && v < tg - 2;`. Render `{heat ? <i class="tbar" aria-hidden="true" style={{ '--p': `${Math.max(0, Math.min(100, (v * 100) / tg))}%` }} /> : null}` as the last child of `<dd>`.
    - `light.css`:
      ```css
      .empty>.herofoot{margin:24px -20px -40px;text-align:left}
      .tbar{display:block;height:4px;margin-top:6px;border-radius:2px;background:linear-gradient(90deg,var(--heat) var(--p),var(--well) var(--p))}
      ```
    - Done when: on devserver `--product status` and `--product jetpack`:
      - The switch shows inside each hero variant: printer, manual, DDP, and no printer.
      - The switch saves.
      - The nozzle and bed bars show only while heating.
      - A 375 px phone shows the Beacon, the hero, and the switch without a scroll in the printing fixture.

21. **Add icons and status dots to the settings summaries.**
    - In `ui/src/parts/Section.tsx`:
      - Add the required prop `icon: string` and the optional prop `tone?: '' | 'ok' | 'warn' | 'bad'`, each documented in the comment.
      - Summary markup: `<span class="sumic"><Icon i={icon} /></span><h2 id={id}>{title}</h2>{value ? <span class="sumval">{tone ? <span class={`dot ${tone}`} aria-hidden="true" /> : null}{value}</span> : null}<Icon i={chevronRight} />`.
    - `style.css`:
      - `.sect>summary`: `grid-template-columns:auto minmax(0,1fr) auto`.
      - `.sect>summary>.sumic{grid-column:1;grid-row:1/span 2;display:flex;color:var(--text-3)}`.
      - `.sect>summary>h2` and `.sumval` move to `grid-column:2`.
      - `.sect>summary>.ic` moves to `grid-column:3`.
      - `.sumval .dot{display:inline-block;margin-right:8px;vertical-align:1px}`.
    - Icons and tones:
      | Group | Icon | Tone |
      |---|---|---|
      | `grpWifi` | `wifi` | `wfTone` |
      | `grpAp` | `router` | none |
      | `grpHost` | `tag` | none |
      | `grpLook` | `palette` | none |
      | `grpFw` | `cpu` | none |
      | `grpFile` | `fileUp` | none |
      | `grpLog` | `history` | none |
      | `grpReset` | `rotateCcw` | none |
      | `grpSrc` | `printer` | `isPrinterSource(c.source) ? linkTone(s.printer.link) : ''` |
      | `grpStrip` | `lightbulb` | none |
      | `grpHTrig` | `thermometer` | none |
      | `grpHMat` | `layers` | none |
      | `grpHFil` | `hourglass` | none |
      | `grpHSen` | `activity` | none |
      | `grpHFlt` | `triangleAlert` | none |
      | `grpEnts` | `house` | none |
    - Done when: `tsc` passes, and Settings at 320 px for all three families shows the icon, name, value, and chevron without overlap. The Wi-Fi dot is green only while connected.

22. **Add the setup progress track.**
    - In `StepFrame` of `ui/src/parts/SetupWizard.tsx`, replace the `<p class="stepno">` line with `<div class="stepline"><p class="stepno" id={heading.stepNoId}>{t('step_of', n, total)}</p><span class="stepbar" aria-hidden="true">{Array.from({ length: total }, (_, i) => <i key={i} data-on={i < n ? '' : undefined} />)}</span></div>`.
    - `style.css`:
      ```css
      .stepline{display:flex;align-items:center;gap:12px;margin-bottom:6px}
      .stepline .stepno{margin:0}
      .stepbar{display:grid;grid-auto-flow:column;grid-auto-columns:minmax(0,1fr);gap:4px;flex:1;max-width:160px}
      .stepbar i{height:4px;border-radius:2px;background:var(--well)}
      .stepbar i[data-on]{background:var(--accent)}
      ```
    - Done when: the setup wizard of each family shows the track with `n` of `total` segments filled, and the step heading still announces "Step n of total".

23. **Update the documents for Phase 2.**
    - In `.interface-design/system.md`, describe:
      - Sliders: track, fill, thumb, and hit area.
      - Quick colors: presets, custom swatch, and the selection ring.
      - The 12-segment level meter.
      - The Status hero power footer and the heat-up bars.
      - Settings summary icons and dots: green only while confirmed good.
      - The setup progress track.
    - Remove the text that these elements replace.
    - Done when: each element of steps 17 to 22 has a matching sentence.

24. **Verify Phase 2 and commit.**
    - Run the Verification section for Phase 2.
    - Give the Phase 2 diff to one independent reviewer, as in step 16. Fix the evidence-backed findings, then re-run the affected checks.
    - Commit `ui: custom sliders, quick colors, level meter, hero power footer, summary icons, setup track`.
    - Done when: the reviewer returns pass, and every check passes.

## Verification

Run from the repository root unless a step says otherwise.

| Check | Command | Expected result |
|---|---|---|
| Types | `cd ui && bunx tsc --noEmit` | No output, exit 0 |
| UI unit tests | `cd ui && bun test src/lib` | All pass, including `familyCopy.test.ts`, `heaterCopy.test.ts`, and the new `power.test.ts` and `graph.test.ts` cases |
| Bundle gate | `cd ui && bun run build` | Three `gzip N bytes` lines, each at most 98,304 bytes. Report the Phase 0, Phase 1, and Phase 2 sizes against the step 1 baseline. |
| Indicator logic | `bash test/host/pwr_indicator/run.sh` | All checks pass |
| Web state | `bash test/host/pwr_web/run.sh` | All checks pass |
| HA projection | `bash test/host/pwr_ha/run.sh` | All checks pass |
| Mock | `python3 test/host/pwr_web/test_mock.py` | All tests pass |
| Firmware build | `./tools/build.sh pwr` | Build passes. If Docker is not available, report that the firmware build is unverified. |

Run the browser matrix with `python3 ui/devserver.py --product <p>` and the matching `bun run dev`, `bun run dev:power`, or `bun run dev:heater`:

- Products: `status`, `jetpack`, `pwr`, and `breath`.
- PWR scenarios: `tripped`, `touch-lost`, `pending`, and `ota`.
- Widths: 320, 360, 390, 768, and 1280 px.
- Light and dark themes.
- zh language.
- Reduced motion: the PWR dot shows a colored ring instead of a blink.
- The `@supports not (color:light-dark(...))` fallback: emulate it by deleting the `light-dark` block in the browser developer tools.
- Keyboard: Tab through the header, the faceplate, the hero, and the groups. Each control shows the 2 px focus ring.

Hardware behavior cannot be checked here. Do not claim that the LED colors match the unit. The LED color order is still marked unverified in `pwr_indicator_logic.h`.
