/* The Lights page for everyday use: power, brightness, and Now showing, then the light settings that the printer source allows.
 * With source none the user picks My color or Music. With ddp the page edits My color as the light between streams.
 * With a printer source the bar always shows printer status: themes, a link to Printer lights, and Between prints.
 * A product with a logo light splits the page into Ring and Logo tabs. Without audio, music mode and Between prints hide.
 * Every change saves at once with a partial POST /api/settings, so the page has no Save bar. */
import type { JSX } from 'preact';
import { signal } from '@preact/signals';
import type { Fx, LightMode, LogoSettings, Profile } from '../api/types';
import { cmd } from '../api/http';
import { t } from '../i18n';
import { audioLines, chevronRight, eye, lightbulb, power, square } from '../icons';
import { useAutoLight, type LightPatch } from '../lib/autoLight';
import { effSpeed, fxFrame, lift, liveTemp, parseFrame } from '../lib/fx';
import { fxName } from '../lib/format';
import { nowShowing } from '../lib/now';
import { THEMES } from '../lib/themes';
import { cfg, connected, features, info, logoFxs, printerSet, receiver, screen, st } from '../store';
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

/* The views of the Lights page on a product with a logo light. */
type LightsTab = 'ring' | 'logo';
/* The views in tab order. */
const TABS: readonly LightsTab[] = ['ring', 'logo'];
/* The open view. */
const tab = signal<LightsTab>('ring');

/* The Ring and Logo tabs. Arrow keys, Home, and End move between them, as in the WAI-ARIA tabs pattern. */
function LightTabs({ ringLabel }: { ringLabel: string }): JSX.Element {
  /* onKey: moves to the previous, next, first, or last tab and focuses it. */
  const onKey = (e: KeyboardEvent): void => {
    /* i: the index of the open tab; to: the index of the tab to open, or -1 for another key. */
    const i = TABS.indexOf(tab.value);
    const to = e.key === 'ArrowRight' ? (i + 1) % TABS.length
      : e.key === 'ArrowLeft' ? (i + TABS.length - 1) % TABS.length
        : e.key === 'Home' ? 0 : e.key === 'End' ? TABS.length - 1 : -1;
    if (to < 0) return;
    e.preventDefault();
    tab.value = TABS[to];
    document.getElementById(`lt-${TABS[to]}`)?.focus();
  };
  return (
    <div class="seg ltabs" role="tablist" aria-labelledby="h-lights">
      {TABS.map(k => (
        <button
          key={k}
          type="button"
          role="tab"
          id={`lt-${k}`}
          aria-selected={tab.value === k}
          aria-controls={`lp-${k}`}
          tabIndex={tab.value === k ? 0 : -1}
          onClick={() => (tab.value = k)}
          onKeyDown={onKey}
        >
          {k === 'ring' ? ringLabel : t('logo')}
        </button>
      ))}
    </div>
  );
}

/* The Logo view: power, brightness, the live logo frame, and the effect, color, and speed of light.logo. */
function LogoTab({ lg, set }: { lg: LogoSettings; set: (p: LightPatch, slow?: boolean) => void }): JSX.Element {
  /* n: the logo pixel count. */
  const n = info.value?.logo_count || 4;
  return (
    <div class="group">
      <div class="panel">
        <div class="row">
          <Icon i={power} />
          <div class="grow"><b id="logoL">{t('logo')}</b><small>{t('logo_h')}</small></div>
          <input type="checkbox" role="switch" id="logoPower" aria-label={t('logo_on')} checked={lg.power} onChange={e => set({ logo: { power: e.currentTarget.checked } })} />
        </div>
        <label class="field">
          <span><span>{t('brightness')}</span> <output>{lg.brightness}%</output></span>
          <input type="range" min="0" max="100" id="logoBri" value={lg.brightness} onInput={e => set({ logo: { brightness: +e.currentTarget.value } }, true)} />
        </label>
        <div class="editor" id="logoEd">
          {/* The preview shows the live logo frame from the device, pixel 0 on the left, with dim values lifted like the drawn light. */}
          <LedStrip n={n} class="mini edstrip logostrip" frame={() => lift(parseFrame(st.value?.light.logo_frame))} />
          <div class="form2">
            <label>
              <span class="lbl">{t('effect')}</span>
              <select data-lk="effect" value={lg.effect} onChange={e => set({ logo: { effect: e.currentTarget.value as Fx } })}>
                {logoFxs.value.map(k => <option key={k} value={k}>{fxName(k)}</option>)}
              </select>
            </label>
            <label>
              <span class="lbl">{t('color')}</span>
              <span class="color">
                <input type="color" data-lk="color" value={lg.color} aria-label={t('color_of', t('logo'))} onInput={e => set({ logo: { color: e.currentTarget.value } }, true)} />
                <span class="mono" data-hex>{lg.color}</span>
              </span>
            </label>
            <label>
              <span class="lbl">{t('speed')} <output>{lg.speed}</output></span>
              <input type="range" min="1" max="100" value={lg.speed} data-lk="speed" onInput={e => set({ logo: { speed: +e.currentTarget.value } }, true)} />
            </label>
          </div>
        </div>
      </div>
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
  /* f: the product features; audio: true when music mode and idle music exist; ringLabel: the name of the main light. */
  const f = features.value;
  const audio = f.audio;
  const ringLabel = t(f.ring ? 'ring' : 'light_bar');
  /* con: true with a printer source, so the bar shows printer status; rx: true with the DDP receiver, which allows only My color;
   * choice: what the bar shows. */
  const con = connected.value;
  const rx = receiver.value;
  const choice: LightMode = con ? 'printer' : !rx && audio && v.mode === 'music' ? 'music' : 'manual';
  /* manualTitle: the title of the My color editor, which reads Between streams with the receiver. */
  const manualTitle = rx ? t('between_streams') : t('show_manual');
  /* im: true when Between prints is Music; meter: true when the music block shows on this screen. */
  const im = audio && con && !!v.idle_music;
  const meter = (choice === 'music' || im) && screen.value === 'lights' && (!f.logo || tab.value === 'ring');
  /* fan, tp: the live part-cooling fan and heater temperatures that the My color preview uses. */
  const fan = s?.printer.link === 'live' ? s.printer.fan : null;
  const tp = liveTemp(s?.printer);
  /* n: the LED count of the ring preview. */
  const n = v.led_count || 12;
  /* setManual: saves the changed fields of My color, after the debounce when only sliders or colors changed. */
  const setManual = (np: Profile): void => {
    /* keys: the changed fields. */
    const keys = (Object.keys(np) as (keyof Profile)[]).filter(k => np[k] !== v.manual[k]);
    if (!keys.length) return;
    set({ manual: Object.fromEntries(keys.map(k => [k, np[k]])) }, keys.every(k => SLOW_KEYS.includes(k)));
  };
  /* music: the shared music block with the live microphone state, or null on a product without audio. */
  const music = audio && v.music
    ? (
      <MusicBlock
        m={v.music}
        set={(p, slow) => set({ music: p }, slow)}
        meter={meter}
        micState={s?.light.mic ?? 'off'}
        power={s?.light.power ?? v.power}
      />
    )
    : null;
  /* ring: the light controls of the main LEDs, the whole page without a logo light. */
  const ring = (
    <>
      <div class="group">
        <div class="panel">
          <div class="row"><Icon i={power} /><div class="grow"><b>{ringLabel}</b></div><PowerSwitch label={f.ring ? t('ring_on') : undefined} /></div>
          <label class="field" id="briField">
            <span><span>{t('brightness')}</span> <output id="briOut">{v.brightness}%</output></span>
            <input type="range" min="0" max="100" id="bri" value={v.brightness} onInput={e => set({ brightness: +e.currentTarget.value }, true)} />
          </label>
          <NowRow />
        </div>
      </div>
      {/* Without audio, My color is the only choice, so the picker hides. */}
      {con || rx || !audio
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
            {/* Between prints chooses the Idle light or music, so it exists only with audio. */}
            {audio
              ? (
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
              )
              : null}
          </>
        )
        : null}
      {choice === 'manual'
        ? (
          <div class="group" id="manualGroup">
            <h2>{manualTitle}</h2>
            <div class="panel">
              <div class="editor" id="manualEd">
                {/* A ring product previews My color on a ring of its LED count; the bar previews on a 20-LED strip. */}
                {f.ring
                  ? <LedStrip key="ring" n={n} class="ring ringmini edstrip" ring={{ reverse: v.reverse }} frame={(tm, pos) => fxFrame(v.manual, tm, n, 60, pos(effSpeed(v.manual, fan), v.manual.effect), tp)} />
                  : <LedStrip key="bar" n={20} class="mini edstrip" frame={(tm, pos) => fxFrame(v.manual, tm, 20, 60, pos(effSpeed(v.manual, fan), v.manual.effect), tp)} />}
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
    </>
  );
  return (
    <section class="screen" data-screen="lights" aria-labelledby="h-lights" hidden={screen.value !== 'lights'} onPointerDown={hold}>
      <h1 id="h-lights">{t('nav_lights')}</h1>
      {f.logo && v.logo
        ? (
          <>
            <LightTabs ringLabel={ringLabel} />
            <div role="tabpanel" id="lp-ring" aria-labelledby="lt-ring" hidden={tab.value !== 'ring'}>{ring}</div>
            <div role="tabpanel" id="lp-logo" aria-labelledby="lt-logo" hidden={tab.value !== 'logo'}><LogoTab lg={v.logo} set={set} /></div>
          </>
        )
        : ring}
    </section>
  );
}
