// SPDX-FileCopyrightText: 2026 Jonathan Bradshaw
// SPDX-License-Identifier: GPL-3.0-or-later
/* The Customize Printer lights page, reached from the Lights page: the light of each printer state with previews, and the printer
 * timers. Every edit saves at once like the Lights page, and Undo changes saves back the lights and timers that the page showed when
 * it opened. With Between prints Music, the Idle item reads Music mode and has no editor.
 * A panel under 592px picks the state with a sticky row of state chips that holds Undo changes; a wider panel shows the lifecycle
 * diagram as the picker, and Undo changes sits in the page bar. */
import type { JSX } from 'preact';
import { signal } from '@preact/signals';
import { useEffect, useRef, useState } from 'preact/hooks';
import { STATES, TEMP_FXS, type LightSettings, type LightState, type Profile } from '../api/types';
import { cmd } from '../api/http';
import { t, type Key } from '../i18n';
import { chevronLeft, hourglass, info, loaderCircle, play, timer, undo2 } from '../icons';
import { autoState, useAutoLight } from '../lib/autoLight';
import { cfg, prefs, screen, st, trackHeight } from '../store';
import { Icon } from '../parts/Icon';
import { LightPreview } from '../parts/LedStrip';
import { Lifecycle, nodeFrame, nodeProfile, StateChips } from '../parts/Lifecycle';
import { ProfileFields, usesSpeed } from '../parts/ProfileFields';
import { toast } from '../parts/Toast';

/* The part of the light settings that this page edits, which Undo changes saves back. */
type Edited = Pick<LightSettings, 'states' | 'standby_min' | 'finish_hold_min'>;
/* Standby choices in minutes. 0 is off. */
const STANDBY = [0, 5, 15, 30, 60, 120, 240];
/* Finished-hold choices in minutes. */
const HOLDS = [0, 5, 15, 30, 60, 120, 240];
/* The printer states whose editor shows the follow-the-fan switch. */
const FAN_STATES: readonly LightState[] = ['preparing', 'heating', 'printing', 'paused'];
/* The state descriptions, by state. A state whose name is enough has none. */
const ST_DESC: Partial<Record<LightState, Key>> = { idle: 'sth_idle', preparing: 'sth_preparing', heating: 'sth_heating', finished: 'sth_finished' };
/* Profile fields that a slider or a color picker changes, which save after the debounce, as on the Lights page. */
const SLOW_KEYS: readonly (keyof Profile)[] = ['color', 'brightness', 'speed', 'rest'];
/* The narrowest state panel that shows the lifecycle diagram as the picker. Its .life block is 32px narrower, so the diagram then
 * shows its 560px row layout (style.css) and never the tall vertical spine. */
const WIDE_PANEL = 592;

/* The state that the editor shows, as stored in the browser. */
const storedSel = prefs.get<LightState>('sel', 'printing');
/* The state that the editor shows: the stored one, or Printing when it is not a state. */
const sel = signal<LightState>(STATES.includes(storedSel) ? storedSel : 'printing');

/* Picks the state whose editor shows, for a link from another page to this one. The page opens at its top, where the picked chip
 * or node and the start of its editor show. */
export function pickState(k: LightState): void {
  sel.value = k;
  prefs.set('sel', k);
}

/* Scrolls the chip row sideways just enough that the picked chip shows whole, clear of the 16px row padding. It sets scrollLeft
 * itself, so the page does not scroll vertically. */
function showPickedChip(): void {
  /* row: the chip scroller; chip: the picked chip. */
  const row = document.getElementById('lifeChips');
  const chip = row?.querySelector<HTMLElement>('[aria-pressed="true"]');
  if (!row || !chip) return;
  /* r, c: the scroller and chip boxes. */
  const r = row.getBoundingClientRect(), c = chip.getBoundingClientRect();
  /* A hidden page has an empty scroller box, which gives no position to fix. */
  if (!r.width) return;
  if (c.left < r.left + 16) row.scrollLeft -= r.left + 16 - c.left;
  else if (c.right > r.right - 16) row.scrollLeft += c.right - (r.right - 16);
}

/* Returns the edited part of light settings as a new object, copied through JSON. Its top-level keys have a fixed order, and the
 * state profiles keep the order of the settings document, so two results compare as JSON text. */
function pick(l: Edited): Edited {
  return JSON.parse(JSON.stringify({ states: l.states, standby_min: l.standby_min, finish_hold_min: l.finish_hold_min })) as Edited;
}

/* Returns the option elements of a minutes select, with the current value added when it is not a choice. */
function minuteOptions(values: number[], cur: number, zeroKey: 'never' | 'hold_0', prefix: 'after' | 'for'): JSX.Element[] {
  /* vs: the choices plus the current value. */
  const vs = values.includes(cur) ? values : [...values, cur].sort((a, b) => a - b);
  return vs.map(v => {
    /* d: the duration words, in hours for whole hours. */
    const d = v >= 60 && v % 60 === 0 ? t(v === 60 ? 'hour1' : 'hours', v / 60) : t('min', v);
    return <option key={v} value={v}>{v === 0 ? t(zeroKey) : t(prefix, d)}</option>;
  });
}

/* The Customize Printer lights page. */
export function PrinterLights(): JSX.Element | null {
  /* v: the light settings with the user's edits in flight; set: saves one change; saveNow: ends a waiting debounce;
   * hold: pins edited controls during a drag. */
  const { v, set, now: saveNow, hold } = useAutoLight();
  /* pvBusy: true while Preview on device runs. */
  const [pvBusy, setPvBusy] = useState(false);
  /* snap: the edited settings that the page showed when it opened, which Undo changes saves back; null while the page is hidden. */
  const [snap, setSnap] = useState<Edited | null>(null);
  /* narrow: the state panel is under WIDE_PANEL, so the chip row replaces the diagram. The panel fills the content box of <main>,
   * which stays shown while this page hides, so the first guess is the window width less the 16px side padding of <main>. */
  const [narrow, setNarrow] = useState(innerWidth - 32 < WIDE_PANEL);
  /* chipRow: the sticky chip row, whose height style.css adds to the top scroll padding. */
  const chipRow = useRef<HTMLDivElement>(null);
  /* shown: true while the page shows; saving: true while an at-once save runs, from this page or from the Lights page. */
  const shown = screen.value === 'plights';
  const saving = autoState.value === 'saving';
  /* Takes the snapshot each time the page opens, once the settings are known and no save runs, so a theme pick that still saves
   * when the page opens counts as part of the opening lights. Hiding the page drops it, so the next opening takes a new one. */
  useEffect(() => {
    if (!shown) setSnap(null);
    else if (!snap && v && !saving) setSnap(pick(v));
  }, [shown, !!v, saving]);
  /* Follows the content width of <main>. Without ResizeObserver the first guess stays. */
  useEffect(() => {
    /* main: the page column, which the state panel fills. */
    const main = document.getElementById('main');
    if (!main || typeof ResizeObserver === 'undefined') return undefined;
    /* ro: reports each width change of the content box. */
    const ro = new ResizeObserver(([e]) => setNarrow(e.contentRect.width < WIDE_PANEL));
    ro.observe(main);
    return () => ro.disconnect();
  }, []);
  /* Publishes the chip row height as --chips-h while the row shows, so a focus move into the editor clears the row (style.css). */
  useEffect(() => (narrow && chipRow.current ? trackHeight(chipRow.current, '--chips-h') : undefined), [narrow, !!v]);
  /* Keeps the picked chip in view in its row: when the page shows, when the pick changes, and when the row appears. */
  useEffect(() => {
    if (shown && narrow) showPickedChip();
  }, [shown, narrow, sel.value, !!v]);
  /* Keeps the picked chip in view when the scroller changes width: Undo changes takes 48px of the row when it shows, and a phone
   * can turn. Without ResizeObserver the chip can stay cut at the row end until the next pick. */
  useEffect(() => {
    /* scroller: the chip scroller. */
    const scroller = narrow ? document.getElementById('lifeChips') : null;
    if (!scroller || typeof ResizeObserver === 'undefined') return undefined;
    /* ro: reports each width change of the scroller. */
    const ro = new ResizeObserver(showPickedChip);
    ro.observe(scroller);
    return () => ro.disconnect();
  }, [narrow, !!v]);
  /* c, s: the settings and state documents. */
  const c = cfg.value, s = st.value;
  if (!c || !v) return null;
  /* changed: the shown lights or timers differ from the opening ones, so Undo changes shows. Both sides come from pick. */
  const changed = !!snap && JSON.stringify(snap) !== JSON.stringify(pick(v));
  /* undoAll: saves the opening lights and timers back at once. The button then hides, so the focus moves first: in the chip row to
   * the picked chip beside it, in the page bar to the page heading under it. */
  const undoAll = (): void => {
    if (!snap) return;
    set(pick(snap));
    /* to: the picked chip in the chip row, or the page heading. */
    const to = narrow ? document.querySelector<HTMLElement>('#lifeChips [aria-pressed="true"]') : document.getElementById('h-plights');
    to?.focus({ preventScroll: true });
  };
  /* choose: shows the editor of a state; it saves nothing. With the chip row stuck under the Beacon, the top of the new editor can
   * sit above the row, so after the next paint the page moves up at once just enough that the editor starts under the row. */
  const choose = (k: LightState): void => {
    sel.value = k;
    prefs.set('sel', k);
    if (!narrow) return;
    requestAnimationFrame(() => {
      /* row, panel: the chip row and the editor panel under it; gap: the space between them less the 12px row margin, below 0 while
       * the top of the editor sits under the row. */
      const row = chipRow.current, panel = document.getElementById('statesPanel');
      if (!row || !panel) return;
      const gap = panel.getBoundingClientRect().top - row.getBoundingClientRect().bottom - 12;
      if (gap < 0) scrollBy({ top: gap, behavior: 'instant' });
    });
  };
  /* undoBtn: Undo changes, while the lights or timers differ from the opening ones. It renders in one place only: the chip row on a
   * narrow panel, the page bar otherwise. Its name stays Undo changes when it shows a short word or only its icon. */
  const undoBtn = changed
    ? (
      <button type="button" class="btn" id="plUndo" aria-label={t('undo_changes')} title={t('undo_changes')} onClick={undoAll}>
        <Icon i={undo2} /><span class="txt-long">{t('undo_changes')}</span><span class="txt-short">{t('undo')}</span>
      </button>
    )
    : null;
  /* now: the state the bar follows now, with fresh printer data. The tab exists only with a printer source, so the bar shows printer status. */
  const now: LightState | '' = s && s.printer.link === 'live' ? s.light.state : '';
  /* id: the state that the editor shows; p: its shown profile; tempFx: it draws a temperature bar, which ignores fill. */
  const id = sel.value;
  const p = v.states[id];
  const tempFx = TEMP_FXS.includes(p.effect);
  /* putState: saves the changed fields of the shown profile, after the debounce when only sliders or colors changed. */
  const putState = (np: Profile): void => {
    /* keys: the changed fields. */
    const keys = (Object.keys(np) as (keyof Profile)[]).filter(k => np[k] !== p[k]);
    if (!keys.length) return;
    set({ states: { [id]: Object.fromEntries(keys.map(k => [k, np[k]])) } }, keys.every(k => SLOW_KEYS.includes(k)));
  };
  /* fanOk: the Bambu source reports the part-cooling fan; fanEd: this state's editor offers the fan speed. */
  const fanOk = c.source === 'bambu';
  const fanEd = FAN_STATES.includes(id);
  /* im: true when Between prints is Music, so music replaces the Idle light and the Idle item has no editor. */
  const im = !!v.idle_music;
  /* edPreview: the preview at the top of the editor, under its heading. It draws the shown profile of the picked state on the product
   * form, a ring of the product LED count or a 20-LED strip, with the inputs of its lifecycle node: the live fan speed for the effect
   * speed, the live temperatures, and the progress fill of Printing. For the Idle item in Music mode it draws the music color pulse of
   * that node. It follows every edit at once, also during a slider debounce, because each edit renders a new frame function. */
  const edPreview = <LightPreview class="ringmini edstrip" frame={nodeFrame(id, nodeProfile(id, v.states, im ? v.music : undefined))} />;
  /* editor: the editor of the picked state, under the chip row or under the diagram. With Between prints Music the Idle item is
   * Music mode: one line and a link to Lights replace the Idle editor. */
  /* desc: the description key of the picked state, or undefined when its name is enough. */
  const desc = ST_DESC[id];
  const editor = im && id === 'idle'
    ? (
      <div class="editor" id="editor">
        <div class="edhead"><h3 id="edTitle">{t('life_music')}</h3></div>
        {edPreview}
        <p class="hint strong" id="idleMusicNote">{t('pl_idle_music')} <a href="#lights">{t('pl_idle_music_go')}</a></p>
      </div>
    )
    : (
      <div class="editor" id="editor">
        <div class="edhead">
          <h3 id="edTitle">{t(`st_${id}`)}</h3>
          {desc ? <p class="hint">{t(desc)}</p> : null}
        </div>
        {edPreview}
        {/* A color drag saves 500 ms after its last move. The change event of a color input, which bubbles here, commits the
          * pick when the picker closes, so the pick saves at once. */}
        <div class="form2" onChange={e => { if (e.target instanceof HTMLInputElement && e.target.type === 'color') saveNow(); }}>
          <ProfileFields p={p} label={t(`st_${id}`)} onChange={putState} minSpeed={fanEd && fanOk && p.speed_fan}>
            {/* Only the Bambu source reports the fan. Other sources show why instead of a switch that does nothing. The key gives each state its own switch, so changing states does not animate it.
              * An effect without speed (Static) hides the speed field, so it hides this row too. */}
            {fanEd && usesSpeed(p.effect)
              ? (
                <div class="full inrow" key={`fan-${id}`}>
                  <div class="grow"><b id="fanL">{t('speed_fan')}</b><small class="hint" id="fanH">{t(fanOk ? 'speed_fan_hint' : 'speed_fan_h_off')}</small></div>
                  {fanOk
                    ? (
                      <input
                        type="checkbox"
                        role="switch"
                        data-k="speed_fan"
                        aria-labelledby="fanL"
                        aria-describedby="fanH"
                        checked={p.speed_fan}
                        onChange={e => putState({ ...p, speed_fan: e.currentTarget.checked })}
                      />
                    )
                    : null}
                </div>
              )
              : null}
            {id === 'printing' && !tempFx
              ? (
                <>
                  <div class="full inrow">
                    <div class="grow"><b id="fillL">{t('fill')}</b><small class="hint">{t('fill_hint')}</small></div>
                    <input type="checkbox" role="switch" data-k="fill" aria-labelledby="fillL" checked={p.fill} onChange={e => putState({ ...p, fill: e.currentTarget.checked })} />
                  </div>
                  {/* The color of the part not done yet only matters while the fill is on. */}
                  {p.fill
                    ? (
                      <label>
                        <span class="lbl">{t('rest')}</span>
                        <span class="color"><input type="color" data-k="rest" value={p.rest} aria-label={t('rest')} onInput={e => putState({ ...p, rest: e.currentTarget.value })} /></span>
                      </label>
                    )
                    : null}
                </>
              )
              : null}
          </ProfileFields>
          <div class="full inrow wrap">
            {/* Every edit is saved, so the device preview shows the saved light of this state. A debounced edit that lands during
              * the preview shows at once, because the device draws the preview from its current settings. */}
            <button
              type="button"
              class="btn sm"
              data-preview
              aria-describedby="pvH"
              disabled={pvBusy}
              onClick={async () => {
                setPvBusy(true);
                try {
                  await cmd('preview', { state: id, seconds: 15 });
                } catch (err) {
                  toast((err as Error).message);
                }
                setPvBusy(false);
              }}
            >
              <Icon i={pvBusy ? loaderCircle : play} spin={pvBusy} /><span>{t('preview')}</span>
            </button>
            {/* The hint names what the device shows and for how long. */}
            <span class="hint" id="pvH">{t('preview_hint_saved')}</span>
          </div>
        </div>
      </div>
    );
  return (
    <section class="screen" data-screen="plights" aria-labelledby="h-plights" hidden={!shown} onPointerDown={hold}>
      {/* The page bar keeps its 44px height when Undo changes shows or hides, so the page does not move under an edit (style.css).
        * Below 380px the button shows the short word Undo, so it and the back link keep one line. On a narrow panel Undo changes sits
        * in the chip row instead, next to the editor. */}
      <div class="pagebar">
        <a class="backlink" href="#lights" id="plBack"><Icon i={chevronLeft} /><span>{t('back_lights')}</span></a>
        {narrow ? null : undoBtn}
      </div>
      <h1 id="h-plights" tabIndex={-1}>{t('pl_customize')}</h1>
      {/* The note shows only while Between prints is Music. */}
      {im
        ? (
          <div class="note info" id="plNote">
            <Icon i={info} />
            <p>{t('pl_note_music')}</p>
          </div>
        )
        : null}
      <div class="group" id="statesGroup">
        <h2>{t('each_state')}</h2>
        {/* A narrow panel: the chip row sticks under the Beacon while the editor under it scrolls, and its trailing end holds Undo
          * changes. A wide panel: the lifecycle diagram picks the state, and the editor follows it in the same panel. */}
        {narrow
          ? (
            <>
              <div class="chiprow" ref={chipRow}>
                <StateChips prof={v.states} music={im ? v.music : undefined} now={now} sel={id} onPick={choose} />
                {undoBtn}
              </div>
              <div class="panel" id="statesPanel">{editor}</div>
            </>
          )
          : (
            <div class="panel" id="statesPanel">
              <div class="lifewrap">
                <div class="life" id="lifeL" role="group" aria-label={t('life_pick')}>
                  <Lifecycle prof={v.states} music={im ? v.music : undefined} now={now} pick sel={id} onPick={choose} pct={-1} />
                </div>
              </div>
              <p class="hint lifenote">{t('life_note_l')}</p>
              {editor}
            </div>
          )}
      </div>
      <div class="group" id="timersGroup">
        <h2>{t('timers')}</h2>
        {/* Both Timers selects take the tsel class, so they have one width and align on a phone. Each pick saves at once. */}
        <div class="panel">
          <div class="row">
            <Icon i={hourglass} />
            <div class="grow"><b id="holdL">{t('hold')}</b><small>{t('hold_hint')}</small></div>
            <select id="hold" class="tsel" aria-labelledby="holdL" value={v.finish_hold_min} onChange={e => set({ finish_hold_min: +e.currentTarget.value })}>
              {minuteOptions(HOLDS, v.finish_hold_min, 'hold_0', 'for')}
            </select>
          </div>
          <div class="row">
            <Icon i={timer} />
            <div class="grow"><b id="standbyL">{t('standby')}</b><small>{t('standby_hint')}</small></div>
            <select id="standby" class="tsel" aria-labelledby="standbyL" value={v.standby_min} onChange={e => set({ standby_min: +e.currentTarget.value })}>
              {minuteOptions(STANDBY, v.standby_min, 'never', 'after')}
            </select>
          </div>
        </div>
      </div>
    </section>
  );
}
