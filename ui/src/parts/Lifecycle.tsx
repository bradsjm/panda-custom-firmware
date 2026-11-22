// SPDX-FileCopyrightText: 2026 Jonathan Bradshaw
// SPDX-License-Identifier: GPL-3.0-or-later
/* The print lifecycle diagram: a list on Status, whose nodes link to their editor when a printer is configured, and a state picker
 * on Customize Printer lights from a 592px panel. Below it, Customize Printer lights uses the compact state chips (StateChips).
 * With Between prints Music, the Idle node reads Music mode and previews the music color. */
import type { JSX } from 'preact';
import { TEMP_FXS, type Fx, type LightState, type MusicProfile, type Profile } from '../api/types';
import { t } from '../i18n';
import { effSpeed, fxFrame, hex, lift, liveTemp, rgb, RM, sc, type RGB } from '../lib/fx';
import { fxName } from '../lib/format';
import { pv, st } from '../store';
import { LightPreview } from './LedStrip';

/* The node order in the DOM, which is the focus and reading order: the spine order, with the Paused and Error branches right after
 * Printing. The phone spine reads in this order. The wide row places the branches under Printing, so its focus runs along the row
 * to Printing, down the fork to Paused and Error, then back up to Finished. */
const NODE_ORDER: readonly LightState[] = ['idle', 'preparing', 'heating', 'printing', 'paused', 'error', 'finished'];

/* The effects that dim the whole light to black in part of their cycle. A small preview of them keeps a brightness floor. */
const DARK_FXS: readonly Fx[] = ['breathing', 'strobe'];
/* The preview brightness floor of a dark-phase effect, as a share of the profile color. */
const FLOOR = 0.25;
/* The effects whose hue does not come from the profile color. Their chip swatch shows a hue wheel. */
const HUE_FXS: readonly Fx[] = ['color_cycle', 'rainbow', 'rainbow_chase'];
/* The swatch of an effect in HUE_FXS: a fixed hue wheel. */
const HUE_WHEEL = 'conic-gradient(#f33,#fd3,#3f6,#3df,#36f,#f3f,#f33)';

/* Branch lines: a side branch on phones, a fork on wide panels. */
const FORK = (
  <>
    <svg class="fork narrow" viewBox="0 0 100 100" preserveAspectRatio="none" aria-hidden="true"><path d="M0 25H100M50 25V75H100" /></svg>
    <svg class="fork wide" viewBox="0 0 100 100" preserveAspectRatio="none" aria-hidden="true"><path d="M50 0V50M25 50H75M25 50V100M75 50V100" /></svg>
  </>
);

/* Returns the profile that the node of a state previews: the state profile, or for the Idle node in Music mode a pulse in the
 * music color that stands for the sound. The Customize printer lights editor previews the same profile. */
export function nodeProfile(id: LightState, prof: Record<LightState, Profile>, music?: MusicProfile): Profile {
  /* mu: the music profile when this is the Idle node in Music mode. */
  const mu = id === 'idle' ? music : undefined;
  return mu ? { effect: 'breathing', color: mu.color, brightness: mu.brightness, speed: 70, speed_fan: false, fill: false, rest: '#000000' } : prof[id];
}

/* Returns the small-preview animation of a profile for a LED count, at the speed the bar would use with the live part-cooling fan
 * and the live temperatures, with progress pct (or -1). The lifecycle nodes, the theme cards, and the editor previews share it.
 * With reduced motion, Breathing stills at its peak (position 0.5) and Strobe in its on phase (position 0), so neither light reads
 * as off. While it moves, Breathing and Strobe keep a floor of 25% of the profile color on their lit LEDs, so the dark part of
 * the cycle does not read as off in a small preview. The Beacon drawing does not use it and stays faithful to the device. */
export function previewFrame(c: Profile, pct: number): (tm: number, pos: (speed: number, fx?: Fx) => number, n: number) => RGB[] {
  /* base: the profile color; fl: the floor color, or null for a profile without a dark phase or at brightness 0, which is off on
   * purpose. */
  const base = hex(c.color || '#ffffff');
  const fl: RGB | null = DARK_FXS.includes(c.effect) && c.brightness > 0
    ? [base[0] * FLOOR, base[1] * FLOOR, base[2] * FLOOR].map(Math.round) as RGB
    : null;
  return (tm, pos, n) => {
    /* pr: the printer state, read on each tick. */
    const pr = st.peek()?.printer;
    /* fan: the part-cooling fan percent, which only a live link reports. */
    const fan = pr?.link === 'live' ? pr.fan : null;
    /* still: the reduced-motion position that shows the light on, or undefined for the effects that are on at any position. */
    const still = !RM.matches ? undefined : c.effect === 'breathing' ? 0.5 : c.effect === 'strobe' ? 0 : undefined;
    /* x: the effect position: the still position, or the speed clock position. */
    const x = still ?? pos(effSpeed(c, fan), c.effect);
    /* f: the frame as the device renders it. */
    const f = fxFrame(c, tm, n, pct, x, liveTemp(pr));
    if (!fl) return f;
    /* lit: the LED count before the progress rest color, which keeps its own color. */
    const lit = c.fill && pct >= 0 && !TEMP_FXS.includes(c.effect) ? Math.round(n * pct / 100) : n;
    return f.map((col, i) => (i < lit ? [Math.max(col[0], fl[0]), Math.max(col[1], fl[1]), Math.max(col[2], fl[2])] : col));
  };
}

/* Returns the small-preview animation of a state profile (previewFrame). Printing shows a 60% progress fill. */
export function nodeFrame(id: LightState, c: Profile): (tm: number, pos: (speed: number, fx?: Fx) => number, n: number) => RGB[] {
  return previewFrame(c, id === 'printing' ? 60 : -1);
}

/* Returns the CSS background of the still LED swatch of a profile: the main color at the device brightness, lifted as the drawn
 * device lifts it, a hue wheel for an effect that ignores the color, or an off LED at brightness 0. */
export function swatch(c: Profile): string {
  if (c.brightness <= 0) return '#050505';
  if (HUE_FXS.includes(c.effect)) return HUE_WHEEL;
  return rgb(lift([sc(hex(c.color || '#ffffff'), 0.3 + 0.7 * c.brightness / 100)])[0]);
}

/* The compact state picker of Customize printer lights below a 592px panel: one row of seven chips in NODE_ORDER, each with a still
 * LED swatch of the state light and the state name. A chip is a pressed button that only picks the shown editor; it saves nothing.
 * music turns the Idle chip into Music mode; now marks the current state with the Now tag. */
export function StateChips({ prof, music, now, sel, onPick }: {
  prof: Record<LightState, Profile>;
  music?: MusicProfile;
  now: LightState | '';
  sel: LightState;
  onPick: (s: LightState) => void;
}): JSX.Element {
  return (
    <div class="chips" id="lifeChips" role="group" aria-label={t('life_pick')}>
      {NODE_ORDER.map(id => {
        /* name: the shown state name, Music mode for the Idle chip in Music mode. */
        const name = id === 'idle' && music ? t('life_music') : t(`st_${id}`);
        return (
          <button key={id} type="button" class="chip" data-chip={id} aria-pressed={sel === id} onClick={() => onPick(id)}>
            <i class="sw" style={{ '--c': swatch(nodeProfile(id, prof, music)) }} aria-hidden="true" />
            <b>{name}</b>
            {/* The hidden branch note, as on the diagram nodes, so a branch chip reads "Paused (can happen while printing)". */}
            {id === 'paused' || id === 'error' ? <span class="vh">{t('life_branch')}</span> : null}
            {now === id ? <span class="nowtag">{t('now')}</span> : null}
          </button>
        );
      })}
    </div>
  );
}

/* One lifecycle node. pick renders a button that calls onPick. Without pick, edit renders a link to Customize printer lights that
 * calls edit first. music turns the Idle node into Music mode. */
function Node({ id, prof, music, now, pick, sel, onPick, edit, pct }: {
  id: LightState;
  prof: Record<LightState, Profile>;
  music?: MusicProfile;
  now: LightState | '';
  pick?: boolean;
  sel?: LightState;
  onPick?: (s: LightState) => void;
  edit?: (s: LightState) => void;
  pct: number;
}) {
  /* mu: the music profile when this is the Idle node in Music mode; c: the previewed profile (nodeProfile); isNow: true for the
   * current state; pinned: a preview runs for it; prog: the progress fill markup. */
  const mu = id === 'idle' ? music : undefined;
  const c = nodeProfile(id, prof, music);
  const isNow = now === id;
  const pinned = pv.value?.state === id;
  const prog = id === 'printing' && pct >= 0 ? <span class="prog" style={{ '--p': `${pct}%` }} aria-hidden="true" /> : null;
  /* frame: the preview animation for this state and its LED count (nodeFrame). */
  const frame = nodeFrame(id, c);
  /* name: the shown state name; cls: the node classes, shared by the button, the link, and the list item. */
  const name = mu ? t('life_music') : t(`st_${id}`);
  const cls = `node${isNow ? ' now' : ''}${pinned ? ' pinned' : ''}`;
  /* inner: the node content, shared by the button, the link, and the list item. */
  const inner = (
    <>
      <span class="nh">
        <b>{name}</b>
        {/* The hidden branch note for screen readers. It is a separate flex item, so the accessible name gets a space before it; life_branch is a parenthetical, so "Paused (can happen while printing)" reads correctly. */}
        {id === 'paused' || id === 'error' ? <span class="vh">{t('life_branch')}</span> : null}
        {isNow ? <span class="nowtag">{t('now')}</span> : null}
      </span>
      <LightPreview class="ringnode" frame={frame} />
      <small data-sum={id}>{`${mu ? t(`mfx_${mu.effect}`) : fxName(c.effect)} · ${c.brightness}%`}</small>
      {prog}
    </>
  );
  if (pick) return <button type="button" class={cls} data-node={id} aria-pressed={sel === id} onClick={() => onPick?.(id)}>{inner}</button>;
  /* The link name replaces the content for screen readers, so the current state stays announced through aria-current. */
  if (edit) {
    return (
      <a class={cls} href="#plights" data-node={id} aria-label={t('life_edit', name)} aria-current={isNow ? 'true' : undefined} onClick={() => edit(id)}>
        {inner}
      </a>
    );
  }
  return <div class={cls} data-node={id} role="listitem" aria-current={isNow ? 'true' : undefined}>{inner}</div>;
}

/* The branch lines and all seven lifecycle nodes in NODE_ORDER. edit makes the nodes links; the container then needs a group role,
 * not a list. */
export function Lifecycle(props: {
  prof: Record<LightState, Profile>;
  music?: MusicProfile;
  now?: LightState | '';
  pick?: boolean;
  sel?: LightState;
  onPick?: (s: LightState) => void;
  edit?: (s: LightState) => void;
  pct?: number;
}): JSX.Element {
  return (
    <>
      {FORK}
      {NODE_ORDER.map(id => <Node key={id} id={id} prof={props.prof} music={props.music} now={props.now ?? ''} pick={props.pick} sel={props.sel} onPick={props.onPick} edit={props.edit} pct={props.pct ?? -1} />)}
    </>
  );
}
