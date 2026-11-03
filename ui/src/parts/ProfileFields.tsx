/* The effect, color, brightness, and speed fields of one light profile. */
import type { ComponentChildren, JSX } from 'preact';
import { FXS, type Fx, type Profile } from '../api/types';
import { t } from '../i18n';
import { fxName } from '../lib/format';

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
  return (
    <>
      <label>
        <span class="lbl">{t('effect')}</span>
        <select data-k="effect" value={p.effect} onChange={e => set({ effect: e.currentTarget.value as Fx })}>
          {FXS.map(k => <option key={k} value={k}>{fxName(k)}</option>)}
        </select>
      </label>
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
      <label>
        <span class="lbl">{t(minSpeed ? 'speed_min' : 'speed')} <output data-out="speed">{p.speed}</output></span>
        <input type="range" min="1" max="100" value={p.speed} data-k="speed" onInput={e => set({ speed: +e.currentTarget.value })} />
      </label>
      {children}
    </>
  );
}
