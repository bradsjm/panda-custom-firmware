/* The Lights page for everyday use: power, brightness, and Now showing, then the light settings that the printer source allows.
 * With source none the user picks My color or Music. With ddp the page edits My color as the light between streams.
 * With a printer source the bar always shows printer status: themes, a link to Printer lights, and Between prints.
 * Every change saves at once with a partial POST /api/settings, so the page has no Save bar. */
import type { JSX } from 'preact';
import type { LightMode, Profile } from '../api/types';
import { cmd } from '../api/http';
import { t } from '../i18n';
import { audioLines, chevronRight, eye, lightbulb, power, square } from '../icons';
import { useAutoLight } from '../lib/autoLight';
import { effSpeed, fxFrame, liveTemp } from '../lib/fx';
import { nowShowing } from '../lib/now';
import { THEMES } from '../lib/themes';
import { cfg, connected, printerSet, receiver, screen, st } from '../store';
import { Icon } from '../parts/Icon';
import { LedStrip } from '../parts/LedStrip';
import { MusicBlock } from '../parts/MusicBlock';
import { PowerSwitch } from '../parts/PowerSwitch';
import { ProfileFields } from '../parts/ProfileFields';
import { ThemeCards } from '../parts/ThemeCards';
import { toast } from '../parts/Toast';

/* The choices of what the bar shows without a printer source, in order, with their icons. */
const CHOICES: { k: 'manual' | 'music'; icon: string }[] = [
  { k: 'manual', icon: lightbulb },
  { k: 'music', icon: audioLines },
];
/* Profile fields that a slider or a color picker changes, which save after the debounce. */
const SLOW_KEYS: readonly (keyof Profile)[] = ['color', 'brightness', 'speed', 'rest'];

/* The Now showing row: what drives the bar, its effect, the reason, and Stop for a preview or the color test. */
function NowRow(): JSX.Element | null {
  /* n: the current answer. */
  const n = nowShowing.value;
  if (!n) return null;
  return (
    <div class="row nowrow" id="nowRow" data-kind={n.kind}>
      <Icon i={eye} />
      <div class="grow">
        <span class="nowlbl">{t('now_showing')}</span>
        <span class="nowline"><b id="nowTitle">{n.title}</b>{n.detail ? <span id="nowFx">{` · ${n.detail}`}</span> : null}</span>
        <small id="nowWhy">{n.why}</small>
      </div>
      {n.stop
        ? (
          <button type="button" class="btn sm" id="nowStop" onClick={() => cmd('preview_stop').catch(e => toast((e as Error).message))}>
            <Icon i={square} /><span>{t('stop')}</span>
          </button>
        )
        : null}
    </div>
  );
}

/* The Lights page. */
export function Lights(): JSX.Element | null {
  /* v: the light settings with the user's pending edits; set: saves one change; hold: pins edited controls during a drag. */
  const { v, set, hold } = useAutoLight();
  /* c, s: the settings and state documents. */
  const c = cfg.value, s = st.value;
  if (!c || !v) return null;
  /* con: true with a printer source, so the bar shows printer status; rx: true with the DDP receiver, which allows only My color;
   * choice: what the bar shows. */
  const con = connected.value;
  const rx = receiver.value;
  const choice: LightMode = con ? 'printer' : !rx && v.mode === 'music' ? 'music' : 'manual';
  /* manualTitle: the title of the My color editor, which reads Between streams with the receiver. */
  const manualTitle = rx ? t('between_streams') : t('show_manual');
  /* im: true when Between prints is Music; meter: true when the music block shows on this screen. */
  const im = con && !!v.idle_music;
  const meter = (choice === 'music' || im) && screen.value === 'lights';
  /* fan, tp: the live part-cooling fan and heater temperatures that the My color preview uses. */
  const fan = s?.printer.link === 'live' ? s.printer.fan : null;
  const tp = liveTemp(s?.printer);
  /* setManual: saves the changed fields of My color, after the debounce when only sliders or colors changed. */
  const setManual = (np: Profile): void => {
    /* keys: the changed fields. */
    const keys = (Object.keys(np) as (keyof Profile)[]).filter(k => np[k] !== v.manual[k]);
    if (!keys.length) return;
    set({ manual: Object.fromEntries(keys.map(k => [k, np[k]])) }, keys.every(k => SLOW_KEYS.includes(k)));
  };
  /* music: the shared music block with the live microphone state. */
  const music = (
    <MusicBlock
      m={v.music}
      set={(p, slow) => set({ music: p }, slow)}
      meter={meter}
      micState={s?.light.mic ?? 'off'}
      power={s?.light.power ?? v.power}
    />
  );
  return (
    <section class="screen" data-screen="lights" aria-labelledby="h-lights" hidden={screen.value !== 'lights'} onPointerDown={hold}>
      <h1 id="h-lights">{t('nav_lights')}</h1>
      <div class="group">
        <div class="panel">
          <div class="row"><Icon i={power} /><div class="grow"><b>{t('light_bar')}</b></div><PowerSwitch /></div>
          <label class="field" id="briField">
            <span><span>{t('brightness')}</span> <output id="briOut">{v.brightness}%</output></span>
            <input type="range" min="0" max="100" id="bri" value={v.brightness} onInput={e => set({ brightness: +e.currentTarget.value }, true)} />
          </label>
          <NowRow />
        </div>
      </div>
      {con || rx
        ? null
        : (
          <div class="group">
            <h2 id="showL">{t('show_title')}</h2>
            <div class="panel">
              <fieldset class="srcs" id="showPick">
                <legend class="vh">{t('show_title')}</legend>
                {CHOICES.map(({ k, icon }) => (
                  <label key={k} class="choice" data-show={k}>
                    <input type="radio" name="show" value={k} checked={choice === k} onChange={() => set({ mode: k })} />
                    <Icon i={icon} />
                    <span class="grow"><b>{t(`show_${k}`)}</b><small>{t(`show_${k}_n`)}</small></span>
                  </label>
                ))}
              </fieldset>
            </div>
          </div>
        )}
      {choice === 'printer'
        ? (
          <>
            <div class="group" id="themeGroup">
              <h2>{t('theme')}</h2>
              <ThemeCards states={v.states} onPick={id => set({ states: THEMES[id].states })} />
              {/* The Printer lights tab needs a configured printer, so the link hides for a direct source without a printer. */}
              {printerSet.value
                ? (
                  <div class="linkrow">
                    <a class="btn sm" href="#plights" id="toPlights"><span>{t('pl_customize')}</span><Icon i={chevronRight} /></a>
                  </div>
                )
                : null}
            </div>
            <div class="group" id="betweenGroup">
              <h2 id="betweenL">{t('between')}</h2>
              <div class="panel">
                <div class="segrow">
                  <div class="seg wide" role="group" aria-labelledby="betweenL" aria-describedby="betweenH">
                    <button type="button" data-between="idle" aria-pressed={!im} onClick={() => set({ idle_music: false })}>{t('between_idle')}</button>
                    <button type="button" data-between="music" aria-pressed={im} onClick={() => set({ idle_music: true })}>{t('show_music')}</button>
                  </div>
                  <small class="hint fieldhint" id="betweenH">{t('between_h')}</small>
                </div>
                {im ? music : null}
              </div>
            </div>
          </>
        )
        : null}
      {choice === 'manual'
        ? (
          <div class="group" id="manualGroup">
            <h2>{manualTitle}</h2>
            <div class="panel">
              <div class="editor" id="manualEd">
                <LedStrip n={20} class="mini edstrip" frame={(tm, pos) => fxFrame(v.manual, tm, 20, 60, pos(effSpeed(v.manual, fan)), tp)} />
                <div class="form2">
                  <ProfileFields p={v.manual} label={manualTitle} onChange={setManual}>
                    {rx ? <p class="hint full" id="betweenStreamsH">{t('between_streams_h')}</p> : null}
                  </ProfileFields>
                </div>
              </div>
            </div>
          </div>
        )
        : null}
      {choice === 'music'
        ? (
          <div class="group" id="musicGroup">
            <h2>{t('show_music')}</h2>
            <div class="panel">{music}</div>
          </div>
        )
        : null}
    </section>
  );
}
