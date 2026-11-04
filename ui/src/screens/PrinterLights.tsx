/* The Customize Printer lights page, reached from the Lights page: the light of each printer state with previews, and the printer
 * timers. Edits stay in a draft until Save, and a change from elsewhere during an edit shows Changed elsewhere with Reload.
 * With Between prints Music, the Idle item reads Music mode and has no editor. */
import type { JSX } from 'preact';
import { signal } from '@preact/signals';
import { useEffect, useState } from 'preact/hooks';
import { STATES, TEMP_FXS, type LightSettings, type LightState, type Profile } from '../api/types';
import { cmd, saveCfg } from '../api/http';
import { t } from '../i18n';
import { chevronLeft, hourglass, info, loaderCircle, play, refreshCw, save, timer, undo2 } from '../icons';
import { cfg, prefs, screen, st } from '../store';
import { Icon } from '../parts/Icon';
import { Lifecycle } from '../parts/Lifecycle';
import { ProfileFields } from '../parts/ProfileFields';
import { toast } from '../parts/Toast';

/* The light settings that this tab edits and its Save writes. */
const DKEYS = ['states', 'standby_min', 'finish_hold_min'] as const;
/* The part of the light settings that this tab edits. */
type Draft = Pick<LightSettings, typeof DKEYS[number]>;
/* Standby choices in minutes. 0 is off. */
const STANDBY = [0, 5, 15, 30, 60, 120, 240];
/* Finished-hold choices in minutes. */
const HOLDS = [0, 5, 15, 30, 60, 120, 240];
/* The printer states whose editor shows the follow-the-fan switch. */
const FAN_STATES: readonly LightState[] = ['preparing', 'heating', 'printing', 'paused'];

/* The state that the editor shows, as stored in the browser. */
const storedSel = prefs.get<LightState>('sel', 'printing');
/* The state that the editor shows: the stored one, or Printing when it is not a state. */
const sel = signal<LightState>(STATES.includes(storedSel) ? storedSel : 'printing');
/* Unsaved copy of the edited light settings. */
const draft = signal<Draft | null>(null);
/* The saved light settings that the draft started from. */
const base = signal<Draft | null>(null);

/* Returns the edited part of light settings as a new object, copied through JSON. */
function pick(l: Draft): Draft {
  return JSON.parse(JSON.stringify({ states: l.states, standby_min: l.standby_min, finish_hold_min: l.finish_hold_min })) as Draft;
}

/* Returns true when two drafts hold the same values. */
function same(a: Draft | null, b: Draft | null): boolean {
  return !!a && !!b && JSON.stringify(pick(a)) === JSON.stringify(pick(b));
}

/* Starts a fresh draft from the saved settings. */
function resetDraft(): void {
  /* c: the settings document. */
  const c = cfg.value;
  if (!c) return;
  base.value = pick(c.light);
  draft.value = pick(c.light);
}

/* Changes draft fields and keeps the rest. */
function patchDraft(patch: Partial<Draft>): void {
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

/* Saves the draft. The reload after the save starts a fresh draft. */
async function saveDraft(): Promise<void> {
  /* d: the draft to save. */
  const d = draft.value;
  if (d) await saveCfg({ light: pick(d) });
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

/* The Printer lights tab. */
export function PrinterLights(): JSX.Element | null {
  /* saveBusy, pvBusy: the buttons that run. */
  const [saveBusy, setSaveBusy] = useState(false);
  const [pvBusy, setPvBusy] = useState(false);
  useEffect(() => {
    /* c: the settings document; d: the draft; dirty: true when the draft holds edits. */
    const c = cfg.value;
    if (!c) return;
    const d = draft.peek();
    const dirty = !!d && !same(d, base.peek());
    if (!dirty || same(d, c.light)) resetDraft();
  }, [cfg.value]);
  /* c, s, d: the settings, the state, and the draft. */
  const c = cfg.value, s = st.value, d = draft.value;
  if (!c || !d) return null;
  /* dirty: the draft holds edits; moved: the saved settings changed elsewhere since the draft started. */
  const dirty = !same(d, base.value);
  const moved = dirty && !same(base.value, c.light);
  /* now: the state the bar follows now, with fresh printer data. The tab exists only with a printer source, so the bar shows printer status. */
  const now: LightState | '' = s && s.printer.link === 'live' ? s.light.state : '';
  /* id: the state that the editor shows; p: its draft profile; tempFx: it draws a temperature bar, which ignores fill. */
  const id = sel.value;
  const p = d.states[id];
  const tempFx = TEMP_FXS.includes(p.effect);
  /* fanOk: the Bambu source reports the part-cooling fan; fanEd: this state's editor offers the fan speed. */
  const fanOk = c.source === 'bambu';
  const fanEd = FAN_STATES.includes(id);
  /* im: true when Between prints is Music, so music replaces the Idle light and the Idle item has no editor. */
  const im = !!c.light.idle_music;
  return (
    <section class="screen" data-screen="plights" aria-labelledby="h-plights" hidden={screen.value !== 'plights'}>
      <a class="backlink" href="#lights" id="plBack"><Icon i={chevronLeft} /><span>{t('back_lights')}</span></a>
      <h1 id="h-plights">{t('pl_customize')}</h1>
      <div class="note info" id="plNote">
        <Icon i={info} />
        <p>{t('pl_note')}</p>
      </div>
      <div class="group" id="statesGroup">
        <h2>{t('each_state')}</h2>
        <div class="panel">
          <div class="lifewrap">
            <div class="life" id="lifeL" role="group" aria-label={t('life_pick')}>
              <Lifecycle prof={d.states} music={im ? c.light.music : undefined} now={now} pick sel={id} onPick={k => { sel.value = k; prefs.set('sel', k); }} pct={-1} />
            </div>
          </div>
          <p class="hint lifenote">{t('life_note_l')}</p>
          {/* With Between prints Music the Idle item is Music mode: one line and a link to Lights replace the Idle editor. */}
          {im && id === 'idle'
            ? (
              <div class="editor" id="editor">
                <div class="edhead"><h3>{t('life_music')}</h3></div>
                <p class="hint strong" id="idleMusicNote">{t('pl_idle_music')} <a href="#lights">{t('pl_idle_music_go')}</a></p>
              </div>
            )
            : (
              <div class="editor" id="editor">
                <div class="edhead">
                  <h3>{t(`st_${id}`)}</h3>
                  <p class="hint">{t(`sth_${id}`)}</p>
                </div>
                <div class="form2">
                  <ProfileFields p={p} label={t(`st_${id}`)} onChange={np => putState(id, np)} minSpeed={fanEd && fanOk && p.speed_fan}>
                    {/* Only the Bambu source reports the fan. Other sources show why instead of a switch that does nothing. The key gives each state its own switch, so changing states does not animate it. */}
                    {fanEd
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
                                onChange={e => putState(id, { ...p, speed_fan: e.currentTarget.checked })}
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
                  <div class="full inrow wrap">
                    <button
                      type="button"
                      class="btn sm"
                      data-preview
                      disabled={pvBusy}
                      onClick={async () => {
                        setPvBusy(true);
                        try {
                          if (dirty) await saveDraft();
                          await cmd('preview', { state: id, seconds: 15 });
                        } catch (err) {
                          toast((err as Error).message);
                        }
                        setPvBusy(false);
                      }}
                    >
                      <Icon i={pvBusy ? loaderCircle : play} spin={pvBusy} /><span>{t('preview')}</span>
                    </button>
                    <span class="hint">{t(dirty ? 'preview_hint' : 'preview_hint_saved')}</span>
                  </div>
                </div>
              </div>
            )}
        </div>
      </div>
      <div class="group" id="timersGroup">
        <h2>{t('timers')}</h2>
        <div class="panel">
          <div class="row">
            <Icon i={hourglass} />
            <div class="grow"><b id="holdL">{t('hold')}</b><small>{t('hold_hint')}</small></div>
            <select id="hold" aria-labelledby="holdL" value={d.finish_hold_min} onChange={e => patchDraft({ finish_hold_min: +e.currentTarget.value })}>
              {minuteOptions(HOLDS, d.finish_hold_min, 'hold_0', 'for')}
            </select>
          </div>
          <div class="row">
            <Icon i={timer} />
            <div class="grow"><b id="standbyL">{t('standby')}</b><small>{t('standby_hint')}</small></div>
            <select id="standby" aria-labelledby="standbyL" value={d.standby_min} onChange={e => patchDraft({ standby_min: +e.currentTarget.value })}>
              {minuteOptions(STANDBY, d.standby_min, 'never', 'after')}
            </select>
          </div>
        </div>
      </div>
      <div class="savebar" id="saveBar" hidden={!dirty} data-moved={moved ? '' : undefined}>
        <span class="grow" role="status">{t(moved ? 'moved_elsewhere' : 'unsaved')}</span>
        {moved
          ? (
            <button class="btn sm" type="button" id="plReload" onClick={() => { resetDraft(); toast(t('reloaded')); }}>
              <Icon i={refreshCw} /><span>{t('reload')}</span>
            </button>
          )
          : (
            <button class="btn sm" type="button" id="plDiscard" onClick={() => { resetDraft(); toast(t('discarded')); }}>
              <Icon i={undo2} /><span>{t('discard')}</span>
            </button>
          )}
        <button
          class="btn sm primary"
          type="button"
          id="plSave"
          disabled={saveBusy}
          onClick={async () => {
            setSaveBusy(true);
            try {
              await saveDraft();
              toast(t('saved'));
            } catch (err) {
              toast((err as Error).message);
            }
            setSaveBusy(false);
          }}
        >
          <Icon i={saveBusy ? loaderCircle : save} spin={saveBusy} /><span>{t(saveBusy ? 'saving' : 'save')}</span>
        </button>
      </div>
    </section>
  );
}
