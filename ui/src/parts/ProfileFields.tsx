// SPDX-FileCopyrightText: 2026 Jonathan Bradshaw
// SPDX-License-Identifier: GPL-3.0-or-later
/* The effect, color, brightness, and speed fields of one light profile. */
import type { ComponentChildren, JSX } from 'preact';
import { useId } from 'preact/hooks';
import { TEMP_FXS, type Fx, type Profile } from '../api/types';
import { t, type Key } from '../i18n';
import { fxName } from '../lib/format';
import { cfg, mainFxs } from '../store';

/* Returns true when an effect moves at the effect speed, so its speed controls apply.
 * In pd_fx_render only PD_FX_STATIC draws without the animation period. */
export const usesSpeed = (fx: Fx): boolean => fx !== 'static';

/* The four profile fields, plus the caller's extra fields. With minSpeed, the speed field is labelled as the slowest speed. */
export function ProfileFields({ p, label, onChange, minSpeed, children }: {
  p: Profile;
  label: string;
  onChange: (p: Profile) => void;
  minSpeed?: boolean;
  children?: ComponentChildren;
}): JSX.Element {
  /* set: sends one changed part of the profile to the caller. */
  const set = (patch: Partial<Profile>): void => onChange({ ...p, ...patch });
  /* tempFx: true when the effect draws a temperature bar, which ignores the progress fill. */
  const tempFx = TEMP_FXS.includes(p.effect);
  /* hint: the explanation of the temperature effect, which depends on the effect and on the printer source. */
  const hint: Key = cfg.value?.source !== 'bambu'
    ? 'fx_temp_off'
    : p.effect === 'thermometer' ? 'fx_thermometer_hint' : 'fx_temperature_hint';
  /* uid: a prefix that keeps the label ids unique when two profile editors are mounted at once. */
  const uid = useId();
  return (
    <>
      <label>
        <span class="lbl">{t('effect')}</span>
        <select data-k="effect" value={p.effect} onChange={e => set({ effect: e.currentTarget.value as Fx })}>
          {mainFxs.value.map(k => <option key={k} value={k}>{fxName(k)}</option>)}
        </select>
      </label>
      {/* A temperature effect needs the direct printer connection for a live reading; until then it shows the profile color with the wave. */}
      {tempFx
        ? <p class="hint full">{t(hint)}</p>
        : null}
      <label>
        <span class="lbl">{t('color')}</span>
        <span class="color">
          <input type="color" data-k="color" value={p.color} aria-label={t('color_of', label)} onInput={e => set({ color: e.currentTarget.value })} />
          <span class="mono" data-hex>{p.color}</span>
        </span>
      </label>
      {/* Each slider takes its name from the label word and its spoken value from aria-valuetext, so the visible output stays silent. */}
      <label>
        <span class="lbl"><span id={`${uid}-bri`}>{t('brightness')}</span> <output data-out="brightness" aria-hidden="true">{p.brightness}%</output></span>
        <input type="range" min="0" max="100" value={p.brightness} data-k="brightness" aria-labelledby={`${uid}-bri`} aria-valuetext={`${p.brightness}%`} onInput={e => set({ brightness: +e.currentTarget.value })} />
      </label>
      {/* The effect speed does nothing for an effect without motion, so its slider hides. */}
      {usesSpeed(p.effect)
        ? (
          <label>
            <span class="lbl"><span id={`${uid}-spd`}>{t(minSpeed ? 'speed_min' : 'speed')}</span> <output data-out="speed" aria-hidden="true">{p.speed}</output></span>
            <input type="range" min="1" max="100" value={p.speed} data-k="speed" aria-labelledby={`${uid}-spd`} onInput={e => set({ speed: +e.currentTarget.value })} />
          </label>
        )
        : null}
      {tempFx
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
