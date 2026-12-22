// SPDX-FileCopyrightText: 2026 Jonathan Bradshaw
// SPDX-License-Identifier: GPL-3.0-or-later
/* The effect, color, brightness, and speed fields of one light profile, and the effect tiles that pick an effect with a preview. */
import type { ComponentChildren, JSX } from 'preact';
import { useId } from 'preact/hooks';
import { fixedColors, TEMP_FXS, type Fx, type Profile, type ThemeFx } from '../api/types';
import { t, type Key } from '../i18n';
import { fxName } from '../lib/format';
import { cfg, mainFxs, reach, st } from '../store';
import { LedStrip } from './LedStrip';
import { previewFrame } from './Lifecycle';
import { Range } from './Range';
import { ColorPick } from './ColorPick';

/* Returns true when an effect moves at the effect speed, so its speed controls apply.
 * In pd_fx_render only PD_FX_STATIC draws without the animation period. */
export const usesSpeed = (fx: Fx): boolean => fx !== 'static';

/* The effect picker of a light editor: one native radio per effect over a drawn tile with a 10-LED preview of the effect in the
 * profile color and its name. The previews animate like the other small previews (previewFrame), and reduced motion stills them at a
 * lit position. The radios keep the keyboard of a radio group; the tile after each radio draws the picked and focused looks, so no
 * :has() is needed (Firefox 120). value: the picked effect; fxs: the effects in wire order; base: the profile whose color, brightness,
 * and speed the previews use; logo: set for the logo light, whose previews are the four letters, with the theme that match_theme
 * follows; onPick: saves a new effect. */
export function FxTiles({ value, fxs, base, logo, onPick }: {
  value: Fx;
  fxs: readonly Fx[];
  base: Profile;
  logo?: { theme: ThemeFx };
  onPick: (k: Fx) => void;
}): JSX.Element {
  /* n: the LED count of a tile preview. */
  const n = logo ? 4 : 10;
  /* name: the radio group name, unique when two editors are mounted at once. */
  const name = useId();
  /* direct: a reachable device with a live Bambu printer, the only source of the temperatures that the temperature effects draw. */
  const direct = cfg.value?.source === 'bambu' && reach.value && st.value?.printer.link === 'live';
  return (
    <fieldset class="fxt full">
      <legend class="lbl">{t('effect')}</legend>
      <div class="fxgrid">
        {fxs.map(k => {
          /* f: the preview of this effect without the progress fill or a printer state, so the tile shows the effect itself. */
          const f = previewFrame({ ...base, effect: k, fill: false }, -1, logo);
          /* note: the id of the printer note of a temperature effect without live temperatures, else undefined. */
          const note = !direct && TEMP_FXS.includes(k) ? `${name}-${k}` : undefined;
          return (
            <label key={k} class="fxtile">
              <input type="radio" name={name} value={k} checked={value === k} aria-label={fxName(k)} aria-describedby={note} onChange={() => onPick(k)} />
              <span class="fxbox"><LedStrip n={n} class={logo ? 'biqu' : 'mini'} frame={(tm, pos) => f(tm, pos, n)} /><span>{fxName(k)}</span>{note ? <small id={note}>{t('temp_direct')}</small> : null}</span>
            </label>
          );
        })}
      </div>
    </fieldset>
  );
}

/* The four profile fields, plus the caller's extra fields. With minSpeed, the speed field is labelled as the slowest speed. */
export function ProfileFields({ p, onChange, minSpeed, children }: {
  p: Profile;
  onChange: (p: Profile) => void;
  minSpeed?: boolean;
  children?: ComponentChildren;
}): JSX.Element {
  /* set: sends one changed part of the profile to the caller. */
  const set = (patch: Partial<Profile>): void => onChange({ ...p, ...patch });
  /* tempFx: true when the effect draws heater readings, which ignore the progress fill; dual: it draws both heaters. */
  const tempFx = TEMP_FXS.includes(p.effect);
  const dual = p.effect === 'dual_heat';
  /* hint: the explanation of the temperature effect, which depends on the effect and on the printer source. */
  const hint: Key = cfg.value?.source !== 'bambu'
    ? dual ? 'fx_dual_heat_off' : 'fx_temp_off'
    : dual ? 'fx_dual_heat_hint' : p.effect === 'thermometer' ? 'fx_thermometer_hint' : 'fx_temperature_hint';
  /* uid: a prefix that keeps the label ids unique when two profile editors are mounted at once. */
  const uid = useId();
  return (
    <>
      <FxTiles value={p.effect} fxs={mainFxs.value} base={p} onPick={k => set({ effect: k })} />
      {/* A temperature effect needs the direct printer connection for a live reading; until then it shows the profile color with the
        * wave, and dual_heat stays dark. */}
      {tempFx
        ? <p class="hint full">{t(hint)}</p>
        : null}
      {/* The main color: six quick colors and the native picker. An effect with fixed colors ignores it, so the field hides. */}
      {fixedColors(p.effect) ? null : <ColorPick value={p.color} onPick={c => set({ color: c })} />}
      {/* Each slider takes its name from the label word and its spoken value from aria-valuetext, so the visible output stays silent. */}
      <label>
        <span class="lbl"><span id={`${uid}-bri`}>{t('brightness')}</span> <output data-out="brightness" aria-hidden="true">{p.brightness}%</output></span>
        <Range min={0} max={100} value={p.brightness} data-k="brightness" aria-labelledby={`${uid}-bri`} aria-valuetext={`${p.brightness}%`} onInput={e => set({ brightness: +e.currentTarget.value })} />
      </label>
      {/* The effect speed does nothing for an effect without motion, so its slider hides. */}
      {usesSpeed(p.effect)
        ? (
          <label>
            <span class="lbl"><span id={`${uid}-spd`}>{t(minSpeed ? 'speed_min' : 'speed')}</span> <output data-out="speed" aria-hidden="true">{p.speed}</output></span>
            <Range min={1} max={100} value={p.speed} data-k="speed" aria-labelledby={`${uid}-spd`} ends={[t('slow'), t('fast')]} onInput={e => set({ speed: +e.currentTarget.value })} />
          </label>
        )
        : null}
      {tempFx && !dual
        ? (
          <label>
            <span class="lbl">{t('rest')}</span>
            <span class="color"><input type="color" data-k="rest" value={p.rest} aria-label={t('rest')} onInput={e => set({ rest: e.currentTarget.value })} /></span>
          </label>
        )
        : null}
      {children}
    </>
  );
}
