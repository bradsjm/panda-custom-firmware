/* The Customize Printer lights page, reached from the Lights page: the light of each printer state with previews, and the printer
 * timers. Every edit saves at once like the Lights page, and Undo changes saves back the lights and timers that the page showed when
 * it opened. With Between prints Music, the Idle item reads Music mode and has no editor. */
import type { JSX } from 'preact';
import { signal } from '@preact/signals';
import { useEffect, useState } from 'preact/hooks';
import { STATES, TEMP_FXS, type LightSettings, type LightState, type Profile } from '../api/types';
import { cmd } from '../api/http';
import { t } from '../i18n';
import { chevronLeft, chevronUp, hourglass, info, loaderCircle, play, timer, undo2 } from '../icons';
import { autoState, useAutoLight } from '../lib/autoLight';
import { cfg, prefs, screen, st } from '../store';
import { Icon } from '../parts/Icon';
import { LightPreview } from '../parts/LedStrip';
import { Lifecycle, nodeFrame, nodeProfile } from '../parts/Lifecycle';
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
/* Profile fields that a slider or a color picker changes, which save after the debounce, as on the Lights page. */
const SLOW_KEYS: readonly (keyof Profile)[] = ['color', 'brightness', 'speed', 'rest'];

/* The state that the editor shows, as stored in the browser. */
const storedSel = prefs.get<LightState>('sel', 'printing');
/* The state that the editor shows: the stored one, or Printing when it is not a state. */
const sel = signal<LightState>(STATES.includes(storedSel) ? storedSel : 'printing');
/* Media query for reduced motion. With it, the scroll to the editor is instant. */
const RM = matchMedia('(prefers-reduced-motion: reduce)');
/* True after pickState until the page shows, so the page then reveals the editor of the picked state. */
let revealOnShow = false;

/* While the picker shows its vertical spine, scrolls the editor of the picked state to the top of the view after the next paint,
 * then moves the focus to the editor heading, so the next Tab continues in the editor. The .life block fills the .lifewrap
 * content width, so a width under the 560px container query in style.css means the spine, and the editor then sits below the
 * tall picker and out of view. */
function revealEditor(): void {
  /* life: the lifecycle picker. */
  const life = document.getElementById('lifeL');
  if (!life || life.getBoundingClientRect().width >= 560) return;
  requestAnimationFrame(() => {
    document.getElementById('editor')?.scrollIntoView({ block: 'start', behavior: RM.matches ? 'instant' : 'smooth' });
    /* The heading sits at the top of the scrolled editor, so the focus move must not start a second scroll. */
    document.getElementById('edTitle')?.focus({ preventScroll: true });
  });
}

/* Scrolls the picker back to the picked node and focuses it. The Back to states button of the editor calls it. */
function backToStates(): void {
  /* node: the picked node of the lifecycle picker. */
  const node = document.querySelector<HTMLElement>('#lifeL button.node[aria-pressed="true"]');
  if (!node) return;
  node.scrollIntoView({ block: 'center', behavior: RM.matches ? 'instant' : 'smooth' });
  node.focus({ preventScroll: true });
}

/* Picks the state whose editor shows, for a link from another page to this one. The page reveals that editor when it shows. */
export function pickState(k: LightState): void {
  sel.value = k;
  prefs.set('sel', k);
  revealOnShow = true;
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
  /* shown: true while the page shows; saving: true while an at-once save runs, from this page or from the Lights page. */
  const shown = screen.value === 'plights';
  const saving = autoState.value === 'saving';
  /* Takes the snapshot each time the page opens, once the settings are known and no save runs, so a theme pick that still saves
   * when the page opens counts as part of the opening lights. Hiding the page drops it, so the next opening takes a new one. */
  useEffect(() => {
    if (!shown) setSnap(null);
    else if (!snap && v && !saving) setSnap(pick(v));
  }, [shown, !!v, saving]);
  /* Reveals the editor that pickState chose once the page shows. revealEditor waits for the next paint, after the page unhides. */
  useEffect(() => {
    if (!shown || !revealOnShow || !v) return;
    revealOnShow = false;
    revealEditor();
  }, [shown, !!v]);
  /* c, s: the settings and state documents. */
  const c = cfg.value, s = st.value;
  if (!c || !v) return null;
  /* changed: the shown lights or timers differ from the opening ones, so Undo changes shows. Both sides come from pick. */
  const changed = !!snap && JSON.stringify(snap) !== JSON.stringify(pick(v));
  /* undoAll: saves the opening lights and timers back at once. The button then hides, so the focus moves first to the page heading
   * under it, and the next Tab continues from the top of the page. */
  const undoAll = (): void => {
    if (!snap) return;
    set(pick(snap));
    document.getElementById('h-plights')?.focus({ preventScroll: true });
  };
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
  return (
    <section class="screen" data-screen="plights" aria-labelledby="h-plights" hidden={!shown} onPointerDown={hold}>
      {/* The page bar keeps its 44px height when Undo changes shows or hides, so the page does not move under an edit (style.css).
        * Below 380px the button shows the short word Undo, so it and the back link keep one line; its name stays Undo changes. */}
      <div class="pagebar">
        <a class="backlink" href="#lights" id="plBack"><Icon i={chevronLeft} /><span>{t('back_lights')}</span></a>
        {changed
          ? (
            <button type="button" class="btn" id="plUndo" aria-label={t('undo_changes')} onClick={undoAll}>
              <Icon i={undo2} /><span class="txt-long">{t('undo_changes')}</span><span class="txt-short">{t('undo')}</span>
            </button>
          )
          : null}
      </div>
      <h1 id="h-plights" tabIndex={-1}>{t('pl_customize')}</h1>
      <div class="note info" id="plNote">
        <Icon i={info} />
        <p>{t('pl_note')}</p>
      </div>
      <div class="group" id="statesGroup">
        <h2>{t('each_state')}</h2>
        {/* lifepanel: a size container, so Back to states shows only while the picker shows its vertical spine. */}
        <div class="panel lifepanel">
          <div class="lifewrap">
            <div class="life" id="lifeL" role="group" aria-label={t('life_pick')}>
              <Lifecycle prof={v.states} music={im ? v.music : undefined} now={now} pick sel={id} onPick={k => { sel.value = k; prefs.set('sel', k); revealEditor(); }} pct={-1} />
            </div>
          </div>
          <p class="hint lifenote">{t('life_note_l')}</p>
          {/* With Between prints Music the Idle item is Music mode: one line and a link to Lights replace the Idle editor.
            * Each editor starts with Back to states, which shows only with the vertical spine (style.css), and a heading that
            * revealEditor focuses. */}
          {im && id === 'idle'
            ? (
              <div class="editor" id="editor">
                <button type="button" class="backlink backstates" onClick={backToStates}><Icon i={chevronUp} /><span>{t('back_states')}</span></button>
                <div class="edhead"><h3 id="edTitle" tabIndex={-1}>{t('life_music')}</h3></div>
                {edPreview}
                <p class="hint strong" id="idleMusicNote">{t('pl_idle_music')} <a href="#lights">{t('pl_idle_music_go')}</a></p>
              </div>
            )
            : (
              <div class="editor" id="editor">
                <button type="button" class="backlink backstates" onClick={backToStates}><Icon i={chevronUp} /><span>{t('back_states')}</span></button>
                <div class="edhead">
                  <h3 id="edTitle" tabIndex={-1}>{t(`st_${id}`)}</h3>
                  <p class="hint">{t(`sth_${id}`)}</p>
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
                            : <span class="val" id="fanOff">{t('speed_fan_off')}</span>}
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
            )}
        </div>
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
