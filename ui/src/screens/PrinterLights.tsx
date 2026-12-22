// SPDX-FileCopyrightText: 2026 Jonathan Bradshaw
// SPDX-License-Identifier: GPL-3.0-or-later
/* The Customize Printer lights page, reached from the Lights page: the light of each printer state with previews, and the printer
 * timers. Every edit saves at once like the Lights page, and Undo changes, in the page bar, saves back the lights and timers that the
 * page showed when it opened. With Between prints Music, the Idle item reads Music mode and has no editor.
 * A wrapping grid of the seven states picks the editor at every width, so every state stays in view without a sideways scroll. */
import type { ComponentChildren, JSX } from 'preact';
import { signal } from '@preact/signals';
import { useEffect, useRef, useState } from 'preact/hooks';
import { isThemeFx, STATES, TEMP_FXS, type LightSettings, type LightState, type Profile } from '../api/types';
import { cmd } from '../api/http';
import { t, type Key } from '../i18n';
import { chevronLeft, hourglass, info, loaderCircle, play, timer, undo2 } from '../icons';
import { autoState, useAutoLight } from '../lib/autoLight';
import { cfg, prefs, st } from '../store';
import { Icon } from '../parts/Icon';
import { LightPreview } from '../parts/LedStrip';
import { nodeFrame, nodeProfile, StateChips } from '../parts/Lifecycle';
import { ProfileFields, usesSpeed } from '../parts/ProfileFields';
import { toast } from '../parts/Toast';

/* The part of the light settings that this page edits, which Undo changes saves back. */
type Edited = Pick<LightSettings, 'states' | 'standby_min' | 'finish_hold_min' | 'finish_until_next'>;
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

/* The state that the editor shows, as stored in the browser. */
const storedSel = prefs.get<LightState>('sel', 'printing');
/* The state that the editor shows: the stored one, or Printing when it is not a state. */
const sel = signal<LightState>(STATES.includes(storedSel) ? storedSel : 'printing');

/* Picks the state whose editor shows, from the state grid, and stores it for the next visit. It saves nothing. */
function pickState(k: LightState): void {
  sel.value = k;
  prefs.set('sel', k);
}

/* Returns the edited part of light settings as a new object, copied through JSON. Its top-level keys have a fixed order, and the
 * state profiles keep the order of the settings document, so two results compare as JSON text. */
function pick(l: Edited): Edited {
  return JSON.parse(JSON.stringify({ states: l.states, standby_min: l.standby_min, finish_hold_min: l.finish_hold_min, finish_until_next: l.finish_until_next })) as Edited;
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

/* The smallest height in px that the sticky bands must leave for the controls under them. */
const MIN_FREE = 200;

/* The sticky row at the top of the editor: the drawn sample with the name of the edited state, and the Preview on device button, so
 * both stay in view while the fields under them change. It sticks under the Beacon band and publishes its height as --ed-h for the
 * scroll padding. On a screen where the bands would leave less than 200px, it scrolls with the page instead. */
function EdBar({ children }: { children: ComponentChildren }): JSX.Element {
  /* ref: the row element; stick: the row sticks. */
  const ref = useRef<HTMLDivElement>(null);
  const [stick, setStick] = useState(true);
  useEffect(() => {
    /* el: the row; root: the page root style, which holds --ed-h. */
    const el = ref.current, root = document.documentElement.style;
    if (!el || typeof ResizeObserver === 'undefined') return;
    /* bands: the other fixed bands: the Beacon at the top and, on a phone, the tab bar at the bottom. */
    const bands = [...document.querySelectorAll<HTMLElement>('.beacon,.tabs')];
    /* fit: measures the bands again, for a changed band, row, or window. A tab bar inside the wide header does not cover the page. */
    const fit = (): void => {
      const h = el.offsetHeight;
      const taken = bands.reduce((sum, b) => sum + (b.isConnected && ['fixed', 'sticky'].includes(getComputedStyle(b).position) ? b.offsetHeight : 0), 0);
      const on = innerHeight - taken - h >= MIN_FREE;
      setStick(on);
      root.setProperty('--ed-h', on ? `${h}px` : '0px');
    };
    /* ro: reports each change of the row and the bands. */
    const ro = new ResizeObserver(fit);
    [el, ...bands].forEach(b => ro.observe(b));
    addEventListener('resize', fit);
    return () => {
      ro.disconnect();
      removeEventListener('resize', fit);
      root.removeProperty('--ed-h');
    };
  }, []);
  return <div class="edbar" ref={ref} data-stick={stick ? '' : undefined}>{children}</div>;
}

/* The Customize Printer lights page. */
export function PrinterLights(): JSX.Element | null {
  /* v: the light settings with the user's edits in flight; set: saves one change; saveNow: ends a waiting debounce;
   * hold: pins edited controls during a drag. */
  const { v, set, now: saveNow, hold } = useAutoLight();
  /* pvBusy: true while Preview on device runs. */
  const [pvBusy, setPvBusy] = useState(false);
  /* snap: the edited settings that the page showed when it opened, which Undo changes saves back; null until it is taken. */
  const [snap, setSnap] = useState<Edited | null>(null);
  /* saving: true while an at-once save runs, from this page or from the Lights page. */
  const saving = autoState.value === 'saving';
  /* Takes the snapshot once after the page mounts, when the settings are known and no save runs, so a theme pick that still saves
   * when the page opens counts as part of the opening lights. The page mounts each time it opens, so each opening takes a new one. */
  useEffect(() => {
    if (!snap && v && !saving) setSnap(pick(v));
  }, [!!v, saving]);
  /* c, s: the settings and state documents. */
  const c = cfg.value, s = st.value;
  if (!c || !v) return null;
  /* changed: the shown lights or timers differ from the opening ones, so Undo changes shows. Both sides come from pick. */
  const changed = !!snap && JSON.stringify(snap) !== JSON.stringify(pick(v));
  /* undoAll: saves the opening lights and timers back at once. The button then hides, so the focus moves first to the page heading
   * under the page bar. */
  const undoAll = (): void => {
    if (!snap) return;
    set(pick(snap));
    document.getElementById('h-plights')?.focus({ preventScroll: true });
  };
  /* undoBtn: Undo changes in the page bar, while the lights or timers differ from the opening ones. Its name stays Undo changes when
   * it shows the short word. */
  const undoBtn = changed
    ? (
      <button type="button" class="btn" id="plUndo" aria-label={t('undo_changes')} title={t('undo_changes')} onClick={undoAll}>
        <Icon i={undo2} /><span class="txt-long">{t('undo_changes')}</span><span class="txt-short">{t('undo')}</span>
      </button>
    )
    : null;
  /* now: the state the bar follows now, with fresh printer data. The tab exists only with a printer source, so the bar shows printer status. */
  const now: LightState | '' = s && s.printer.link === 'live' ? s.light.state : '';
  /* id: the state that the editor shows; p: its shown profile; tempFx: it draws heater readings, which ignore fill;
   * themeFx: it is a theme effect, which also keeps the progress on a pause and has its own color for the unfilled part. */
  const id = sel.value;
  const p = v.states[id];
  const tempFx = TEMP_FXS.includes(p.effect);
  const themeFx = isThemeFx(p.effect);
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
   * that node. It follows every edit at once, also during a slider debounce, because each edit renders a new frame function. The key
   * restarts it for another state or effect, so the one-shot part of a Finished theme light plays again. */
  const edPreview = <LightPreview key={`${id}-${p.effect}`} class="ringmini edstrip" frame={nodeFrame(id, nodeProfile(id, v.states, im ? v.music : undefined))} />;
  /* editor: the editor of the picked state, under the state grid. With Between prints Music the Idle item is Music mode: one line
   * and a link to Lights replace the Idle editor. */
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
        <EdBar>
          <div class="edsample"><small>{t('ed_sample', t(`st_${id}`))}</small>{edPreview}</div>
          {/* Every edit is saved, so the device preview shows the saved light of this state. A debounced edit that lands during
            * the preview shows at once, because the device draws the preview from its current settings. */}
          <button
            type="button"
            class="btn"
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
        </EdBar>
        {/* The hint names what the device shows and for how long. */}
        <p class="hint pvhint" id="pvH">{t('preview_hint_saved')}</p>
        {/* A color drag saves 500 ms after its last move. The change event of a color input, which bubbles here, commits the
          * pick when the picker closes, so the pick saves at once. */}
        <div class="form2" onChange={e => { if (e.target instanceof HTMLInputElement && e.target.type === 'color') saveNow(); }}>
          <ProfileFields p={p} onChange={putState} minSpeed={fanEd && fanOk && p.speed_fan}>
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
            {(id === 'printing' || (id === 'paused' && themeFx)) && !tempFx
              ? (
                <>
                  <div class="full inrow">
                    <div class="grow"><b id="fillL">{t('fill')}</b><small class="hint">{t('fill_hint')}</small></div>
                    <input type="checkbox" role="switch" data-k="fill" aria-labelledby="fillL" checked={p.fill} onChange={e => putState({ ...p, fill: e.currentTarget.checked })} />
                  </div>
                  {/* The color of the part not done yet only matters while the fill is on and the effect uses it. */}
                  {p.fill && !themeFx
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
        </div>
      </div>
    );
  return (
    <section class="screen" data-screen="plights" aria-labelledby="h-plights" onPointerDown={hold}>
      {/* The page bar keeps its 44px height when Undo changes shows or hides, so the page does not move under an edit (style.css).
        * Below 380px the button shows the short word Undo, so it and the back link keep one line. */}
      <div class="pagebar">
        <a class="backlink" href="#lights" id="plBack"><Icon i={chevronLeft} /><span>{t('back_lights')}</span></a>
        {undoBtn}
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
        {/* The state grid picks the state, and the editor follows it in the same panel. */}
        <div class="panel" id="statesPanel">
          <StateChips prof={v.states} music={im ? v.music : undefined} now={now} sel={id} onPick={pickState} />
          {editor}
        </div>
      </div>
      <div class="group" id="timersGroup">
        <h2>{t('timers')}</h2>
        {/* Both Timers selects take the tsel class, so they have one width and align on a phone. Each pick saves at once. */}
        <div class="panel">
          <div class="row">
            <Icon i={hourglass} />
            <div class="grow"><b id="holdL">{t('hold')}</b><small>{t('hold_hint')}</small></div>
            <select id="hold" class="tsel" aria-labelledby="holdL" value={v.finish_until_next ? 'next' : v.finish_hold_min} onChange={e => set(e.currentTarget.value === 'next' ? { finish_until_next: true } : { finish_until_next: false, finish_hold_min: +e.currentTarget.value })}>
              {minuteOptions(HOLDS, v.finish_hold_min, 'hold_0', 'for')}
              <option value="next">{t('hold_next')}</option>
            </select>
          </div>
          <div class="row">
            <Icon i={timer} />
            <div class="grow"><b id="standbyL">{t('standby')}</b><small>{t(v.finish_until_next && v.standby_min > 0 ? 'standby_next_h' : 'standby_hint')}</small></div>
            <select id="standby" class="tsel" aria-labelledby="standbyL" value={v.standby_min} onChange={e => set({ standby_min: +e.currentTarget.value })}>
              {minuteOptions(STANDBY, v.standby_min, 'never', 'after')}
            </select>
          </div>
        </div>
      </div>
    </section>
  );
}
