// SPDX-FileCopyrightText: 2026 Jonathan Bradshaw
// SPDX-License-Identifier: GPL-3.0-or-later
/* The Lights page for everyday use: power, brightness, and Now showing, then the light settings that the printer source allows.
 * With source none the user picks Custom color or Music. With ddp the page edits the custom color as the light between streams.
 * With a printer source the bar always shows printer status: themes, a link to Printer lights, and Between prints.
 * A product with a logo light splits the page into Ring and Logo tabs. Without audio, music mode and Between prints hide.
 * Every change saves at once with a partial POST /api/settings, so the page has no Save bar. */
import type { JSX } from 'preact';
import { signal } from '@preact/signals';
import { fixedColors, isThemeFx, type LightMode, type LightSettings, type LogoSettings, type Profile } from '../api/types';
import { lang, t } from '../i18n';
import { audioLines, chevronRight, eye, lightbulb, power } from '../icons';
import { useAutoLight, type LightPatch } from '../lib/autoLight';
import { lift, parseFrame } from '../lib/fx';
import { nowShowing } from '../lib/now';
import { THEMES, themeOf, type ThemeId } from '../lib/themes';
import { cfg, connected, features, info, logoFxs, printerSet, receiver, st } from '../store';
import { Icon } from '../parts/Icon';
import { LedStrip, LightPreview } from '../parts/LedStrip';
import { previewFrame } from '../parts/Lifecycle';
import { MusicBlock } from '../parts/MusicBlock';
import { StopButton } from '../parts/Override';
import { PowerSwitch } from '../parts/PowerSwitch';
import { FxTiles, ProfileFields, usesSpeed } from '../parts/ProfileFields';
import { focusThemeCard, ThemeCards } from '../parts/ThemeCards';
import { keepClearOfToast, toast, toastShows, type ToastAction } from '../parts/Toast';
import { Range } from '../parts/Range';
import { Seg } from '../parts/Seg';
import { ColorPick } from '../parts/ColorPick';

/* The theme picks of one run, from the first pick until its Undo toast closes: the Undo action that shows, and the printer lights
 * before the first pick, which that Undo restores. Null when no theme toast shows. */
let themeRun: { act: ToastAction; from: LightSettings['states'] } | null = null;

/* The choices of what the bar shows without a printer source, in order, with their icons. */
const CHOICES: { k: 'manual' | 'music'; icon: string }[] = [
  { k: 'manual', icon: lightbulb },
  { k: 'music', icon: audioLines },
];
/* Profile fields that a slider or a color picker changes, which save after the debounce. */
const SLOW_KEYS: readonly (keyof Profile)[] = ['color', 'brightness', 'speed', 'rest'];

/* The Now showing row: the reason for what the Beacon shows, and Stop for a preview or the color test. The Beacon names the source
 * and its effect, so a light that only follows its setting has no reason and no row. */
function NowRow(): JSX.Element | null {
  /* n: the current answer. */
  const n = nowShowing.value;
  if (!n || !n.why) return null;
  return (
    <div class="row nowrow" id="nowRow" data-kind={n.kind}>
      <Icon i={eye} />
      <div class="grow">
        <span class="nowlbl">{t('now_showing')}</span>
        <small id="nowWhy">{n.why}</small>
      </div>
      {n.stop ? <StopButton id="nowStop" row /> : null}
    </div>
  );
}

/* The views of the Lights page on a product with a logo light. */
type LightsTab = 'ring' | 'logo';
/* The views in tab order. */
const TABS: readonly LightsTab[] = ['ring', 'logo'];
/* The open view. */
const tab = signal<LightsTab>('ring');

/* The Ring and Logo tabs, drawn with the sliding pill of the other one-of-n controls (Seg.tsx). Arrow keys, Home, and End move
 * between them, as in the WAI-ARIA tabs pattern. */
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
    <Seg class="ltabs" sel="[aria-selected=true]" role="tablist" aria-labelledby="h-lights">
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
    </Seg>
  );
}

/* The Logo view: power, brightness, the live logo frame, and the effect, color, and speed of light.logo. printing: the Printing profile,
 * whose theme effect the Match theme effect follows. */
function LogoTab({ lg, printing, set }: { lg: LogoSettings; printing: Profile; set: (p: LightPatch, slow?: boolean) => void }): JSX.Element {
  /* n: the logo pixel count; theme: the followed theme, Lagoon when Printing has another effect. */
  const n = info.value?.logo_count || 4;
  const theme = isThemeFx(printing.effect) ? printing.effect : 'lagoon';
  return (
    <div class="group">
      <div class="panel">
        <div class="row">
          <Icon i={power} />
          <div class="grow"><b id="logoL">{t('logo')}</b><small>{t('logo_h')}</small></div>
          <input type="checkbox" role="switch" id="logoPower" aria-label={t('logo_on')} checked={lg.power} onChange={e => set({ logo: { power: e.currentTarget.checked } })} />
        </div>
        {/* The slider takes its name from the label word and its spoken value from aria-valuetext, so the visible output stays silent. */}
        <label class="field">
          <span><span id="logoBriL">{t('brightness')}</span> <output aria-hidden="true">{lg.brightness}%</output></span>
          <Range min={0} max={100} id="logoBri" value={lg.brightness} aria-labelledby="logoBriL" aria-valuetext={`${lg.brightness}%`} onInput={e => set({ logo: { brightness: +e.currentTarget.value } }, true)} />
        </label>
        <div class="editor" id="logoEd">
          {/* The preview shows the live logo frame from the device as the letters, pixel 0 on the left, with dim values lifted like the
            * drawn light. */}
          <LedStrip n={n} class="biqu logostrip" frame={() => lift(parseFrame(st.value?.light.logo_frame))} />
          <div class="form2">
            {/* The logo effect tiles preview each effect in the logo color at the logo speed. */}
            <FxTiles value={lg.effect} fxs={logoFxs.value} base={{ effect: lg.effect, color: lg.color, brightness: 100, speed: lg.speed, speed_fan: false, fill: false, rest: '#000000' }} logo={{ theme }} onPick={k => set({ logo: { effect: k } })} />
            {lg.effect === 'match_theme' ? <p class="hint full">{t('fx_match_theme_hint')}</p> : null}
            {/* The logo color: six quick colors and the native picker. Match theme ignores it, so the field hides. */}
            {fixedColors(lg.effect) ? null : <ColorPick value={lg.color} onPick={c => set({ logo: { color: c } }, true)} />}
            {/* The logo speed hides for an effect without motion, as in the profile fields. */}
            {usesSpeed(lg.effect)
              ? (
                <label>
                  <span class="lbl"><span id="logoSpdL">{t('speed')}</span> <output aria-hidden="true">{lg.speed}</output></span>
                  <Range min={1} max={100} value={lg.speed} data-lk="speed" aria-labelledby="logoSpdL" ends={[t('slow'), t('fast')]} onInput={e => set({ logo: { speed: +e.currentTarget.value } }, true)} />
                </label>
              )
              : null}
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
  /* con: true with a printer source, so the bar shows printer status; rx: true with the DDP receiver, which allows only the custom color;
   * choice: what the bar shows. */
  const con = connected.value;
  const rx = receiver.value;
  const choice: LightMode = con ? 'printer' : !rx && audio && v.mode === 'music' ? 'music' : 'manual';
  /* manualTitle: the title of the custom color editor, which reads Between streams with the receiver. */
  const manualTitle = rx ? t('between_streams') : t('show_manual');
  /* im: true when Between prints is Music; meter: true when the music block shows on this screen. */
  const im = audio && con && !!v.idle_music;
  const meter = (choice === 'music' || im) && (!f.logo || tab.value === 'ring');
  /* lim: the main brightness in percent at which full white on every LED reaches the current limit (60 mA per LED), a reference for
   * the slider and not a clamp. */
  const lim = Math.round((100 * v.current_ma) / (60 * v.led_count));
  /* setManual: saves the changed fields of the custom color, after the debounce when only sliders or colors changed. */
  const setManual = (np: Profile): void => {
    /* keys: the changed fields. */
    const keys = (Object.keys(np) as (keyof Profile)[]).filter(k => np[k] !== v.manual[k]);
    if (!keys.length) return;
    set({ manual: Object.fromEntries(keys.map(k => [k, np[k]])) }, keys.every(k => SLOW_KEYS.includes(k)));
  };
  /* pickTheme: saves the states of a theme, then offers Undo. ThemeCards calls it once per pick: at once when the printer lights
   * match a theme, or after the user confirms that the theme replaces custom lights. Picks made while the Undo toast shows form
   * one run, and Undo saves back the states from before the first pick of the run, then moves the focus to the card that matches
   * them, or to the first card for custom states. After the toast closes, the next pick starts a new run.
   * A pick of the theme that already matches changes nothing, so it has no toast. When the toast covers the Customize printer
   * lights link under the cards, the page scrolls up just enough to show the link above the toast. */
  const pickTheme = (id: ThemeId): void => {
    /* prev: the printer lights before the pick. */
    const prev = v.states;
    set({ states: THEMES[id].states });
    if (themeOf(prev) === id) return;
    /* from: the Undo target, kept from the run while its toast shows; act: the Undo action of the new toast. */
    const from = themeRun && toastShows(themeRun.act) ? themeRun.from : prev;
    const act: ToastAction = {
      label: t('undo'),
      run: () => {
        themeRun = null;
        set({ states: from });
        /* The toast puts the focus back on the card that opened it; after the render, the card that matches the restored lights
         * takes the focus, or the first card for custom lights. */
        requestAnimationFrame(() => focusThemeCard(document.getElementById('themeGroup') ?? document));
      },
    };
    themeRun = { act, from };
    toast(t('theme_applied', t(`th_${id}`)), act);
    keepClearOfToast(document.getElementById('toPlights'));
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
            {/* The slider takes its name from the label word and its spoken value from aria-valuetext, so the visible output stays silent. */}
            <span><span id="briL">{t('brightness')}</span> <output id="briOut" aria-hidden="true">{v.brightness}%</output></span>
            <span class="brirange">
              {lim < 100 ? <i style={{ '--l': lim / 100 }} aria-hidden="true" /> : null}
              <Range min={0} max={100} id="bri" value={v.brightness} aria-labelledby="briL" aria-describedby={lim < 100 ? 'briLimH' : undefined} aria-valuetext={`${v.brightness}%`} onInput={e => set({ brightness: +e.currentTarget.value }, true)} />
            </span>
            {lim < 100 ? <small class="hint" id="briLimH">{t('bri_lim', lim)}{f.logo ? `${lang.value === 'zh' ? '' : ' '}${t('bri_lim_logo')}` : null}</small> : null}
          </label>
          <NowRow />
        </div>
      </div>
      {/* Without audio, Custom color is the only choice, so the picker hides. */}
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
              {/* The theme heading. Its id names the group of theme cards. */}
              <h2 id="themeL">{t('theme')}</h2>
              <ThemeCards states={v.states} onPick={pickTheme} labelledBy="themeL" />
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
                      <Seg class="wide" role="group" aria-labelledby="betweenL">
                        <button type="button" data-between="idle" aria-pressed={!im} onClick={() => set({ idle_music: false })}>{t('between_idle')}</button>
                        <button type="button" data-between="music" aria-pressed={im} onClick={() => set({ idle_music: true })}>{t('show_music')}</button>
                      </Seg>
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
                {/* Custom color previews on the product form: a ring of its LED count, or a 20-LED strip, with the small-preview
                  * brightness floor and the live fan and temperatures (previewFrame). */}
                <LightPreview class="ringmini edstrip" frame={previewFrame(v.manual, 60)} />
                <div class="form2">
                  <ProfileFields p={v.manual} onChange={setManual} />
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
    <section class="screen" data-screen="lights" aria-labelledby="h-lights" onPointerDown={hold}>
      <h1 id="h-lights">{t('nav_lights')}</h1>
      {f.logo && v.logo
        ? (
          <>
            <LightTabs ringLabel={ringLabel} />
            <div role="tabpanel" id="lp-ring" aria-labelledby="lt-ring" hidden={tab.value !== 'ring'}>{ring}</div>
            <div role="tabpanel" id="lp-logo" aria-labelledby="lt-logo" hidden={tab.value !== 'logo'}><LogoTab lg={v.logo} printing={v.states.printing} set={set} /></div>
          </>
        )
        : ring}
    </section>
  );
}
