/* The effect, color, brightness, and speed fields of one light profile. */
import type { ComponentChildren, JSX } from 'preact';
import { FXS, TEMP_FXS, type Fx, type Profile } from '../api/types';
import { t, type Key } from '../i18n';
import { fxName } from '../lib/format';
import { cfg } from '../store';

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
  /* tempFx: true when the effect follows the nozzle temperature, so the speed field does not apply. */
  const tempFx = TEMP_FXS.includes(p.effect);
  /* hint: the explanation of the temperature effect, which depends on the effect and on the printer source. */
  const hint: Key = cfg.value?.source !== 'bambu'
    ? 'fx_temp_off'
    : p.effect === 'thermometer' ? 'fx_thermometer_hint' : 'fx_temperature_hint';
  return (
    <>
      <label>
        <span class="lbl">{t('effect')}</span>
        <select data-k="effect" value={p.effect} onChange={e => set({ effect: e.currentTarget.value as Fx })}>
          {FXS.map(k => <option key={k} value={k}>{fxName(k)}</option>)}
        </select>
      </label>
      {/* A temperature effect needs the direct printer connection for a live reading; until then it shows the color. */}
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
      <label>
        <span class="lbl">{t('brightness')} <output data-out="brightness">{p.brightness}%</output></span>
        <input type="range" min="0" max="100" value={p.brightness} data-k="brightness" onInput={e => set({ brightness: +e.currentTarget.value })} />
      </label>
      {tempFx
        ? null
        : (
          <label>
            <span class="lbl">{t(minSpeed ? 'speed_min' : 'speed')} <output data-out="speed">{p.speed}</output></span>
            <input type="range" min="1" max="100" value={p.speed} data-k="speed" onInput={e => set({ speed: +e.currentTarget.value })} />
          </label>
        )}
      {p.effect === 'thermometer'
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
