# Task-first UI redesign: light, power, and heater families

## Context

### Goal

Rebuild the device web UI in `ui/` for all three families (light: `status`, `jetpack_v2`; power: `pwr`; heater: `breath`) around
user tasks. Each home page shows, from top to bottom:

1. Prompts that need action (faults, trips, a due filter, printer problems).
2. Now: one instrument (the hero) with the live reading and its controls.
3. This session: the countdown, the drying timer, or the print facts.
4. Investigate: graphs and usage.
5. Status rows that open the page or Settings group that changes them.

Setup controls move to Settings or to the Lights sub-page. Power and heater products get a stop action in a sticky header. PWR
Auto power-off uses a calm tabular countdown (no split-flap digits).

### Findings that the plan answers

Step notes cite these IDs.

| ID | Finding |
|---|---|
| S1 | Pages follow firmware feature groups, not tasks. Setup controls sit on the pages users open to check or act. |
| S2 | Last-known values show at full emphasis as if live. |
| S3 | The same message shows twice (Breath fault note and hero; Status offline note and hero). |
| S4 | Long prose describes state that a picture or a short row can show. |
| S5 | On a phone the sticky Beacon (89 px) and the tab bar (70 px) take 19% of the screen on every page. |
| S6 | The PWR status light meaning is only in a tooltip or toast. |
| L1 | Status holds the print lifecycle diagram (about 650 px on a phone). |
| L2 | The drawn bar and the hero progress bar are not linked. |
| L3 | The Jetpack ring is drawn about 60 px wide. |
| L4 | Customize printer lights cuts the state chips at 390 px; effects are a `select` with no preview. |
| L5 | The caption uses effect jargon where a picture can show it. |
| P1 | Emergency off is about three screens down the Power page. |
| P2 | Auto power-off exposes a seconds field and three buttons; the countdown is one line of text. |
| P3 | Protection limits are number fields with no view of the load. |
| P4 | Tiles say "Relay" and do not show which output the meter measures. |
| P5 | Panda Touch status uses jargon ("Channel -, Wi-Fi channel 6"). |
| H1 | Hero says "Heating" while the facts say "Heater ● Off". |
| H2 | A fault shows "Unavailable" in the hero number type. |
| H3 | Auto rules are two sentences; users cannot see why the unit heats or waits. |
| H4 | The page mirrors the red Power key light while the unit runs. |

### Decisions (settled; implement as written)

1. **PWR Emergency off** sits in the header on every screen, setup included. The first press arms it for 3 s; the second press
   sends `protect_trip`. Blur, Escape, or the timeout disarms it. An assertive live region asks screen reader users to press
   again. It is disabled only while `power.protect.lockout` is true.
2. **Breath Turn off** sits in the header on every screen. One press sends `heater_enable` with `on:false`. It is disabled while
   the unit is off with no latched fault, while the device does not answer, during an update, and while the command runs.
3. **Header.** The header is sticky on power and heater products only. Below 900 px the theme button hides on power and heater
   products, because the stop takes its place. Appearance stays in Settings. The light header stays static and keeps its theme
   button.
4. **Countdown.** Tabular `fmtDur` digits (40 px, weight 600), a draining bar, the clock time when the AC output switches off,
   and four duration presets: 15 min, 30 min, 1 h, 2 h. The seconds field, Restart countdown, and Save duration are removed.
   Other durations stay settable from Home Assistant and the Panda Touch.
5. **PWR naming.** The UI names the relay output "AC output". Home Assistant entity names keep the firmware names, so the keys
   `pw_relay` ("Relay"), `pw_follow` ("USB1 follows relay"), and `pr_off` ("Emergency off") keep their text.
6. **PWR brand mark** becomes the plain icon and dot (no button, no toast). The flow hub states the status light in words (S6).
7. **Breath mode control.** The drawn key strip and the Power key leave the page. A segmented Auto | On | Dry control selects a
   mode and switches it on (`heater_mode` enables the mode, `products/breath/API.md` "Commands"). The header dot mirrors the
   light of the active mode key, not the red Power light (H4).
8. **Breath hero facts** drop the binary Heater fact (H1). The dial shows the operation word, and the graph keeps the heater
   share of the time window.
9. **Light device drawing.** The drawing moves into a Status console docked on the hero. The sticky Beacon band shows only on
   Lights, Customize printer lights, and Setup (S5).
10. **Light state picker.** One wrapping state grid picks the state on Customize printer lights at every width. The lifecycle
    diagram leaves Status and Customize printer lights. This keeps the effect tiles inside the light budget.
11. **Light effect tiles** with animated previews replace the effect `select` in every light profile editor and in the Logo
    editor.
12. **Light scope boundary.** Status gets no state rail and no brightness slider. The Theme status row opens Lights, which has
    brightness.

### Constraints

- UI and documentation only. No firmware, API, wire format, or settings schema change. `ui/devserver.py` needs no change.
- Bundle limit: 96 KiB (98,304 B) gzip per family, enforced by `ui/pack.cjs`. Sizes at `HEAD`
  (`components/pd_common/www/*/index.html.gz`): light 88,624 B, power 61,920 B, heater 73,166 B. Light has 9,680 B headroom.
- Browser floor: `chrome123`, `safari17.5`, `firefox120` (`ui/vite.config.ts`). Firefox 120 has no `:has()`. New selectors use
  sibling combinators instead of `:has()`.
- Use Bun only. Run commands from the repository root unless a command starts with `cd ui`.
- Each new source file starts with the two SPDX lines and a block comment that names its purpose, owner, and contract. Every
  added or changed declaration gets a doc comment in the style of the file (locals: a comment before the `const`, as the
  existing files do).
- UI copy follows the "Copy" rules of `AGENTS.md` and `.interface-design/system.md`. The copy tables in this plan are final.
  Put each key in the family block named in its table, in `ui/src/i18n/en.ts` and `ui/src/i18n/zh.ts`.
- Tests follow `/home/dev/.pi/agent/instructions/tests.md`. Do not assert UI wording.
- Never run `tools/ota.sh`, `tools/install-from-stock.sh`, `tools/restore-stock.sh`, or `idf.py flash`.
- Commit after each phase passes its checks. Do not create a branch or push.
- If a step proves wrong or needs a new design decision, stop and return to planning. If a build exceeds a bundle limit, stop
  and report the sizes.

### Code facts the implementer needs

- **Family gating.** Family-only code uses `__PD_FAMILY__ === '<family>' && fam === '<family>'` (see `ui/src/app.tsx`), so the
  other builds drop it. Copy blocks in `en.ts` and `zh.ts` are gated the same way. `t()` reads a `_power`, `_heater`,
  `_noaudio`, or `_ring` variant of a key first when one exists (`ui/src/i18n/index.ts`).
- **Commands.** `cmd(name, body)` (`ui/src/api/http.ts`) resolves `{ pending: true }` on a 202 answer. `loadState()` reads the
  state again. `useCommands(snap)` (`ui/src/lib/power.ts`) gives `busy`, `line`, and `run(key, name, body?, withCfg?, ok?)`;
  the heater screens reuse it. `Msg` (`ui/src/parts/Protection.tsx`) shows one result line.
- **Settings deep links.** `linkDevSection(e, id)` (`ui/src/store.ts`) requests a Settings group before a link navigates to
  `#device`. `Device.tsx` then opens the group, scrolls to it, and focuses its heading. `Section` (`ui/src/parts/Section.tsx`) is
  one Settings group.
- **One-of-n.** `Seg` (`ui/src/parts/Seg.tsx`) draws the sliding pill under `[aria-pressed=true]`. With no pressed button the
  pill has no width.
- **Light previews.** `LedStrip` and `LightPreview` (`ui/src/parts/LedStrip.tsx`) paint frames with the shared painter loop
  (`addPainter`, `ui/src/lib/fx.ts`). `previewFrame(profile, pct)` (`ui/src/parts/Lifecycle.tsx`) returns a small-preview
  frame function with the reduced-motion still positions and the 25% floor.
- **Dialogs and toasts.** `ask(title, body[], yes, danger?)` (`ui/src/parts/Confirm.tsx`); `toast(msg, act?)`
  (`ui/src/parts/Toast.tsx`).
- **Copy gate tests.** `ui/src/lib/familyCopy.test.ts` scans the key literals of the files in `LIGHT_FILES` and `POWER_FILES`.
  `ui/src/lib/heaterCopy.test.ts` checks every heater-prefixed key (`ht_ hm_ hx_ hi_ hd_ hg_ hf_ hp_ hs_ hsu_ he_`) and the
  non-prefixed keys in `SHARED_KEYS`.

### Unused-key check (used by several steps)

After a phase removes UI, delete each candidate key that no source file names. For each candidate `K`, run:

```bash
rg -n "'K'" ui/src --glob '!ui/src/i18n/**'
```

No output means `K` is unused. Then delete `K` and its `K_ring`, `K_noaudio`, `K_power`, and `K_heater` variants from `en.ts` and
`zh.ts`. Keep every key that a template literal builds (prefixes `st_`, `th_`, `tc_`, `ind_`, `l_`, `ph_`, `fx_`, `mfx_`,
`hm_ex_`, `hi_w_`, `al_`, `trip_`, `scheme_`, `sig_`, `src_`, `ap_`), even when `rg` finds no literal.

## Steps

### Phase A: shared shell

#### Step 1. Add shared styles to `ui/style.css`.

- Replace `.console>.hero{margin-bottom:0;border-radius:0 0 var(--r-lg) var(--r-lg)}` with the same declarations on
  `.console>.panel`, so a `.panel.empty` hero also docks.
- Replace `html[data-family=power],html[data-family=heater],html[data-family=bad]{--beacon-h:0px}` with:

  ```css
  html[data-family=bad]{--beacon-h:0px}
  html:is([data-family=power],[data-family=heater]){--beacon-h:var(--top-h,60px)}
  ```

- Add the sticky header of power and heater products:

  ```css
  html:is([data-family=power],[data-family=heater]) .top{position:sticky;top:0;z-index:15;padding-bottom:8px;background:var(--canvas);box-shadow:0 0 0 100vmax var(--canvas);clip-path:inset(0 -100vmax)}
  @media (max-width:899px){html:is([data-family=power],[data-family=heater]) .top>.thmbtn{display:none}}
  ```

- Add the header stop:

  ```css
  .estop{position:relative;flex:none;display:inline-flex;align-items:center;gap:6px;min-height:44px;padding:0 12px;border-radius:var(--r-md);border:1.5px solid color-mix(in srgb,var(--bad) 75%,transparent);background:var(--panel);color:var(--bad-text);font-weight:600;font-size:14px;white-space:nowrap;cursor:pointer;overflow:hidden;transition:background-color .15s ease-out}
  .estop .ic{width:18px;height:18px}
  @media (hover:hover){.estop:not([data-armed],[aria-disabled=true]):hover{background:var(--bad-soft)}}
  .estop:active:not([aria-disabled=true]){background:var(--bad-soft)}
  .estop[data-armed]{background:#C4362C;border-color:#C4362C;color:#FFFFFF}
  .estop[data-armed]::after{content:"";position:absolute;left:0;right:0;bottom:0;height:3px;background:rgb(255 255 255/.8);transform-origin:left;animation:estop 3s linear forwards}
  @keyframes estop{from{transform:scaleX(1)}to{transform:scaleX(0)}}
  .estop[aria-disabled=true]{opacity:.45;cursor:not-allowed}
  @media (prefers-reduced-motion:reduce){.estop[data-armed]::after{display:none}}
  ```

  `#C4362C` with white text gives 5.0:1 in both themes.
- Add the status row:

  ```css
  a.srow{color:inherit;text-decoration:none;transition:background-color .15s ease-out}
  @media (hover:hover){a.srow:hover{background:var(--fill)}}
  a.srow:active{background:var(--fill-2)}
  a.srow:focus-visible{outline-offset:-2px}
  a.srow>.ic:last-child{color:var(--text-3)}
  .panel>a.srow:first-child{border-top-left-radius:var(--r-lg);border-top-right-radius:var(--r-lg)}
  .panel>a.srow:last-child{border-bottom-left-radius:var(--r-lg);border-bottom-right-radius:var(--r-lg)}
  ```

- Add the disabled segment look, which the countdown presets and the Dry presets use:

  ```css
  .seg>button:disabled:not([aria-pressed=true]){opacity:.55;cursor:not-allowed}
  ```

- Add the live and last-known grammar (S2):

  ```css
  .hero[data-stale] :is(.pct,.facts dd){color:var(--text-3)}
  .hero[data-stale] .tbar{display:none}
  .console>[data-stale]:not(.panel){opacity:.55}
  ```

- Give each new rule a block comment in the style of the file.
- Done when: `cd ui && bunx tsc --noEmit` passes, and `rg -n "console>.hero" ui/style.css` returns nothing.

#### Step 2. Create `ui/src/parts/StatusRow.tsx`.

- Export `StatusRow({ icon, title, value, tone, href, group }: { icon: string; title: string; value: string; tone?: '' | 'ok' | 'warn' | 'bad'; href: string; group?: string }): JSX.Element`.
- Render `<a class="row srow" href={href} onClick={group ? e => linkDevSection(e, group) : undefined}>`, then
  `<Icon i={icon} />`, then `<span class="grow"><b>{title}</b><small>{value}</small></span>`, then
  `<span class={`dot ${tone}`} aria-hidden="true" />` only when `tone` is not `undefined`, then `<Icon i={chevronRight} />`.
- Reuse: `.row` layout and the `small` value style of `ui/style.css`, `Icon`, `linkDevSection`, the `chevronRight` icon.
- The file names no copy key, so neither copy test lists it.
- Done when: `cd ui && bunx tsc --noEmit` passes.

#### Step 3. Prepare the header in `ui/src/app.tsx`.

- Add `const topRef = useRef<HTMLElement>(null);` with a comment, put `ref={topRef}` on `<header class="top">`, and add
  `useEffect(() => (topRef.current ? trackHeight(topRef.current, '--top-h') : undefined), []);` with a comment that the sticky
  header of the power and heater pages sets the top scroll padding.
- Change the theme button class to `class="iconbtn thmbtn"`.
- Done when: `cd ui && bunx tsc --noEmit && bun run build` passes, and the build prints three sizes under the limit.

#### Step 4. Commit Phase A.

- Commit message: `ui: shared header stop, status row, and last-known styles`.
- Done when: `git status --short` is empty.

### Phase B: power family (PWR)

#### Step 5. Change the pure power helpers in `ui/src/lib/power.ts`.

- Add, with doc comments:

  ```ts
  export type Wire = 'off' | 'on' | 'flow';
  export function flowWires(relay: boolean, usb1: boolean, valid: boolean, w: number | null): { mains: Wire; ac: Wire; usb1: Wire }
  ```

  Rule: `flow = relay && valid && w !== null && w >= 1`. Return `mains: flow ? 'flow' : 'on'` (USB2 is always energized),
  `ac: relay ? (flow ? 'flow' : 'on') : 'off'`, `usb1: usb1 ? 'on' : 'off'`.
- Add:

  ```ts
  export interface CdView { word: 'cd_idle' | 'cd_running' | 'cd_paused'; dim: boolean; warn: boolean; line: 'end' | 'cd_gate_h' | null }
  export function cdView(ctl: number, autoOff: boolean, ticking: boolean, left: number | null): CdView
  ```

  Rules: `ctl === 1 && ticking` gives `{ word: 'cd_running', dim: false, warn: left !== null && left < 60, line: left === null ? null : 'end' }`.
  `ctl === 1 && !ticking && !autoOff` gives `{ word: 'cd_running', dim: true, warn: false, line: 'cd_gate_h' }`.
  `ctl === 1 && !ticking && autoOff` (update freeze) gives `{ word: 'cd_running', dim: true, warn: false, line: null }`.
  `ctl === 2 || ctl === 3` gives `{ word: 'cd_paused', dim: true, warn: false, line: null }`. Any other `ctl` gives
  `{ word: 'cd_idle', dim: true, warn: false, line: null }`.
- Add `export function scaleTop(limits: (number | null)[], peak: number | null): number`. Rule: `on` = the limits that are not
  null and above 0. With `on` not empty, return `Math.ceil((Math.max(...on) * 1.15) / 10) * 10`. Otherwise return the first of
  `100, 200, 500, 1000, 2000, 3000` at or above `(peak ?? 0) * 1.2`, or `3000`.
- Add `export const indShown = (ind: PwrIndicator | undefined, up: boolean): PwrIndicator | undefined => (up && ind !== 'trip' && ind !== 'alert' ? 'ota' : ind);`
  with the comment from the current `BrandMark.tsx` lines that explain the update pulse and the trip and alert priority.
- Keep `cdHint` until Step 15 deletes it, so every step compiles.
- Done when: `cd ui && bunx tsc --noEmit` passes.

#### Step 6. Update `ui/src/lib/power.test.ts`.

- Import `cdView`, `flowWires`, and `scaleTop`; remove the `cdHint` import.
- Replace the test `countdown hint follows control, gate, and update freeze` with `countdown view follows control, gate,
  update freeze, and the last minute`. Expected values (literals):
  - `cdView(1, true, true, 3600)` → `{ word: 'cd_running', dim: false, warn: false, line: 'end' }`
  - `cdView(1, true, true, 59).warn` → `true`; `cdView(1, true, true, 60).warn` → `false`
  - `cdView(1, true, true, null)` → `{ word: 'cd_running', dim: false, warn: false, line: null }`
  - `cdView(1, false, false, 900)` → `{ word: 'cd_running', dim: true, warn: false, line: 'cd_gate_h' }`
  - `cdView(1, true, false, 30)` → `{ word: 'cd_running', dim: true, warn: false, line: null }`
  - `cdView(2, true, true, 900)` and `cdView(3, false, false, 900)` → `{ word: 'cd_paused', dim: true, warn: false, line: null }`
  - `cdView(0, true, false, 900)` → `{ word: 'cd_idle', dim: true, warn: false, line: null }`
- Add `the flow map lights energized wires and flows only on a metered AC load`:
  - `flowWires(true, false, true, 118)` → `{ mains: 'flow', ac: 'flow', usb1: 'off' }`
  - `flowWires(true, true, true, 0.5)` → `{ mains: 'on', ac: 'on', usb1: 'on' }`
  - `flowWires(true, false, false, 118)` → `{ mains: 'on', ac: 'on', usb1: 'off' }`
  - `flowWires(false, false, true, 5)` → `{ mains: 'on', ac: 'off', usb1: 'off' }`
  - `flowWires(true, false, true, null)` → `{ mains: 'on', ac: 'on', usb1: 'off' }`
- Add `the protection scale tops the highest limit or a round value above the peak`:
  - `scaleTop([1200, 600], 352)` → `1380`; `scaleTop([null, 600], null)` → `690`
  - `scaleTop([null, null], 352)` → `500`; `scaleTop([0, null], 80)` → `100`; `scaleTop([null, null], null)` → `100`
  - `scaleTop([null, null], 2600)` → `3000`
- Update the file header comment: replace the `cdHint()` contract and defect text with the `cdView()`, `flowWires()`, and
  `scaleTop()` contracts and defects (a gated countdown drawn as ticking, a frozen countdown with an end time, a last-minute
  warning at 60 s or on a paused countdown; a flowing wire on an unmetered or off output; a scale top below an enabled limit).
  Keep the "Why no stronger test" sentence.
- After the tests pass, break `cdView` on purpose (return `line: 'end'` for the gate case), confirm a failure, and restore it.
- Done when: `cd ui && bun test src/lib/power.test.ts` passes.

#### Step 7. Change the power copy.

Power block of `en.ts` / `zh.ts` (the block guarded by `__PD_FAMILY__ === 'power'`). New keys:

| Key | en | zh |
|---|---|---|
| `pw_ac` | AC output | 交流输出 |
| `pw_mains` | Mains | 市电 |
| `pw_usage` | Usage | 用电 |
| `pw_follow_ac` | USB1 follows AC output | USB1 跟随交流输出 |
| `pw_out_v` | After restart: {0} | 重启后：{0} |
| `pr_sum_v` | Overpower {0} · sustained load {1} | 过功率 {0} · 持续负载 {1} |
| `pr_scale_v` | Now {0} · peak {1} · 1 min average {2} | 当前 {0} · 峰值 {1} · 1 分钟平均 {2} |
| `pr_off_again` | Press again | 再按一次 |
| `pr_off_say` | Press Emergency off again within 3 s to switch the AC output off. | 3 秒内再按一次“紧急断电”以关闭交流输出。 |
| `cd_end_at` | AC output off at {0} | {0} 关闭交流输出 |
| `cd_hr` | {0} h | {0} 小时 |
| `cd_sr` | Countdown {0}, {1} left | 倒计时{0}，剩余 {1} |
| `ao_touch` | Started by Panda Touch | 由 Panda Touch 启动 |
| `ao_lim_v` | {0}: {1} | {0}：{1} |

Changed texts (same keys):

| Key | en | zh |
|---|---|---|
| `ao_h` | The countdown runs only while Auto power-off is on, and switches the AC output off at zero. | 仅在“自动断电”开启时运行倒计时，归零时关闭交流输出。 |
| `pw_boot` | AC output after restart | 重启后交流输出 |
| `pw_boot_h` | A protection lockout keeps the AC output off. | 保护锁定时交流输出保持关闭。 |
| `pw_on_trip_p` | Switching the AC output on clears the protection lockout. Check the load first. | 打开交流输出会清除保护锁定。请先检查负载。 |
| `pw_trip_h` | The AC output stays off. Switch it on to clear the lockout. | 交流输出保持关闭。打开交流输出即可清除锁定。 |
| `pw_relay_persist` | The AC output off record is not saved yet (retrying). A restart can switch the AC output on. | 交流输出关闭记录尚未保存（正在重试）。重启可能打开交流输出。 |
| `pr_off_h` | Switches the AC output off and holds it off until it is switched on (press twice). | 关闭交流输出并保持关闭，直到再次打开（按两次）。 |
| `al_meter_fail_p` | No valid meter reading for 30 s while the AC output is on. The power and current limits cannot trip without readings. | 交流输出打开时连续 30 秒没有有效电量读数。没有读数时功率和电流限值无法跳闸。 |
| `ind_relay_on` | Status light green. AC output on. | 状态灯绿色。交流输出已开。 |
| `ind_off` | Status light off. AC output off. | 状态灯熄灭。交流输出已关。 |
| `pw_follows` | Follows AC output | 跟随交流输出 |
| `pw_hero_on` | AC output on | 交流输出已开 |
| `pw_hero_off` | AC output off | 交流输出已关 |

Shared block (no family guard), changed texts:

| Key | en | zh |
|---|---|---|
| `cf_restart_p_power` | After the restart, the AC output follows "AC output after restart" (a protection lockout keeps it off). Your settings stay. | 重启后交流输出按“重启后交流输出”设置（保护锁定时保持关闭）。设置会保留。 |
| `cf_freset_pwr` | Replace "the last relay state" with "the last AC output state"; keep the rest. | Replace `继电器上次状态` with `交流输出上次状态`; keep the rest. |

- Keep `pw_relay`, `pw_follow`, `pr_off`, `al_welded_relay`, and `al_welded_relay_p` unchanged (Decision 5; the alert names the
  physical relay).
- Update the comments above changed keys that say "relay" for the output (for example the comment above `pw_follows` and above
  `pw_behavior`).
- Done when: `cd ui && bunx tsc --noEmit` passes for `en.ts` and `zh.ts`.

#### Step 8. Create `ui/src/parts/PowerStop.tsx` and mount it.

- Export `PowerStop(): JSX.Element | null`. State: `armed` (`useState(false)`), `busy` (`useState(false)`), and a disarm timer
  (`useRef(0)`), cleared on unmount.
- `p = powerState.value?.power`; render `null` without `p`. `locked = p.protect.lockout`.
- `disarm()`: clears the timer and sets `armed` false.
- Press handler: do nothing while `locked || busy`. When not armed: set `armed`, start `setTimeout(disarm, 3000)`. When armed:
  disarm, set `busy`, `await cmd('protect_trip')`; on `pending` show `toast(t('cmd_pending'))`; on a throw show
  `toast((e as Error).message)`; then `await loadState().catch(() => undefined)`; then clear `busy`.
- Markup:

  ```tsx
  <>
    <button type="button" class="estop" data-armed={armed ? '' : undefined} aria-disabled={locked || busy ? 'true' : undefined}
      aria-describedby="estopH" onClick={() => void press()} onBlur={disarm} onKeyDown={e => { if (e.key === 'Escape') disarm(); }}>
      <Icon i={octagonX} /><span>{t(armed ? 'pr_off_again' : 'pr_off')}</span>
    </button>
    <span class="vh" id="estopH">{t('pr_off_h')}</span>
    <span class="vh" aria-live="assertive">{armed ? t('pr_off_say') : ''}</span>
  </>
  ```

- In `ui/src/app.tsx`, render `{__PD_FAMILY__ === 'power' && fam === 'power' ? <PowerStop /> : null}` in the header right after
  `{isWide ? nav : null}` and before the setup-leave link.
- Add `'../parts/PowerStop.tsx'` to `POWER_FILES` in `ui/src/lib/familyCopy.test.ts`.
- Done when: `cd ui && bunx tsc --noEmit` passes, and `bun test src/lib/familyCopy.test.ts` passes.

#### Step 9. Create `ui/src/parts/PowerFlow.tsx`.

- Export `PowerFlow({ p, busy, onRelay, onUsb }: { p: PowerSnap; busy: Record<string, boolean>; onRelay: () => void; onUsb: () => void }): JSX.Element`.
- `w = flowWires(p.relay, p.usb1, p.meter.valid, p.meter.power_w)`. `ind = indShown(p.indicator, otaRun.value)`.
  `usbOff = p.usb1_follow || !!busy.usb`.
- Markup, in this order, inside `<div class="pflow" role="group" aria-label={t('pw_outputs')} data-stale={reach.value ? undefined : ''}>`:
  1. Mains node: `<div class="fnode fin"><Icon i={zap} /><b>{t('pw_mains')}</b><small>{mains}</small></div>`, where `mains` is
     `${fmtVal(v, 1, 'V')} · ${fmtVal(hz, 1, 'Hz')}` while both readings are not null, else `t('unavail')`.
  2. `<i class="wire" data-w={w.mains} aria-hidden="true" />`.
  3. Hub node: `<div class="fnode fhub">` that starts with `<b>{productName.value}</b>`. Then, without `reach.value`: a hollow
     `<i class="bdot" data-off="" aria-hidden="true" />` and `<small>{t('ind_unknown')}</small>`. With `ind === undefined`
     (older firmware): nothing more. Otherwise `<i class="bdot" data-ind={ind} aria-hidden="true" />` and
     `<small>{indLabel(ind, p.protect.alerts)}</small>`.
  4. `<i class="wire" data-w={w.mains} aria-hidden="true" />`.
  5. `<div class="fouts">` with three `<div class="forow">` cells, each starting with its own `<i class="wire" aria-hidden="true">`:
     - AC output: wire `data-w={w.ac}`, then the switch button. Move the attributes of the current `#pwRelay` tile
       (`role="switch"`, `aria-checked`, `aria-busy`, `aria-disabled` while `busy.relay`, spinner icon while busy) to
       `<button type="button" class="fnode" id="pwRelay" ...>`. Content: icon `power` (or `loaderCircle` with `spin`),
       `<b id="pwRelL">{t('pw_ac')}</b>`, `<small aria-hidden="true">{p.protect.lockout ? t('pr_tripped') : t(p.relay ? 'on' : 'off')}</small>`.
       Click: `if (!busy.relay) onRelay()`.
     - USB1: wire `data-w={w.usb1}`, then the current `#pwUsb` switch semantics on `<button class="fnode" id="pwUsb">` with
       `<b id="pwUsbL">{t('pw_usb1')}</b>` and `<small id="pwUsbS" aria-hidden="true">{p.usb1_follow ? t('pw_follows') : t(p.usb1 ? 'on' : 'off')}</small>`.
       Keep `aria-describedby` of the current tile. Click: `if (!usbOff) onUsb()`.
     - USB2: wire `data-w="on"`, then `<div class="fnode"><Icon i={cable} /><b>{t('pw_usb2')}</b><small>{t('pw_always_on')}</small></div>`.
- In `ui/src/power.css`, delete the `.pface`, `.ptile`, `.ptop`, and `button.ptile` rules. Add, with comments:

  ```css
  .pflow{display:grid;justify-items:center;padding:16px 12px;background:linear-gradient(#2B2E33,#121316 60%);color:#ECEDEF}
  .fnode{display:grid;justify-items:center;align-content:center;gap:2px;min-width:0;padding:8px 10px;border:0;border-radius:var(--r-md);background:#2B2E33;color:#ECEDEF;font:600 14px/1.2 var(--face);text-align:center}
  .fnode small{font:500 13px/16px var(--face);color:#9EA3AA;display:-webkit-box;-webkit-box-orient:vertical;-webkit-line-clamp:2;line-clamp:2;overflow:hidden}
  .fnode .ic{width:18px;height:18px;color:#9EA3AA}
  .fin{min-width:140px}
  .fhub{min-width:180px;max-width:100%;padding:10px 14px;background:#34383E}
  .fhub .bdot{margin:0 auto 4px}
  .fouts{position:relative;display:grid;grid-template-columns:repeat(3,minmax(0,1fr));gap:6px;width:100%;max-width:520px}
  .fouts::before{content:"";position:absolute;top:0;left:calc(100% / 6);right:calc(100% / 6);height:3px;background:#2F7F95}
  .forow{display:grid;justify-items:center;min-width:0}
  .forow>.fnode{width:100%;min-height:80px}
  button.fnode{cursor:pointer}
  button.fnode[aria-checked=true]{box-shadow:inset 0 0 0 2px #7AA7F5}
  button.fnode[aria-checked=true] .ic{color:#7AA7F5}
  button.fnode[aria-checked=true] small{color:#ECEDEF}
  button.fnode[aria-disabled=true]{cursor:not-allowed}
  button.fnode:focus-visible{outline:2px solid #7AA7F5;outline-offset:2px}
  @media (hover:hover){button.fnode:not([aria-disabled=true]):hover{background:#34383E}}
  button.fnode:not([aria-disabled=true]):active{background:#3A3E45}
  .wire{display:block;width:3px;height:22px;border-radius:2px;background:#3A3E45}
  .wire[data-w=on]{background:#2F7F95}
  .wire[data-w=flow]{background:repeating-linear-gradient(180deg,#4CC3E0 0 5px,#2F7F95 5px 12px) 0 0/3px 12px;animation:pwire 1.2s linear infinite}
  @keyframes pwire{to{background-position:0 12px}}
  @media (prefers-reduced-motion:reduce){.wire[data-w=flow]{animation:none}}
  ```

- Add `'../parts/PowerFlow.tsx'` to `POWER_FILES`.
- Done when: `cd ui && bunx tsc --noEmit` passes.

#### Step 10. Create `ui/src/parts/AutoOff.tsx` (P2).

- Export `AutoOff(): JSX.Element | null`. Move into it from `Power.tsx`: the `at`/`now` local tick state, the effects that set
  `at` on `countdown_left_s` and `countdown_ctl` changes and tick `now` each second while `countdown_ticking`, and the
  `cdLeft(...)` call. Use its own `C = useCommands(JSON.stringify(p ?? null))` and its own save-result line `sl` for the preset
  save. Render `null` without the power state or settings.
- Constants: `const PRESETS = [900, 1800, 3600, 7200] as const;` with a comment. Labels: `t('min', 15)`, `t('min', 30)`,
  `t('cd_hr', 1)`, `t('cd_hr', 2)`.
- Derived values: `v = cdView(p.countdown_ctl, p.auto_off, p.countdown_ticking, left)`; `digits = left === null ? '--' : fmtDur(left)`;
  `frac = left === null ? 0 : Math.min(100, (left * 100) / Math.max(1, left, pc.pwr.countdown_s))`; `end` = the clock time of
  `Date.now() + left * 1000` formatted like the Status `done_at` time: `toLocaleTimeString(lang.value === 'zh' ? 'zh-CN' : [], { hour: 'numeric', minute: '2-digit' })`.
- Markup inside `<div class="group"><h2>{t('pw_auto')}</h2><div class="panel">`:
  1. The current Auto power-off switch row (`#pwAo`, `#pwAoL`, `ao_h` hint, `auto_off_set` with `withCfg`), then `<Msg l={C.line.ao} />`.
  2. `<div class="cdbox" data-dim={v.dim ? '' : undefined} data-warn={v.warn ? '' : undefined}>`:
     `<div class="cdhead"><b>{t(v.word)}</b>{line ? <span class="hint">{line}</span> : null}</div>`, where `line` is
     `t('cd_end_at', end)` for `'end'`, `t('cd_gate_h')` for `'cd_gate_h'`, else empty;
     `<p class="cdnum" aria-hidden="true">{digits}</p>`;
     `<div class="track" aria-hidden="true"><span style={{ '--p': `${frac}%` }} /></div>`;
     `<p class="vh" role="timer">{t('cd_sr', t(v.word), digits)}</p>`.
  3. `<div class="segrow"><Seg class="wide" role="group" aria-label={t('cd_dur_e')}>` with one button per preset:
     `aria-pressed={pc.pwr.countdown_s === s}`, `disabled={p.countdown_ctl !== 0}`, click saves
     `saveCfg({ pwr: { countdown_s: s } })` and sets `sl` to the error message on a throw.
  4. `<div class="btns">` with the current button rules: `countdown_ctl === 1` shows Pause (`countdown_pause`); otherwise Start
     (`cd_start`, ctl 0) or Resume (`cd_resume`, ctl 2 or 3) with `countdown_start` and no `seconds`; Cancel
     (`countdown_cancel`) while `countdown_ctl !== 0`. Primary look on Pause, Start, and Resume, as now.
  5. `<Msg>` lines for `cd`, `cdx`, and `sl`.
  6. With `hasTouch.value`: `<div class="row"><Icon i={tablet} /><div class="grow"><b>{t('ao_touch')}</b><small>{lims}</small></div></div>`,
     where `lims` joins with ` · ` the two texts `t('ao_lim_v', t('ao_bed'), val(bed))` and `t('ao_lim_v', t('ao_noz'), val(nozzle))`,
     and `val(l)` is `t('unknown')` for `null`, `t('ao_below', l.c)` when `l.on`, else `t('off')`.
- In `ui/src/power.css` add, with comments:

  ```css
  .cdbox{padding:12px 16px;border-top:1px solid var(--line)}
  .cdhead{display:flex;flex-wrap:wrap;align-items:baseline;justify-content:space-between;gap:4px 12px}
  .cdnum{margin:4px 0 10px;font:600 40px/1.1 var(--face);font-variant-numeric:tabular-nums}
  .cdbox[data-dim] .cdnum{color:var(--text-3)}
  .cdbox[data-warn] .cdnum{color:var(--warn-text)}
  ```

- Add `'../parts/AutoOff.tsx'` to `POWER_FILES`.
- Done when: `cd ui && bunx tsc --noEmit` passes.

#### Step 11. Move Protection and the Touch panel out of the Power page (S1, P3, P5).

`ui/src/parts/Protection.tsx`:

- Remove the `<div class="group">` wrapper and its `<h2>`. `Protection()` returns the form panel only.
- Remove the Emergency off panel and its `C.run('off', ...)` line. Keep Reset profile.
- Add the scale at the top of the panel, before the first switch row. Inputs: the draft limits
  `lim = d.lo ? num(d.lw, 10, 3000, true) : null` and `sus = d.so ? num(d.sw, 10, 3000, true) : null`, the live power
  `w = ps.power.meter.power_w`, and the profile `P.peak_w`. `top = scaleTop([lim, sus], P.peak_w)`; `pos(v) = Math.min(100, (v * 100) / top)`.
  Markup:

  ```tsx
  <div class="pscale" aria-hidden="true">
    <span style={{ '--p': `${w === null ? 0 : pos(w)}%` }} />
    {lim === null ? null : <i class={`up${edge(lim)}`} style={{ '--p': `${pos(lim)}%`, '--c': 'var(--bad)' }}><b>{`${lim} W`}</b></i>}
    {sus === null ? null : <i class={`up${edge(sus)}`} style={{ '--p': `${pos(sus)}%`, '--c': 'var(--warn)' }}><b>{`${sus} W`}</b></i>}
    {P.peak_w === null ? null : <i class={`dn${edge(P.peak_w)}`} style={{ '--p': `${pos(P.peak_w)}%`, '--c': 'var(--text-3)' }}><b>{t('pw_peak', fmtVal(P.peak_w, 1, 'W'))}</b></i>}
  </div>
  <p class="hint pscalev">{t('pr_scale_v', fmtVal(w, 1, 'W'), fmtVal(P.peak_w, 1, 'W'), fmtVal(P.avg_1m_w, 1, 'W'))}</p>
  ```

  `edge(v)` returns `' e0'` when `pos(v) < 12`, `' e1'` when `pos(v) > 88`, else `''`.
- Remove the `pr_peak` hint from the `pLw` field and the `pr_avg` hint from the `pSw` field. Keep `pr_above_s` and `pr_above_m`.
- Export `protSummary(sp: ProtectSettings, lockout: boolean): string`: `t('pw_trip_t')` while locked out, else
  `t('pr_sum_v', on(sp.limit_w), on(sp.sustained_w))` with `on(x) = x === null ? t('off') : `${x} W``.
- In `ui/src/power.css` add, with comments:

  ```css
  .pscale{position:relative;height:8px;margin:28px 16px 26px;border-radius:var(--r-sm);background:var(--well);box-shadow:inset 0 0 0 1px var(--line)}
  .pscale>span{display:block;height:100%;width:var(--p);border-radius:var(--r-sm);background:var(--data)}
  .pscale i{position:absolute;top:-4px;bottom:-4px;left:var(--p);width:2px;margin-left:-1px;background:var(--c)}
  .pscale i b{position:absolute;left:50%;transform:translateX(-50%);font-size:12px;font-weight:400;line-height:16px;color:var(--text-3);white-space:nowrap}
  .pscale i.e0 b{left:0;transform:none}
  .pscale i.e1 b{left:auto;right:0;transform:none}
  .pscale i.up b{bottom:calc(100% + 2px)}
  .pscale i.dn b{top:calc(100% + 2px)}
  .pscalev{padding:0 16px 12px}
  ```

`ui/src/parts/TouchLink.tsx`:

- Remove the `<div class="group">` wrapper and its `<h2>`; return the notes and the panel in a fragment.
- Change the meta line to `t('tc_rx', ...)` alone (drop `tc_ch`).
- Export `touchSummary(T: PowerSnap['touch']): { word: string; meta: string; tone: '' | 'ok' | 'warn' | 'bad' }`: `http` and `rx`
  as in the component; `word = t(http ? 'tc_http' : `tc_${T.state}`)`; `meta` is `''` when `T.state === 'disabled' && !http`,
  else `t('tc_rx', fmtAgo(rx === null ? null : Math.round(rx)))`; `tone` is `'ok'` for `http`, else `TONE[T.state] ?? ''`.
  The panel row uses it: `<b>{word}</b>`, `<small>{meta}</small>` when `meta` is not empty, and the dot class from `tone`.
  Callers outside the panel show `[word, meta].filter(Boolean).join(' · ')`.
- Done when: `cd ui && bunx tsc --noEmit` passes.

#### Step 12. Create `ui/src/parts/PowerDeviceSettings.tsx` and mount it.

- Export `PowerDeviceSettings({ open, onToggle }: { open: ReadonlySet<string>; onToggle: (id: string, open: boolean) => void }): JSX.Element | null`.
  Render `null` without `powerState.value` or `powerCfg.value`.
- Three groups, in this order:
  1. `<Section id="grpPProt" icon={zap} title={t('pr_title')} value={protSummary(pc.pwr.protect, p.protect.lockout)} ...><Protection /></Section>`.
  2. `<Section id="grpPOut" icon={cable} title={t('pw_behavior')} value={out} ...>` with the Output behavior panel moved from
     `Power.tsx`: the USB1 follow switch (label key changes from `pw_follow` to `pw_follow_ac`; ids `pwFollow`, `pwFolL`) with
     its `follow_set` command and `<Msg>`, and the `pw_boot` select (`pwBoot`, `pwBootL`) with its save and its result line.
     Own `useCommands` and `sl` state. `out` = `t('pw_out_v', boot)` plus `` ` · ${t('pw_follow_ac')}` `` while
     `p.usb1_follow`; `boot` = `t('pw_boot_last')` for `last`, else `t(pc.pwr.relay_boot)`.
  3. With `hasTouch.value`: `<Section id="grpPTouch" icon={tablet} title={t('tc_title')} value={ts} tone={s.tone} ...><TouchLink /></Section>`,
     where `s = touchSummary(p.touch)` and `ts = [s.word, s.meta].filter(Boolean).join(' · ')`.
- In `ui/src/screens/Device.tsx`, render `{__PD_FAMILY__ === 'power' && pw ? <PowerDeviceSettings open={openIds} onToggle={toggle} /> : null}`
  right after the heater settings line.
- In `ui/src/main.tsx`, extend the settings poll condition so it also runs while `screen.value === 'device' && family.value === 'power'`.
  Update the two comments above `CFG_POLL_MS` and the interval to name the power Settings groups.
- Add `'../parts/PowerDeviceSettings.tsx'` to `POWER_FILES`.
- Done when: `cd ui && bunx tsc --noEmit` passes.

#### Step 13. Rewrite `ui/src/screens/Power.tsx` (P1–P4, S1, S2, S3).

- Keep the notices in their current order: trip note, alert notes, the two persistence notes.
- Then `<div class="console">` with:
  1. `<PowerFlow p={p} busy={C.busy} onRelay={() => void relay(!p.relay)} onUsb={() => void C.run('usb', 'usb1_set', { on: !p.usb1 })} />`.
     Keep the `relay()` function with its lockout confirm.
  2. `<div class="panel hero pwhero" data-stale={reach.value ? undefined : ''}>` with: `<Msg l={C.line.relay} />`,
     `<Msg l={C.line.usb} />`, the meter freshness line (`m_valid`/`m_invalid`, `m_age`), the hero row with
     `<h2>` (`last_known` prefix while `!reach.value`, then `pw_trip_t` / `pw_hero_on` / `pw_hero_off`) and
     `<p class="pct">` that shows `wattsText(w)` with `<small>W</small>`, or `--` without a unit when `power_w` is null, then the
     load bar and its `pw_load` hint as now.
- Then `<div class="hcols">` with `<AutoOff />` and the Usage group:
  `<div class="group"><h2>{t('pw_usage')}</h2><div class="panel pwuse">` with a `dl.facts` of Current (`m_a`, `fmtVal(current_a, 3, 'A')`)
  and Energy (`m_kwh`, `fmtVal(energy_kwh, 3, 'kWh')`), the `en_null` hint when energy is null, `<MeterGraph limit={L ? L.ref : null} />`,
  the Reset energy button row (`pwbtns`) with its confirm, and `<Msg l={C.line.en} />`.
- Then the status rows: `<div class="group"><div class="panel">` with
  `<StatusRow icon={zap} title={t('pr_title')} value={protSummary(pc.pwr.protect, P.lockout)} href="#device" group="grpPProt" />`
  and, with `hasTouch.value`, `<StatusRow icon={tablet} title={t('tc_title')} value={[s.word, s.meta].filter(Boolean).join(' · ')} tone={s.tone} href="#device" group="grpPTouch" />`
  where `s = touchSummary(p.touch)`.
- Remove: the faceplate, the hero Voltage and Frequency facts (the Mains node shows them), the hero countdown footer (S3), the
  Auto power-off group (now `AutoOff`), the Output behavior group, `<Protection />`, `<TouchLink />`, `DUR_MAX`, `dur`, `durErr`,
  `durSaved`, `checkDur`, `savePwr`, and every import that becomes unused.
- In `ui/src/power.css` add `.pwuse{padding:16px}` with a comment.
- Update the file header comment to the new page order.
- Done when: `cd ui && bunx tsc --noEmit` passes.

#### Step 14. Simplify the power brand mark (Decision 6).

- In `ui/src/parts/BrandMark.tsx`, power branch: return `<><Icon i={power} />{dot}</>`, where `dot` is
  `<i class="bdot" data-ind={ind} aria-hidden="true" />` while a light is known (same `on`/`up` rules as now, with
  `ind = indShown(p.indicator, otaRun.value)`), else the hollow `<OffDot />`. Keep the icon-only return for a firmware without
  `indicator`. Remove the button, `toast`, and `indLabel` use. Update the file header comment.
- In `ui/src/power.css`, delete the three `.bmark` rules and update the comment above them.
- Done when: `cd ui && bunx tsc --noEmit` passes.

#### Step 15. Remove unused power code, copy, and styles.

- Delete `cdHint` and the `CdHint` type from `ui/src/lib/power.ts` after `rg -n "cdHint|CdHint" ui/src` shows no other user.
- Run the unused-key check for: `cd_h`, `cd_idle_h`, `cd_restart`, `cd_default`, `cd_dur`, `cd_dur_l`, `cd_saved`, `cd_title`,
  `cd_left_v`, `tc_ch`, `pr_peak`, `pr_avg`. Delete the unused ones.
- Run `rg -n "pwmsg|pwbtns|pwhero|pload|pwgraph|gdot" ui/src` and keep each class that a component still uses.
- Done when: `cd ui && bunx tsc --noEmit` passes, and the unused-key check reports no candidate that is both unused and still in
  `en.ts`.

#### Step 16. Update the PWR documentation of the web UI.

- `products/pwr/API.md`, section "Web UI":
  - Feature table: the `touch` row reads: "The Panda Touch group of Settings and the Panda Touch status row of Power. It does not
    depend on the link state, so a lost link can still be unbound."
  - Rewrite "Power page" to describe: the header **Emergency off** on every screen (arm, then act within 3 s; disabled during a
    lockout); the plain header status light; the order notices, energy flow, hero, Auto power-off, Usage, status rows; the
    energy flow map (Mains with voltage and frequency, the hub with the status light in words, **AC output** and **USB1**
    switches with the current switch rules, **USB2** always on, lit and flowing wires); the hero (state word, power in W, load
    bar); **Auto power-off** (switch, state word, `h:mm:ss` digits that do not tick while frozen, the end time, the gate hint,
    presets 15 min, 30 min, 1 h, 2 h that save `countdown_s` and are disabled unless the control is 0, Start, Resume, Pause,
    Cancel, the Panda Touch start row); **Usage** (Current, Energy, the 60 s graph, Reset energy); the two status rows; two
    columns from 900 px for Auto power-off and Usage.
  - Rewrite "Device settings page" to list Wi-Fi, **Protection** (scale, limit fields, Reset profile), **Output behavior**
    (USB1 follows AC output, AC output after restart), **Panda Touch** (with the `touch` feature), Hotspot, Network name,
    Appearance and language, Firmware, Settings file, the event log, and Restart or reset.
- `products/pwr/README.md`: replace "a Power page with the protection settings, the shared Wi-Fi, Home Assistant, and device
  settings" with "a Power page, Settings groups for protection, output behavior, and the Panda Touch, the shared Wi-Fi, Home
  Assistant, and device settings".
- Done when: `rg -n "faceplate|Restart countdown|Save as default|seconds, with its error" products/pwr/API.md` returns nothing.

#### Step 17. Check and commit Phase B.

- Run `cd ui && bun test src/lib && bunx tsc --noEmit && bun run build`. Record the power size.
- Run the browser harness of the Verification section for the power scenarios.
- Commit message: `ui(pwr): header Emergency off, energy flow, tabular countdown, and Settings groups`.
- Done when: the commands pass, the power bundle is under the limit, the harness power checks pass, and `git status --short`
  is empty.

### Phase C: heater family (Breath)

#### Step 18. Change `statusKeys` in `ui/src/lib/heater.ts` (S3).

- `case 'fault':` returns `k` (no line, no action). Remove `'off'` from the `act` union of `StatusKeys`.
- In `ui/src/screens/Heater.tsx`, delete the `case 'off':` line of `act()`, so `tsc` passes (the header carries Turn off).
- In `ui/src/lib/heater.test.ts`, change the fault expectation to
  `expect(statusKeys('fault', 'driver')).toEqual({ title: 'ht_op_fault', line: null, line2: null, act: null });`. In the header
  comment, replace "a Turn off action for a latched fault" with "no line and no action for a latched fault, because the fault
  notice carries the text and the header carries Turn off".
- Done when: `cd ui && bun test src/lib/heater.test.ts` passes.

#### Step 19. Change the heater copy.

Heater block of `en.ts` / `zh.ts`. New keys:

| Key | en | zh |
|---|---|---|
| `ht_bed_v` | Bed {0} °C | 热床 {0} °C |
| `hd_tgt_v` | Drying target {0} °C | 烘干目标 {0} °C |

Changed text: `ht_r_off` → en `Select a mode to switch on.`, zh `选择模式即可开启。` (no placeholder).

- In `Heater.tsx` `lineArgs`, delete the `ht_r_off` and `ht_r_fault` cases.
- Done when: `cd ui && bunx tsc --noEmit` passes.

#### Step 20. Add `HeaterStop` to `ui/src/parts/HeaterBits.tsx` and mount it (Decision 2).

- Export `HeaterStop(): JSX.Element | null`. `h = heaterState.value?.heater`; render `null` without `h`. Local `busy` state.
- `no = (h.mode === 'off' && !h.fault.code) || !reach.value || otaRun.value || h.op === 'update' || busy`.
- Press: do nothing while `no`; else set `busy`, `await cmd('heater_enable', { on: false })`, toast `cmd_pending` on `pending`,
  toast the message on a throw, `await loadState().catch(() => undefined)`, clear `busy`.
- Markup: `<button type="button" class="estop" aria-disabled={no ? 'true' : undefined} onClick={() => void press()}><Icon i={power} /><span>{t('hx_turn_off')}</span></button>`.
- In `ui/src/app.tsx`, render `{__PD_FAMILY__ === 'heater' && fam === 'heater' ? <HeaterStop /> : null}` right after the
  `PowerStop` line.
- Add `'cmd_pending'` to `SHARED_KEYS` in `ui/src/lib/heaterCopy.test.ts` (alphabetical position).
- Done when: `cd ui && bunx tsc --noEmit && bun test src/lib/heaterCopy.test.ts` passes.

#### Step 21. Create `ui/src/parts/HeaterDial.tsx` (H1, H2, H4).

- Export `HeaterDial({ h, C, title, off, busy, onMode }: { h: HeaterSnap; C: HeaterSettings; title: string; off: boolean; busy: boolean; onMode: (m: 'auto' | 'on' | 'dry') => void }): JSX.Element`.
- Move the target editing from `Heater.tsx` into it: the shared target as a number state `tgt` (start `C.heater.target_c`),
  the save status `st` (`'' | 'saving' | 'saved' | 'bad'`), the 800 ms save timer, the effect that follows a changed
  `C.heater.target_c` while no save runs and no timer waits, and the save with `saveCfg({ heater: { target_c } })`, the
  2 s Saved status, `ht_not_saved`, and the error toast. `step(d)` sets `tgt` to `Math.max(0, Math.min(60, tgt + d))` and
  restarts the timer. The typed field and its range error go away.
- Geometry constants with comments: `R = 86`, `C0 = 2 * Math.PI * 86` (540.35), `ARC = C0 * 0.75` (405.27), `RD = 70`,
  `CD = 2 * Math.PI * 70` (439.82), `LO = 15`, `HI = 60`. `frac(c) = Math.max(0, Math.min(1, (c - LO) / (HI - LO)))`.
- Values: `chOk = h.chamber.valid && h.chamber.c !== null`; `fc = chOk ? frac(h.chamber.c!) : 0`;
  `ft = h.target.eff_c === null ? null : frac(h.target.eff_c)`; `dry = h.mode === 'dry' || (h.selected === 'dry' && h.mode === 'off')`;
  `fd = h.dry.running && h.dry.total_s ? (h.dry.total_s - (h.dry.left_s ?? 0)) / h.dry.total_s : null`.
- Markup inside `<div class="hstage" data-stale={reach.value ? undefined : ''}>`:
  1. `<div class="hdial">` with `<svg viewBox="0 0 200 200" aria-hidden="true">`:
     - track `<circle class="dt" cx="100" cy="100" r="86" stroke-dasharray="405.27 540.35" transform="rotate(135 100 100)" />`;
     - fill, only while `chOk && fc > 0`: `<circle class="df" data-heat={h.op === 'heating' ? '' : undefined} ... stroke-dasharray={`${(ARC * fc).toFixed(2)} 540.35`} transform="rotate(135 100 100)" />`;
     - dry rings, only while `fd !== null`: `<circle class="dr" cx="100" cy="100" r="70" />` and
       `<circle class="drf" ... r="70" stroke-dasharray={`${(CD * fd).toFixed(2)} 439.82`} transform="rotate(-90 100 100)" />`;
     - knob, only while `ft !== null`: angle `a = (135 + 270 * ft) * Math.PI / 180`,
       `<circle class="dk" cx={100 + 86 * Math.cos(a)} cy={100 + 86 * Math.sin(a)} r="9" />`.
  2. `<div class="hdmid">`: `<span class="pct" aria-describedby="htLine">` with `h.chamber.c.toFixed(1)` and `<small>°C</small>`
     while `chOk`, else `--`; `<h2>{title}</h2>`; then for `dry` `<span class="hdlbl">{t('hd_tgt_v', h.dry.target_c)}</span>`, else
     the stepper `<span class="stepper"><button type="button" aria-label={t('ht_dec')} disabled={off || tgt <= 0} onClick={() => step(-1)}>−</button><output>{`${tgt} °C`}</output><button type="button" aria-label={t('ht_inc')} disabled={off || tgt >= 60} onClick={() => step(1)}>+</button></span>`,
     the label `<span class="hdlbl">{t(h.selected === 'on' ? 'ht_target_l' : 'ht_cap_l')}</span>`, and
     `<span class="msg" role="status">` with `saving`, `saved`, `ht_not_saved`, or empty.
  3. `<div class="hdends" aria-hidden="true"><span>15 °C</span><span>60 °C</span></div>` (inside `.hdial`, after `.hdmid`).
  4. After `.hdial`, when not `dry`: `<p class="hdhint" id="htTgtH">{t(h.selected === 'on' ? 'ht_target_h' : 'ht_cap_h')}</p>`.
     Both stepper buttons take `aria-describedby="htTgtH"`. The hint keeps the facts that 0 °C runs the blower only or turns
     heating off, and that the maximum caps each material target.
  5. Then: `<Seg role="group" aria-label={t('hm_group')}>` with three buttons for `auto`, `on`, `dry`
     (labels `modeName(m)`): `aria-pressed={h.mode === m}`, `aria-disabled={off || busy ? 'true' : undefined}`,
     `aria-busy={busy ? 'true' : undefined}`, click `if (!off && !busy && h.mode !== m) onMode(m)`.
- In `ui/src/heater.css`, add with comments:

  ```css
  .hstage{display:grid;justify-items:center;gap:12px;padding:16px 16px 14px;background:linear-gradient(#2B2E33,#121316 60%);color:#ECEDEF}
  .hdial{position:relative;width:min(100%,260px);aspect-ratio:1}
  .hdial svg{position:absolute;inset:0;width:100%;height:100%}
  .hdial circle{fill:none}
  .hdial .dt{stroke:rgb(255 255 255/.1);stroke-width:14;stroke-linecap:round}
  .hdial .df{stroke:#4CC3E0;stroke-width:14;stroke-linecap:round}
  .hdial .df[data-heat]{stroke:#FF8A4C}
  .hdial .dr{stroke:rgb(255 255 255/.08);stroke-width:4}
  .hdial .drf{stroke:#4DABF7;stroke-width:4;stroke-linecap:round}
  .hdial .dk{fill:#F1F3F5;stroke:#0B0C0E;stroke-width:3}
  .hdmid{position:absolute;inset:20% 14%;display:grid;align-content:center;justify-items:center;gap:4px;text-align:center}
  .hdmid .pct{font-size:44px}
  .hdmid .pct small{color:#9EA3AA}
  .hdmid h2{font:600 15px/1.25 var(--face);color:#B9BDC4}
  .hdlbl{font-size:12px;line-height:1.3;color:#9EA3AA}
  .hdmid .msg{font-size:12px;color:#B9BDC4}
  .hdmid .stepper{background:rgb(255 255 255/.06);border-color:rgb(255 255 255/.14);box-shadow:none;color:#ECEDEF}
  @media (hover:hover){.hdmid .stepper button:hover{background:rgb(255 255 255/.08)}}
  .hdmid .stepper button:active:not(:disabled){background:rgb(255 255 255/.14)}
  .hdends{position:absolute;left:14%;right:14%;bottom:6%;display:flex;justify-content:space-between;font-size:12px;color:#9EA3AA}
  .hdhint{max-width:320px;margin:0;font-size:12px;line-height:1.4;color:#9EA3AA;text-align:center}
  .hstage .seg{background:rgb(255 255 255/.08)}
  .hstage .seg>button{color:#B9BDC4}
  @media (hover:hover){.hstage .seg>button:not([aria-pressed=true]):hover{color:#ECEDEF}}
  .hstage .seg>button[aria-disabled=true]{cursor:not-allowed}
  ```

- Done when: `cd ui && bunx tsc --noEmit` passes.

#### Step 22. Rewrite `ui/src/screens/Heater.tsx` (S1, S3, S4, H1–H3).

- Keep: the notice stack and `note()` (the fault note keeps Turn off and Fault details), `ann` announcements, the restart
  toast, the fault history load, the Dry draft and its save, `dryStop`, `fReset`, `noReset`.
- Remove: `KEYS`, `SCALE_MIN_C`, `SCALE_MAX_C`, `scalePct`, `press`, `power`, the target state and timer (moved to
  `HeaterDial`), the `off` case of `act()`, the keys housing, `.hscale`, `.htgt`, the Heater fact, `PrinterDataRow`, the Dry
  progress row (`hd_left_v` and its track), the in-panel filter due Note, and the material group.
- Console: `<div class="console">` with `<HeaterDial h={h} C={C} title={title} off={off} busy={!!R.busy.mode} onMode={m => void R.run('mode', 'heater_mode', { mode: m })} />`,
  where `title` is `t(k.title)` with the `last_known` prefix while `!reach.value`. Then `<div class="panel hero" data-stale={reach.value ? undefined : ''}>` with `.hmsg` (mode result), the
  context line `ctx`, `.hline#htLine` (line, `act()`, `<Msg l={R.line.act} />`), and `dl.facts` with Element (`ht_f_el`),
  Blower (`ht_f_air`, `fdot data-k="air"`, On or Off), and the Time fact when `timeFact(h)` is not null.
- Mode panel, in place of the current mode group:
  - Dry (`h.mode === 'dry' || (h.selected === 'dry' && h.mode === 'off')`): the current Dry group without the progress row.
  - Auto (`h.selected === 'auto'`): `<section class="hgrp"><h2>{t('hm_auto_h')}</h2><div class="panel">` with:
    1. The rule scale: `pos(v) = Math.max(0, Math.min(100, (v * 100) / 120))`;
       `<div class="hrule" aria-hidden="true" style={{ '--f': `${pos(f)}%`, '--h': `${pos(ht)}%` }}>` with
       `<i class={edge(f)} style={{ '--p': `${pos(f)}%` }}><b>{`${f} °C`}</b></i>`, the same for `ht`, and, while `P.bed !== null`,
       `<i class={`bed${edge(P.bed)}`} style={{ '--p': `${pos(P.bed)}%` }}><b>{t('ht_bed_v', P.bed.toFixed(0))}</b></i>`, where
       `f = C.heater.filter_trig_c` and `ht = C.heater.heat_trig_c`.
    2. The current triggers row (`ht_trig_v` and the Change link to `grpHTrig`).
    3. Without `noPrinter`, the material row: `<b>` with the current material title rules (unconfirmed with spinner,
       `hm_old_relay` for `old_relay` or `missing`, else `hm_mat_v` with name and tray), `<small>` with
       `ht_eff_none` when `h.target.src === 'none' || h.target.eff_c === null`, else
       `t('ht_eff_v', h.target.eff_c, clsLabel(h.material.cls), h.target.class_c ?? '?', C.heater.target_c)`, and the
       `hm_edit` link to `grpHMat`.
  - On: no panel.
- Then `<HeaterGraph />`, then the Filter group (current content without the in-panel due Note).
- Then the printer status row: `<section class="hgrp"><div class="panel"><StatusRow icon={printerIc} ... href="#printer" /></div></section>`
  with title `noPrinter ? t('hp_empty_t') : (P.name || C.printer.name)`, value `noPrinter ? t('hp_connect') : linkWord(P, P.link, true)`,
  and tone `noPrinter ? undefined : linkTone(P.link)` (`ui/src/lib/conn.ts`).
- Define a local `edge(v)` in `Heater.tsx` with the rule of Step 11: `' e0'` when `pos(v) < 12`, `' e1'` when `pos(v) > 88`,
  else `''`.
- Update the file header comment to the new page order.
- In `ui/src/heater.css`: delete `.hhous`, `.hhous [role=group]`, every `.hkey` rule (also inside the `max-width:399px` media
  query), `.htgt`, `.connrow`, `.hscale` rules, and `.fdot[data-k=heat][data-on]`. Keep `.led` (the brand mark uses it). Add,
  with comments:

  ```css
  .hrule{position:relative;height:10px;margin:28px 16px 30px;border-radius:var(--r-sm);box-shadow:inset 0 0 0 1px var(--line);background:linear-gradient(90deg,var(--well) var(--f),color-mix(in srgb,var(--data) 35%,var(--well)) var(--f) var(--h),color-mix(in srgb,var(--heat) 45%,var(--well)) var(--h))}
  .hrule i{position:absolute;top:-5px;bottom:-5px;left:var(--p);width:2px;margin-left:-1px;background:var(--text-3)}
  .hrule i b{position:absolute;bottom:calc(100% + 2px);left:50%;transform:translateX(-50%);font-size:12px;font-weight:400;line-height:16px;color:var(--text-3);white-space:nowrap}
  .hrule i.e0 b{left:0;transform:none}
  .hrule i.e1 b{left:auto;right:0;transform:none}
  .hrule .bed{top:50%;bottom:auto;width:16px;height:16px;margin:-8px 0 0 -8px;border-radius:50%;background:var(--panel);box-shadow:0 0 0 3px var(--text)}
  .hrule .bed b{top:calc(100% + 6px);bottom:auto;font-weight:600;color:var(--text)}
  ```

- Done when: `cd ui && bunx tsc --noEmit` passes.

#### Step 23. Move the job materials to the Printer page.

- In `ui/src/screens/HeaterPrinter.tsx`, in the tray and material panel, add after the class row, while
  `h.material.job.length >= 2`: `<div class="row"><div class="grow">{t('hm_job_l')}<small>{t('hm_job_h')}</small></div><span class="val">{h.material.job.map(clsLabel).join(', ')}</span></div>`.
- Done when: `cd ui && bunx tsc --noEmit` passes.

#### Step 24. Change the heater brand dot (H4).

- In `ui/src/parts/BrandMark.tsx`, heater branch: the dot uses the light of the active mode key:
  `data-l={h.mode === 'off' ? 'off' : h.leds[h.mode]}` and `--c` `#3DDC84` (auto), `#FFD43B` (on), `#4DABF7` (dry). Keep a
  module constant `MODE_LED` with these colors and a comment. Update the file header comment.
- Done when: `cd ui && bunx tsc --noEmit` passes.

#### Step 25. Remove unused heater copy.

- Run the unused-key check for: `ht_r_fault`, `ht_f_heat`, `hm_power`, `hm_src_relay`, `hm_src_direct`, `hm_cls_l`,
  `ht_tg_none`, `hd_left_v`, `hm_on_h`, `hd_timer_h`, `hf_due_t`, `hf_due_p`. Delete the unused ones.
- List the non-prefixed keys of the heater files:
  `rg -o --no-filename "t\('([a-z0-9_]+)'" -r '$1' ui/src/screens/Heater.tsx ui/src/screens/HeaterPrinter.tsx ui/src/parts/HeaterDial.tsx ui/src/parts/HeaterBits.tsx | sort -u | rg -v '^(ht|hm|hx|hi|hd|hg|hf|hp|hs|hsu|he)_'`.
  Add each listed key that `SHARED_KEYS` lacks to `SHARED_KEYS` in `ui/src/lib/heaterCopy.test.ts`.
- Done when: `cd ui && bun test src/lib/heaterCopy.test.ts` passes.

#### Step 26. Check and commit Phase C.

- Run `cd ui && bun test src/lib && bunx tsc --noEmit && bun run build`. Record the heater size.
- Run the browser harness for the heater scenarios.
- Commit message: `ui(breath): header Turn off, thermostat dial, Auto rule scale, and printer status row`.
- Done when: the commands pass, the heater bundle is under the limit, the harness heater checks pass, and `git status --short`
  is empty.

### Phase D: light family (Status, Jetpack)

#### Step 27. Split the device drawing out of `ui/src/parts/Beacon.tsx` (S5).

- Export `const BAND: readonly Screen[] = ['lights', 'plights', 'setup'];` with a comment: the pages that show the sticky band.
- Export `useLightDrawing(ref: RefObject<HTMLDivElement>, logoRef: RefObject<HTMLDivElement>, glow: boolean): boolean`. Move
  into it: the speed clock, `glowT`, the `on` value (`!!localProfile(...)`), the effect that draws the device frame and the logo
  on document changes, and the local painter. Return `on`. Changes:
  - `drawDevice(el, s, c, ring, glow)` calls `setGlow` only when `glow` is true.
  - The painter computes `vis = visible(el)` and `due = glow && wall - glowT.current >= 250`; it returns early when neither
    holds; it paints only when `vis`; it sets the glow only when `due`. So the header dot keeps its glow while the band hides.
- `Beacon()` calls `useLightDrawing(ref, logoRef, true)`. Move `pv.value = ...` into its own effect on `st.value`.
- Set `hidden={!BAND.includes(screen.value)}` on the band root (both the bar and the ring layouts).
- Move `#pinSay` and `#stateSay` out of `.caplive` into a sibling after the band: `<div class="vh" aria-live="polite"><span id="pinSay">{pvSay}</span><span id="stateSay">{stSay}</span></div>`,
  returned in a fragment with the band. A hidden band then still speaks the Now showing change on Status.
- In `ui/src/app.tsx`, show `<OfflineNote />` also for `__PD_FAMILY__ === 'light' && fam === 'light' && !BAND.includes(screen.value)`,
  and update the comment above it.
- Done when: `cd ui && bunx tsc --noEmit` passes.

#### Step 28. Build the Status console and status rows in `ui/src/screens/Status.tsx` (L1, L2, L3, L5, S2, S3, S4).

- Add `LightStage({ pct }: { pct: number }): JSX.Element` in `Status.tsx`. It calls `useLightDrawing(ref, logoRef, false)` and
  renders, with `key={f.ring ? 'ring' : 'bar'}` on its root `<div class="lstage" aria-hidden="true" data-stale={reach.value ? undefined : ''}>`:
  - Bar product: `<div class="housing"><div class="strip" ref={ref} data-local={local ? 'true' : undefined} /></div>`, then,
    while `pct >= 0`, `<div class="ruler" style={{ '--n': String(n), '--p': `${pct}%` }}><i />{fill ? <span>{t('st_leds', Math.round((n * pct) / 100), n)}</span> : null}</div>`,
    where `n = cfg.value?.light.led_count || 25` and `fill` is true when the Printing profile has `fill` on and an effect outside
    `TEMP_FXS`.
  - Ring product: `<div class="ringbig">`, with, while `pct >= 0`,
    `<svg class="parc" viewBox="0 0 100 100"><circle class="pt" cx="50" cy="50" r="48" /><circle class="pf" cx="50" cy="50" r="48" stroke-dasharray={`${(pct * 3.016).toFixed(1)} 301.6`} /></svg>`,
    then `<div class="ringhouse big"><div class="ring" ref={ref} data-local={local ? 'true' : undefined} /></div>`; after
    `.ringbig`, with `features.value.logo`, `<div class="logohouse"><div class="strip" ref={logoRef} /></div>`.
- Page body after the notes: `<div class="console"><LightStage pct={pct} /><Hero src={src} link={link} /></div>`, then the
  status rows in `<div class="group"><div class="panel">`:
  - With a printer source: `<StatusRow icon={palette} title={t('theme')} value={th ? t(`th_${th}`) : t('th_custom_s')} href="#lights" />`,
    with `th = themeOf(c.light.states)`.
  - Always: `<StatusRow icon={...} title={...} value={...} tone={ps ? tone : undefined} href="#device" group="grpSrc" />` with the
    icon of the current Printer row, the title `!ps || (src === 'bambu' && !bound.value) ? t('no_printer') : name`, and the
    value: `t('pm_ddp')` for `ddp`; `t(musicMode.value ? 'pm_music' : 'pm_manual')` for `none`; for `ha`
    `` `${t('pm_ha')} · ${link === 'offline' ? t('lh_offline') : linkWord(P, link, false)}` ``; `t('pm_setup')` for an unbound
    Bambu printer; otherwise `[model, linkWord(P, link, true)].filter(Boolean).join(' · ')`.
- `Hero` changes:
  - Remove the hero `.track` progress bar (the ruler or arc shows progress).
  - Printer variant: `data-stale` on the hero while `(link !== 'live' && known) || !reach.value`. Other variants: while `!reach.value`.
  - `sub.unknown`: `t('sub_unknown')` for a live link, `''` for `offline`, `auth_failed`, or `stale` (the note carries the
    magenta light, S3), else `t('sub_unknown_off')`.
- Remove `ConnRow`, the Printer group, the leader-rule disclosure, the lifecycle group, the `pickState` import, the `Lifecycle`
  import, `connText` and `ConnText`, `dupLink`, `cn`, `relayed`, `edit`, and every import that becomes unused.
- Update the file header comment to the new page order.
- In `ui/src/light.css`, add with comments:

  ```css
  .lstage{display:grid;justify-items:center;gap:10px;padding:16px;background:#0B0C0E}
  .lstage>.housing{width:100%}
  .ruler{position:relative;justify-self:stretch;height:22px;margin:0 16px;background:repeating-linear-gradient(90deg,rgb(255 255 255/.25) 0 1px,transparent 1px calc(100% / var(--n))) 0 0/100% 6px no-repeat}
  .ruler i{position:absolute;top:-2px;left:var(--p);width:2px;height:12px;margin-left:-1px;border-radius:1px;background:#ECEDEF}
  .ruler span{position:absolute;top:10px;left:clamp(48px,var(--p),calc(100% - 48px));transform:translateX(-50%);font-size:12px;color:#B9BDC4;white-space:nowrap}
  .ringbig{position:relative;display:grid;place-items:center;width:184px;height:184px}
  .parc{position:absolute;inset:0;width:100%;height:100%;transform:rotate(-90deg);fill:none;stroke-width:2.5;stroke-linecap:round}
  .parc .pt{stroke:rgb(255 255 255/.12)}
  .parc .pf{stroke:#ECEDEF}
  .ringhouse.big{width:164px;height:164px}
  .ringhouse.big::before{inset:44px}
  .ringhouse.big .ring{--r:60px;--circ:377px}
  .ringhouse.big .ring i{width:clamp(2px,calc(var(--circ) / var(--n,12) - 8px),18px);height:20px}
  ```

- Done when: `cd ui && bunx tsc --noEmit` passes.

#### Step 29. Replace the lifecycle diagram with the state grid (L1, L4; Decision 10).

`ui/src/parts/Lifecycle.tsx`:

- Delete `FORK`, `Node`, and `Lifecycle`, and the `pv` import. Keep `NODE_ORDER`, `nodeProfile`, `previewFrame`, `nodeFrame`,
  `swatch`, and `StateChips`. Update the file header comment: the state previews and the state grid of Customize printer lights.
- `StateChips` markup: keep the buttons, swatch, name, branch note, and Now tag. Keep `id="lifeChips"` and `role="group"`.

`ui/src/screens/PrinterLights.tsx`:

- Render one picker at every width: `<div class="panel" id="statesPanel"><StateChips prof={v.states} music={im ? v.music : undefined} now={now} sel={id} onPick={pickState} />{editor}</div>`.
- Render `undoBtn` only in the page bar. In `undoAll`, always move the focus to `#h-plights` (the chip branch goes away).
- Delete `WIDE_PANEL`, `showPickedChip`, the `narrow` state, the `chipRow` ref, the three effects that track `narrow`, the
  chip row height, and the picked chip scroll, and `choose`. Pass `pickState` as `onPick` (it sets `sel` and stores it).
  Delete the `Lifecycle` and `trackHeight` imports.
- Update the file header comment and the comments that name the chip row or the diagram.

`ui/src/light.css`:

- Delete: `.lifewrap`, `.life` (and `.life::before`), `.fork` rules, every `.node` rule (including `a.node`, `button.node`,
  `.node.now`, `.node.pinned`, `.node .prog`, `.node small`, `.node .mini`, `.nh`), `.lifenote`, the `@container (min-width:560px)`
  block, `.chiprow` rules, `.chiprow .txt-long`, the `max-width:399px` chip row media query,
  `html[data-screen=plights]:has(.chiprow)`, and `.ring.ringnode` rules. Keep `.nowtag`.
- Replace `.chips` and `.chip` layout rules with:

  ```css
  .chips{display:grid;grid-template-columns:repeat(auto-fill,minmax(76px,1fr));gap:6px;padding:16px 16px 4px}
  .chip{position:relative;display:grid;gap:6px;justify-items:start;align-content:start;min-height:44px;padding:8px 6px 8px 8px;border:1px solid var(--line-strong);border-radius:var(--r-md);background:var(--panel);box-shadow:var(--shadow-1);font:inherit;font-size:13px;color:var(--text-2);text-align:left;cursor:pointer;transition:border-color .15s ease-out,background-color .15s ease-out}
  .chip b{font-weight:600;overflow-wrap:anywhere}
  .chip .sw{width:100%;height:6px;border-radius:3px;background:var(--c,#050505);box-shadow:0 0 0 2px #121316}
  ```

  Keep the chip hover, active, branch, pressed, and `.chip .nowtag` rules.
- Done when: `cd ui && bunx tsc --noEmit` passes, and `rg -n "lifewrap|chiprow|chips-h|\.node\b|WIDE_PANEL" ui/src ui/style.css`
  returns nothing.

#### Step 30. Add effect tiles (L4; Decision 11).

- In `ui/src/parts/ProfileFields.tsx`, export
  `FxTiles({ value, fxs, base, onPick }: { value: Fx; fxs: readonly Fx[]; base: Profile; onPick: (k: Fx) => void }): JSX.Element`.
  Markup:

  ```tsx
  <fieldset class="fxt full">
    <legend class="lbl">{t('effect')}</legend>
    <div class="fxgrid">
      {fxs.map(k => (
        <label key={k} class="fxtile">
          <input type="radio" name={name} value={k} checked={value === k} onChange={() => onPick(k)} />
          <span class="fxbox"><LedStrip n={10} class="mini" frame={(tm, pos) => f(k)(tm, pos, 10)} /><span>{fxName(k)}</span></span>
        </label>
      ))}
    </div>
  </fieldset>
  ```

  `name = useId()`; `f(k) = previewFrame({ ...base, effect: k, fill: false }, -1)`.
- In `ProfileFields`, replace the effect `<label>` and `<select>` with `<FxTiles value={p.effect} fxs={mainFxs.value} base={p} onPick={k => set({ effect: k })} />`.
- In `ui/src/screens/Lights.tsx` `LogoTab`, replace the effect `<label>` and `<select>` with
  `<FxTiles value={lg.effect} fxs={logoFxs.value} base={{ effect: lg.effect, color: lg.color, brightness: 100, speed: lg.speed, speed_fan: false, fill: false, rest: '#000000' }} onPick={k => set({ logo: { effect: k } })} />`.
- In `ui/src/light.css`, add with comments:

  ```css
  .fxt{border:0;margin:0;padding:0;min-width:0}
  .fxgrid{display:grid;grid-template-columns:repeat(auto-fill,minmax(104px,1fr));gap:6px}
  .fxtile{position:relative;display:block}
  .fxtile input{position:absolute;inset:0;width:100%;height:100%;margin:0;opacity:0;cursor:pointer}
  .fxbox{display:grid;gap:6px;min-height:44px;padding:8px;border:1px solid var(--line-strong);border-radius:var(--r-md);background:var(--panel);font-size:13px;color:var(--text-2);transition:border-color .15s ease-out,background-color .15s ease-out}
  .fxbox .mini{height:10px;padding:2px 3px;gap:1px}
  @media (hover:hover){.fxtile:hover .fxbox{border-color:var(--text-3)}}
  .fxtile input:checked+.fxbox{border-color:var(--accent);background:var(--accent-fill);color:var(--text);box-shadow:inset 0 0 0 .5px var(--accent)}
  .fxtile input:focus-visible+.fxbox{outline:2px solid var(--accent);outline-offset:2px}
  @media (forced-colors:active){.fxtile input:checked+.fxbox{outline:3px solid Highlight}}
  ```

- Done when: `cd ui && bunx tsc --noEmit` passes, and `rg -n "<select data-(k|lk)=\"effect\"" ui/src` returns nothing.

#### Step 31. Change the light copy.

Light block of `en.ts` / `zh.ts`. New keys:

| Key | en | zh |
|---|---|---|
| `st_leds` | {0} of {1} LEDs | {1} 个 LED 中的 {0} 个 |
| `th_custom_s` | Custom | 自定义 |

- Run the unused-key check for: `sub_unknown_problem`, `life_title`, `life_note_s`, `life_note_l`, `life_edit`, `connection`,
  `chg_conn`, `progress`, `cn_lead_more`, `cn_lead_hint`, `chg_src`, `src_title`. Delete the unused ones.
- Run `rg -n "connrow|nowline" ui/src ui/style.css` and delete each rule in `ui/style.css` or `ui/src/light.css` that no
  component uses any more.
- Done when: `cd ui && bun test src/lib/familyCopy.test.ts` passes.

#### Step 32. Check and commit Phase D.

- Run `cd ui && bun test src/lib && bunx tsc --noEmit && bun run build`. Record the light size.
- Run the browser harness for the light scenarios.
- Commit message: `ui(light): Status console, state grid, effect tiles, and band only on light pages`.
- Done when: the commands pass, the light bundle is at most 98,304 B, the harness light checks pass, and `git status --short`
  is empty.

### Phase E: design system, review, and completion

#### Step 33. Update `.interface-design/system.md` to match the code.

Change these parts; state the facts below and remove the replaced text.

- **Platform and devices, Breakpoints:** 640 px for wider grids and 900 px for header tabs; remove the 560 px lifecycle and the
  592 px chip row breakpoints.
- **Products:** a light product draws its device in the Status console and in the sticky Beacon band of Lights, Customize
  printer lights, and Setup. Keep the glow and brightness rules.
- **Typography:** one 48 px readout per page: Status print progress, Power W, the dial chamber °C (44 px inside the dial). The
  countdown digits are 40 px weight 600 with `tabular-nums`.
- **Motion:** add the exceptions: the flowing wire (1.2 s linear loop) and the armed stop bar (3 s linear). Reduced motion turns
  both off.
- **Focus:** remove the `--chips-h` paragraph. Add: on power and heater pages the top scroll padding uses the measured sticky
  header height `--top-h`.
- **App shell, Header:** the header stop (Emergency off arm-then-act, Turn off one press, disabled rules from Decisions 1 and 2);
  the sticky header of power and heater pages; the theme button hides below 900 px there; the power brand mark is the plain icon
  and dot; the heater dot mirrors the active mode key light; remove the power button, tooltip, and toast text.
- **App shell, Beacon:** the band shows on Lights, Customize printer lights, and Setup only. The Now showing and preview
  announcements sit outside the band. Other light pages show the offline notice.
- **Component patterns:** replace "Lifecycle diagram" and "State chip row" with "State grid"; replace the Power page and Heater
  page bullets with the new orders and parts; generalize "Instrument console" to all three families (light: device drawing with
  ruler or arc; power: energy flow; heater: thermostat dial); replace "Status hero" with the console version. Add: "Header stop",
  "Status row", "Live and last-known values" (`data-stale`), "Countdown", "Energy flow map", "Protection scale", "Thermostat
  dial", "Auto rule scale", "Effect tiles". Update the segmented control users list (add the countdown presets and the heater
  mode control; remove "the heater device keys" from the list of own patterns).
- Done when: `rg -n -i "chip row|lifecycle diagram|560px|592px|faceplate|panel housing with the mode" .interface-design/system.md`
  returns nothing.

#### Step 34. Run the complete verification.

- Run every command and harness check of the Verification section.
- Done when: every check passes and the three sizes are recorded.

#### Step 35. Independent review and simplification pass.

- Start one reviewer with the brief `/home/dev/.pi/agent/instructions/roles/reviewer.md` and the model from
  `/home/dev/.pi/agent/instructions/role-models.json`, per `/home/dev/.pi/agent/instructions/orchestration.md`. Give it the final
  diff (`git diff <Phase A base>..HEAD`), this plan, and the review criteria: correctness, reachable accessibility and safety
  risks of the two header stops, the copy rules, the tests rules (each changed test fails against broken code, expected values
  are literals, no wording asserts), and a simplification audit (every changed file, branch, class, and key traces to a step).
- If the configured reviewer model and its fallback are both unavailable, stop and ask the user which model to use. Do not
  substitute a model without that answer.
- Fix each evidence-backed finding. Re-run the affected checks. Re-review after a material change.
- Done when: the reviewer returns pass.

#### Step 36. Final commit.

- Commit the documentation and review fixes: `docs: design system for the task-first UI` (or two commits when the fixes are
  code).
- Done when: `git status --short` is empty and `git log --oneline -6` shows the phase commits.

## Verification

### Unit tests, types, and bundle sizes

```bash
cd ui && bun install --frozen-lockfile && bun test src/lib && bunx tsc --noEmit && bun run build
```

Expected: all tests pass; `tsc` reports nothing; the build prints `light/index.html.gz`, `power/index.html.gz`, and
`heater/index.html.gz` each under 98,304 B gzip. These checks prove the pure helpers, the copy gates, and the size gate. They do
not prove layout or interaction.

### Browser harness (temporary, outside the repository)

Create `/tmp/pd-ui-check/` with `bun init -y` and `bun add playwright-core`. Write `check.ts` that launches Chromium with
`executablePath: '/usr/bin/chromium'`. For each scenario it starts `python3 ui/devserver.py <flags>` from the repository root,
waits until `http://127.0.0.1:8080/api/info` answers, runs its checks, and stops the server. Synchronize on DOM conditions
(`page.waitForFunction` with a timeout), not on sleeps. Select by id, role, and attribute, not by product text. Delete
`/tmp/pd-ui-check/` after the run.

| Scenario flags | Checks |
|---|---|
| `--product pwr` | At 390×844 on `#power`: scroll to the bottom; `.estop` is inside the top 80 px of the viewport. Press `#pwRelay` (the mock starts with the relay off): wait until it has `aria-checked=true` and `.wire[data-w=flow]` exists (mock load 118 W). Press `.estop` once: it has `data-armed`. Wait (timeout 4 s) until `data-armed` is gone. Press once, then press Tab: `data-armed` is gone. Press twice: wait until `.estop[aria-disabled=true]` exists and `#pwRelay` has `aria-checked=false`. Click the Protection status row: the URL hash is `#device`, `details:has(#grpPProt)` is open, and `#grpPProt` has focus. |
| `--product pwr --pwr-scenario tripped` | `.estop[aria-disabled=true]`; the trip note shows; no `.wire[data-w=flow]`. |
| `--product pwr --pwr-scenario touch-lost` | The Panda Touch status row has a `.dot.bad`. |
| `--product pwr` | On `#power`, press the 15 min preset: wait until it has `aria-pressed=true`. Press Start: wait until the Pause button shows and `.cdbox` has no `data-dim`. |
| `--product breath` | `.estop` is enabled. Press it once: wait until `.estop[aria-disabled=true]`. Press the Auto segment: wait until it has `aria-pressed=true` and `.estop` is enabled. The dial `.dk` knob exists. |
| `--product breath --breath-scenario fault-sensor_open` | `.estop` is enabled; the fault note shows once; `.hline` has no button; the dial readout text is `--`. |
| `--product breath --breath-scenario dry-running` | `.drf` exists; the Dry preset buttons are disabled. |
| `--product status --phase printing` | `.lstage .ruler` exists; `.beacon` is hidden on `#status`, `#ha`, and `#device`, and shown on `#lights` and `#plights`; no `.life` element; the theme and printer status rows exist. On `#plights` at 390 px: `.chips` holds 7 `.chip` buttons and its `scrollWidth` equals its `clientWidth`; `.fxgrid input[type=radio]` count is 10. |
| `--product status --link offline` | The Status hero has `data-stale`; no `.tbar` is visible. |
| `--product jetpack --phase printing` | `.ringbig .parc` exists; `.logohouse` exists; on `#plights` the `.fxgrid` radio count is 13. |
| Every scenario above | At 320×640, for each tab of the family: `document.documentElement.scrollWidth <= 320`. |

Take screenshots of each scenario on its home page at 390×844 and 1280×900, in light and dark (`page.emulateMedia({ colorScheme })`),
and inspect them for clipping, overlap, contrast on the dark stages, and the hidden theme button below 900 px on power and heater.
These checks prove layout, the stop interactions, and deep links against the mock. They do not prove behavior on a device,
screen reader output, or forced-colors rendering.
