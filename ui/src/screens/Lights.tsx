/* The Lights page: power, brightness, mode, themes, the state editor, and bar settings. */
import type { JSX } from 'preact';
import { signal } from '@preact/signals';
import { useEffect, useRef, useState } from 'preact/hooks';
import { ORDERS, STATES, TEMP_FXS, type ColorOrder, type LightSettings, type LightState, type Profile } from '../api/types';
import { cmd, saveCfg } from '../api/http';
import { lang, t } from '../i18n';
import { effSpeed, fxFrame, liveTemp } from '../lib/fx';
import { THEMES, type ThemeId } from '../lib/themes';
import { cfg, manualMode, prefs, screen, st } from '../store';
import {
  arrowLeftRight, audioLines, blend, hash, hourglass, loaderCircle, play, power, save, slidersHorizontal, timer, undo2,
} from '../icons';
import { Icon } from '../parts/Icon';
import { LedStrip } from '../parts/LedStrip';
import { Lifecycle } from '../parts/Lifecycle';
import { PowerSwitch } from '../parts/PowerSwitch';
import { ProfileFields } from '../parts/ProfileFields';
import { toast } from '../parts/Toast';

/* Light settings that the Save button writes. Power, brightness, and mode save at once. */
const DKEYS = ['states', 'manual', 'reverse', 'standby_min', 'finish_hold_min', 'led_count', 'color_order', 'current_ma'] as const;
/* Standby choices in minutes. 0 is off. */
const STANDBY = [0, 5, 15, 30, 60, 120, 240];
/* Finished-hold choices in minutes. */
const HOLDS = [0, 5, 15, 30, 60, 120, 240];
/* The profile fields in the fixed order that themeOf compares them. */
const PROF_KEYS = ['effect', 'color', 'brightness', 'speed', 'speed_fan', 'fill', 'rest'] as const;
/* The printer states whose editor shows the follow-the-fan switch. */
const FAN_STATES: readonly LightState[] = ['preparing', 'printing', 'paused'];
/* The theme ids in card order. */
const THEME_IDS = Object.keys(THEMES) as ThemeId[];

/* The state that the editor shows, as stored in the browser. */
const storedSel = prefs.get<LightState>('sel', 'printing');
/* The state that the editor shows: the stored one, or Printing when it is not a state. */
const sel = signal<LightState>(STATES.includes(storedSel) ? storedSel : 'printing');
/* Unsaved copy of the light settings that the editors change. */
const draft = signal<LightSettings | null>(null);
/* The saved light settings that the draft started from. */
const base = signal<LightSettings | null>(null);
/* True when the user picked the Custom theme card, as stored in the browser. It shows the state editor without Advanced. */
const custom = signal(prefs.get('custom', false));

/* Selects or clears the Custom theme card and keeps the choice in the browser. It changes no light settings. */
function setCustom(v: boolean): void {
  custom.value = v;
  prefs.set('custom', v);
}

/* Deep copy through JSON, which also works in older web views. */
function clone<T>(o: T): T {
  return JSON.parse(JSON.stringify(o)) as T;
}

/* Returns the saved-by-Save part of a light settings object as JSON text. */
function pickJ(o: LightSettings): string {
  return JSON.stringify(DKEYS.map(k => o[k]));
}

/* Returns true when the draft has unsaved changes. */
function lDirty(): boolean {
  /* d: the draft; b: the saved settings it started from. */
  const d = draft.value;
  const b = base.value;
  return !!d && !!b && pickJ(d) !== pickJ(b);
}

/* Returns the theme id that matches the given states, or "" for custom states. */
function themeOf(states: Record<LightState, Profile>): ThemeId | '' {
  /* j: the states as JSON in a fixed field order. */
  const j = (s: Record<LightState, Profile>): string => JSON.stringify(STATES.map(id => PROF_KEYS.map(k => s[id][k])));
  return THEME_IDS.find(id => j(THEMES[id].states) === j(states)) ?? '';
}

/* Starts a fresh draft from the saved settings. */
function resetDraft(): void {
  /* c: the settings document. */
  const c = cfg.value;
  if (!c) return;
  base.value = clone(c.light);
  draft.value = clone(c.light);
}

/* Changes one draft field and keeps the rest. */
function patchDraft(patch: Partial<LightSettings>): void {
  /* d: the draft. */
  const d = draft.value;
  if (d) draft.value = { ...d, ...patch };
}

/* Stores a changed profile of one printer state in the draft. */
function putState(id: LightState, p: Profile): void {
  /* d: the draft. */
  const d = draft.value;
  if (d) patchDraft({ states: { ...d.states, [id]: p } });
}

/* Returns the label of a minutes choice. */
function minLabel(zeroKey: 'never' | 'hold_0', prefix: 'after' | 'for', v: number): string {
  /* d: the duration part, in hours when it is a whole number of hours. */
  const d = v >= 60 && v % 60 === 0 ? t(v === 60 ? 'hour1' : 'hours', v / 60) : t('min', v);
  return v === 0 ? t(zeroKey) : t(prefix, d);
}

/* Returns the option elements of a minutes select, with the current value added when it is not a choice. */
function minuteOptions(values: number[], cur: number, zeroKey: 'never' | 'hold_0', prefix: 'after' | 'for'): JSX.Element[] {
  /* vs: the choices plus the current value. */
  const vs = values.includes(cur) ? values : [...values, cur].sort((a, b) => a - b);
  return vs.map(v => <option key={v} value={v}>{minLabel(zeroKey, prefix, v)}</option>);
}

/* Changes the draft LED count by one step, clamped to 1 to 100. */
function stepLed(n: number): void {
  /* d: the draft. */
  const d = draft.value;
  if (d) patchDraft({ led_count: Math.max(1, Math.min(100, d.led_count + n)) });
}

/* Saves the draft light settings. */
async function saveLight(): Promise<void> {
  /* d: the draft to save. */
  const d = draft.value;
  if (!d) return;
  /* patch: the light fields that Save writes. */
  const patch: Partial<LightSettings> = {
    states: d.states, manual: d.manual, reverse: d.reverse, standby_min: d.standby_min,
    finish_hold_min: d.finish_hold_min, led_count: d.led_count, color_order: d.color_order, current_ma: d.current_ma,
  };
  await saveCfg({ light: patch });
}

/* Replaces the six draft states with a theme, clears the Custom card, saves at once, and tells the user. */
async function pickTheme(id: ThemeId): Promise<void> {
  /* d: the draft. */
  const d = draft.value;
  if (!d) return;
  setCustom(false);
  draft.value = { ...d, states: clone(THEMES[id].states) };
  try {
    await saveLight();
    toast(t('theme_on', t(`th_${id}`)));
  } catch (err) {
    toast((err as Error).message);
  }
}

/* Saves the printer/custom-color mode at once. */
async function setMode(mode: 'printer' | 'manual'): Promise<void> {
  try {
    await saveCfg({ light: { mode } });
  } catch (err) {
    toast((err as Error).message);
  }
}

/* The state picker on Lights uses one shared selection; the color order Test button runs the color test on the bar. */
export function Lights(): JSX.Element | null {
  /* bri: the brightness that the slider and its output show; saveBusy, pvBusy: the buttons that run. */
  const [bri, setBri] = useState(cfg.value?.light.brightness ?? 0);
  const [saveBusy, setSaveBusy] = useState(false);
  const [pvBusy, setPvBusy] = useState(false);
  /* briRef: the brightness input, which keeps its value while it has focus. */
  const briRef = useRef<HTMLInputElement>(null);
  useEffect(() => {
    /* c: the settings document; d: the draft; b: the saved settings it started from; dirty: true when they differ. */
    const c = cfg.value;
    const d = draft.peek();
    const b = base.peek();
    const dirty = !!d && !!b && pickJ(d) !== pickJ(b);
    if (!c) return;
    if (!d || !dirty || pickJ(d) === pickJ(c.light)) resetDraft();
  }, [cfg.value]);
  useEffect(() => {
    /* c: the settings document. */
    const c = cfg.value;
    if (c && document.activeElement !== briRef.current) setBri(c.light.brightness);
  }, [cfg.value, lang.value]);
  /* c: the settings document; d: the draft. */
  const c = cfg.value;
  const d = draft.value;
  if (!c || !d) return null;
  /* m: true when the bar shows the manual light; s: the state document. */
  const m = manualMode.value;
  const s = st.value;
  /* now: the state the bar follows now; id: the state that the editor shows; p: its draft profile. */
  const now: LightState | '' = s && s.printer.link === 'live' && !m ? s.light.state : '';
  const id = sel.value;
  const p = d.states[id];
  /* fan: the part-cooling fan percent that previews use, or null unless the printer link is live. */
  const fan = s?.printer.link === 'live' ? s.printer.fan : null;
  /* tp: the nozzle temperatures that previews use, or undefined unless the printer link is live and the nozzle is known. */
  const tp = liveTemp(s?.printer);
  /* tempFx: true when the shown state profile follows the nozzle temperature, so the speed and fill fields do not apply. */
  const tempFx = TEMP_FXS.includes(p.effect);
  /* th: the theme that matches the draft; dirty: true when the draft has unsaved changes. */
  const th = themeOf(d.states);
  const dirty = lDirty();
  /* customSel: true when the Custom card is selected, by the user or because no theme matches the draft. */
  const customSel = custom.value || th === '';
  /* fanOk: true when the printer source reports the part-cooling fan; fanEd: true when this state's editor shows the fan switch. */
  const fanOk = c.source === 'bambu';
  const fanEd = FAN_STATES.includes(id);
  return (
    <section class="screen" data-screen="lights" aria-labelledby="h-lights" hidden={screen.value !== 'lights'}>
      <h1 id="h-lights">{t('nav_lights')}</h1>
      <div class="group">
        <div class="panel">
          <div class="row"><Icon i={power} /><div class="grow"><b>{t('light_bar')}</b></div><PowerSwitch /></div>
          <div class="row" id="modeRow" hidden={c.source === 'none'}>
            <Icon i={slidersHorizontal} />
            <div class="grow"><b>{t('mode_title')}</b></div>
            <div class="seg" role="group" aria-label={t('mode_title')}>
              <button type="button" data-mode="printer" aria-pressed={c.light.mode === 'printer'} onClick={() => setMode('printer')}>{t('mode_printer')}</button>
              <button type="button" data-mode="manual" aria-pressed={c.light.mode === 'manual'} onClick={() => setMode('manual')}>{t('mode_manual')}</button>
            </div>
          </div>
          <label class="field">
            <span><span>{t('brightness')}</span> <output id="briOut">{bri}%</output></span>
            <input
              type="range"
              min="0"
              max="100"
              id="bri"
              ref={briRef}
              value={bri}
              onInput={e => setBri(+e.currentTarget.value)}
              onChange={async e => {
                try {
                  await saveCfg({ light: { brightness: +e.currentTarget.value } });
                } catch (err) {
                  toast((err as Error).message);
                }
              }}
            />
          </label>
        </div>
      </div>
      <p class="soon"><Icon i={audioLines} /><span>{t('music_soon')}</span></p>
      <div class="group" id="manualGroup" hidden={!m}>
        <h2>{t('your_light')}</h2>
        <div class="panel">
          <p class="helptext" id="manualHelp">{t(c.source === 'none' ? 'manual_help_none' : 'manual_help_mode')}</p>
          <div class="editor" style={{ 'border-top': '0' }} id="manualEd">
            <LedStrip n={20} class="mini" style={{ 'margin-bottom': '12px' }} frame={(tm, pos) => fxFrame(d.manual, tm, 20, 60, pos(effSpeed(d.manual, fan)), tp)} />
            <div class="form2">
              {/* The label is "Custom", so the color input reads "Custom color" and not "Custom color color". */}
              <ProfileFields p={d.manual} label={t('th_custom')} onChange={np => patchDraft({ manual: np })} />
            </div>
          </div>
        </div>
      </div>
      <div class="group" id="themeGroup" hidden={c.source === 'none'}>
        <h2>{t('theme')}</h2>
        <div class="themes" id="themes">
          {THEME_IDS.map(tid => (
            <button key={tid} type="button" class="theme" data-theme={tid} aria-pressed={th === tid && !custom.value} onClick={() => pickTheme(tid)}>
              <LedStrip n={20} class="mini" frame={tm => fxFrame(THEMES[tid].states.printing, tm, 20, 60)} />
              <b>{t(`th_${tid}`)}</b>
              <small>{t(`th_${tid}_n`)}</small>
            </button>
          ))}
          {/* The Custom card previews the draft Printing light and shows the state editor below. */}
          <button type="button" class="theme custom" data-theme="custom" aria-pressed={customSel} onClick={() => setCustom(true)}>
            <LedStrip n={20} class="mini" frame={(tm, pos) => fxFrame(d.states.printing, tm, 20, 60, pos(effSpeed(d.states.printing, fan)), tp)} />
            <b>{t('th_custom')}</b>
            <small>{t('th_custom_n')}</small>
          </button>
        </div>
        <p class="hint" id="customHint" style={{ margin: '8px 4px 0' }} hidden={!!th}>{t('theme_custom')}</p>
      </div>
      {/* The state editor needs Advanced unless the Custom card is selected. */}
      <div class="group" data-adv-only={customSel ? undefined : ''} id="statesGroup" hidden={c.source === 'none'}>
        <h2>{t('each_state')}</h2>
        <div class="panel">
          <div class="lifewrap">
            <div class="life" id="lifeL" role="group" aria-label={t('life_pick')}>
              <Lifecycle prof={d.states} now={now} pick sel={id} onPick={pick => { sel.value = pick; prefs.set('sel', pick); }} pct={-1} />
            </div>
          </div>
          <p class="hint lifenote">{t('life_note_l')}</p>
          <div class="editor" id="editor">
            <div class="edhead"><h3>{t(`st_${id}`)}</h3><p class="hint">{t(`sth_${id}`)}</p></div>
            <div class="form2">
              <ProfileFields p={p} label={t(`st_${id}`)} onChange={np => putState(id, np)} minSpeed={fanEd && fanOk && p.speed_fan && !tempFx}>
                {/* The fan switch follows the speed field. Only the direct printer connection reports the fan, and the temperature effects ignore it. The key gives each state its own switch, so changing states does not animate it. */}
                {fanEd && !tempFx
                  ? (
                    <div class="full inrow" key={`fan-${id}`}>
                      <div class="grow"><b id="fanL">{t('speed_fan')}</b><small class="hint" id="fanH">{t(fanOk ? 'speed_fan_hint' : 'speed_fan_off')}</small></div>
                      <input
                        type="checkbox"
                        role="switch"
                        data-k="speed_fan"
                        aria-labelledby="fanL"
                        aria-describedby="fanH"
                        checked={p.speed_fan}
                        disabled={!fanOk}
                        onChange={e => putState(id, { ...p, speed_fan: e.currentTarget.checked })}
                      />
                    </div>
                  )
                  : null}
                {id === 'printing' && !tempFx
                  ? (
                    <>
                      <div class="full inrow">
                        <div class="grow"><b id="fillL">{t('fill')}</b><small class="hint">{t('fill_hint')}</small></div>
                        <input type="checkbox" role="switch" data-k="fill" aria-labelledby="fillL" checked={p.fill} onChange={e => putState(id, { ...p, fill: e.currentTarget.checked })} />
                      </div>
                      {/* The color of the part not done yet only matters while the fill is on. */}
                      {p.fill
                        ? (
                          <label>
                            <span class="lbl">{t('rest')}</span>
                            <span class="color"><input type="color" data-k="rest" value={p.rest} aria-label={t('rest')} onInput={e => putState(id, { ...p, rest: e.currentTarget.value })} /></span>
                          </label>
                        )
                        : null}
                    </>
                  )
                  : null}
              </ProfileFields>
              <div class="full inrow" style={{ 'flex-wrap': 'wrap', gap: '4px 12px' }}>
                <button
                  type="button"
                  class="btn sm"
                  data-preview
                  disabled={pvBusy}
                  onClick={async () => {
                    setPvBusy(true);
                    try {
                      if (lDirty()) await saveLight();
                      await cmd('preview', { state: id, seconds: 15 });
                    } catch (err) {
                      toast((err as Error).message);
                    }
                    setPvBusy(false);
                  }}
                >
                  {pvBusy
                    ? <><Icon i={loaderCircle} spin /><span>{t('preview')}</span></>
                    : <><Icon i={play} />{t('preview')}</>}
                </button>
                <span class="hint">{t('preview_hint')}</span>
              </div>
            </div>
          </div>
        </div>
      </div>
      <div class="group" data-adv-only>
        <h2>{t('bar')}</h2>
        <div class="panel">
          <div class="row">
            <Icon i={arrowLeftRight} />
            <div class="grow"><b>{t('reverse')}</b><small>{t('reverse_hint')}</small></div>
            <input type="checkbox" role="switch" id="rev" aria-label={t('reverse')} checked={d.reverse} onChange={e => patchDraft({ reverse: e.currentTarget.checked })} />
          </div>
          <div class="row">
            <Icon i={timer} />
            <div class="grow"><b>{t('standby')}</b><small>{t('standby_hint')}</small></div>
            <select id="standby" aria-label={t('standby')} style={{ width: 'auto' }} value={d.standby_min} onChange={e => patchDraft({ standby_min: +e.currentTarget.value })}>
              {minuteOptions(STANDBY, d.standby_min, 'never', 'after')}
            </select>
          </div>
          <div class="row">
            <Icon i={hourglass} />
            <div class="grow"><b>{t('hold')}</b><small>{t('hold_hint')}</small></div>
            <select id="hold" aria-label={t('hold')} style={{ width: 'auto' }} value={d.finish_hold_min} onChange={e => patchDraft({ finish_hold_min: +e.currentTarget.value })}>
              {minuteOptions(HOLDS, d.finish_hold_min, 'hold_0', 'for')}
            </select>
          </div>
          <div class="row">
            <Icon i={hash} />
            <div class="grow"><b>{t('led_count')}</b><small>{t('led_count_hint')}</small></div>
            <div class="stepper" data-stepper="lt">
              <button type="button" data-led="-1" aria-label={t('led_fewer')} title={t('led_fewer')} onClick={() => stepLed(-1)}>−</button>
              <output aria-live="polite" data-led-out>{d.led_count}</output>
              <button type="button" data-led="1" aria-label={t('led_more')} title={t('led_more')} onClick={() => stepLed(1)}>+</button>
            </div>
          </div>
          <div class="row">
            <Icon i={blend} />
            <div class="grow"><b>{t('order')}</b><small>{t('order_hint')}</small></div>
            <select id="order" aria-label={t('order')} style={{ width: 'auto' }} value={d.color_order} onChange={e => patchDraft({ color_order: e.currentTarget.value as ColorOrder })}>
              {ORDERS.map(o => <option key={o} value={o}>{o}</option>)}
            </select>
            <button
              type="button"
              class="btn sm"
              id="orderTest"
              onClick={async () => {
                /* Saves unsaved bar settings first, so the test uses the order and count shown. */
                try {
                  if (lDirty()) await saveLight();
                  await cmd('color_test');
                } catch (err) {
                  toast((err as Error).message);
                }
              }}
            >
              {t('order_test')}
            </button>
          </div>
          <label class="field">
            <span><span>{t('current')}</span> <output id="curOut">{d.current_ma} mA</output></span>
            <input type="range" min="100" max="1200" step="50" id="cur" value={d.current_ma} onInput={e => patchDraft({ current_ma: +e.currentTarget.value })} />
            <small class="hint" style={{ 'margin-top': '6px' }}>{t('current_hint')}</small>
          </label>
        </div>
      </div>
      <div class="savebar" id="saveBar" hidden={!dirty}>
        <span class="grow">{t('unsaved')}</span>
        <button class="btn sm" type="button" id="lDiscard" onClick={() => { resetDraft(); setBri(c.light.brightness); toast(t('discarded')); }}>
          <Icon i={undo2} /><span>{t('discard')}</span>
        </button>
        <button
          class="btn sm primary"
          type="button"
          id="lSave"
          disabled={saveBusy}
          onClick={async () => {
            setSaveBusy(true);
            try {
              await saveLight();
              toast(t('saved'));
            } catch (err) {
              toast((err as Error).message);
            }
            setSaveBusy(false);
          }}
        >
          {saveBusy
            ? <><Icon i={loaderCircle} spin /><span>{t('saving')}</span></>
            : <><Icon i={save} /><span>{t('save')}</span></>}
        </button>
      </div>
    </section>
  );
}
