// SPDX-FileCopyrightText: 2026 Jonathan Bradshaw
// SPDX-License-Identifier: GPL-3.0-or-later
/* The printer state previews and the state grid of Customize Printer lights (StateChips): the small-preview frames that the editor
 * previews, the effect tiles, the theme cards, and the custom color editor share, and the small moving sample of each state. With
 * Between prints Music, the Idle state reads Music mode and previews the music color. */
import type { JSX } from 'preact';
import { TEMP_FXS, type Fx, type LightState, type MusicProfile, type Profile } from '../api/types';
import { t } from '../i18n';
import { effSpeed, fxFrame, hex, liveTemp, RM, sampleHeat, type FxCtx, type RGB } from '../lib/fx';
import { features, st } from '../store';
import { LedStrip, LightPreview, type PreviewFrame } from './LedStrip';

/* The state order of the grid, which is the focus and reading order: the print lifecycle, with the Paused and Error branches right
 * after Printing. */
const NODE_ORDER: readonly LightState[] = ['idle', 'preparing', 'heating', 'printing', 'paused', 'error', 'finished'];

/* The effects that dim the whole light to black in part of their cycle. A small preview of them keeps a brightness floor. */
const DARK_FXS: readonly Fx[] = ['breathing', 'strobe'];
/* The preview brightness floor of a dark-phase effect, as a share of the profile color. */
const FLOOR = 0.25;
/* The LED count of the sample on a state tile of a bar product, as on the theme cards. */
const CHIP_LEDS = 10;

/* Returns the profile that a state previews: the state profile, or for the Idle node in Music mode a pulse in the
 * music color that stands for the sound. The Customize printer lights editor previews the same profile. */
export function nodeProfile(id: LightState, prof: Record<LightState, Profile>, music?: MusicProfile): Profile {
  /* mu: the music profile when this is the Idle node in Music mode. */
  const mu = id === 'idle' ? music : undefined;
  return mu ? { effect: 'breathing', color: mu.color, brightness: mu.brightness, speed: 70, speed_fan: false, fill: false, rest: '#000000' } : prof[id];
}

/* Returns the small-preview animation of a profile for a LED count, at the speed the bar would use with the live part-cooling fan
 * and the live temperatures, with progress pct (or -1). The effect tiles, the theme cards, and the editor previews share it.
 * at names the printer state of a theme effect and the theme of the logo. dual_heat always shows a sample warm-up here, because idle
 * heaters draw a dark light; the Beacon drawing shows the live readings.
 * With reduced motion, Breathing stills at its peak (position 0.5) and Strobe in its on phase (position 0), so neither light reads
 * as off. While it moves, Breathing and Strobe keep a floor of 25% of the profile color on their lit LEDs, so the dark part of
 * the cycle does not read as off in a small preview. The Beacon drawing does not use it and stays faithful to the device. */
export function previewFrame(c: Profile, pct: number, at?: Pick<FxCtx, 'state' | 'theme'>): PreviewFrame {
  /* base: the profile color; fl: the floor color, or null for a profile without a dark phase or at brightness 0, which is off on
   * purpose. */
  const base = hex(c.color || '#ffffff');
  const fl: RGB | null = DARK_FXS.includes(c.effect) && c.brightness > 0
    ? [base[0] * FLOOR, base[1] * FLOOR, base[2] * FLOOR].map(Math.round) as RGB
    : null;
  return (tm, pos, n, age, ring) => {
    /* pr: the printer state, read on each tick. */
    const pr = st.peek()?.printer;
    /* fan: the part-cooling fan percent, which only a live link reports. */
    const fan = pr?.link === 'live' ? pr.fan : null;
    /* still: the reduced-motion position that shows the light on, or undefined for the effects that are on at any position. */
    const still = !RM.matches ? undefined : c.effect === 'breathing' ? 0.5 : c.effect === 'strobe' ? 0 : undefined;
    /* x: the effect position: the still position, or the speed clock position. */
    const x = still ?? pos(effSpeed(c, fan), c.effect);
    /* f: the frame as the device renders it. */
    const f = fxFrame(c, tm, n, pct, x, c.effect === 'dual_heat' ? sampleHeat(RM.matches ? 8 : tm) : liveTemp(pr), { ...at, age, ring });
    if (!fl) return f;
    /* lit: the LED count before the progress rest color, which keeps its own color. */
    const lit = c.fill && pct >= 0 && !TEMP_FXS.includes(c.effect) ? Math.round(n * pct / 100) : n;
    return f.map((col, i) => (i < lit ? [Math.max(col[0], fl[0]), Math.max(col[1], fl[1]), Math.max(col[2], fl[2])] : col));
  };
}

/* Returns the small-preview animation of a state profile (previewFrame). Printing and Paused show 60% progress when their fill is on. */
export function nodeFrame(id: LightState, c: Profile): PreviewFrame {
  return previewFrame(c, id === 'printing' || id === 'paused' ? 60 : -1, { state: id });
}

/* The moving sample of a state light on its tile: a 10-LED strip, or a 28px ring on a ring product. Seven tiles show at once, so
 * Strobe stays in its on phase here. */
function ChipSample({ id, p }: { id: LightState; p: Profile }): JSX.Element {
  /* f: the animation of the state light. */
  const f = nodeFrame(id, p.effect === 'strobe' ? { ...p, effect: 'static' } : p);
  return features.value.ring
    ? <LightPreview class="ringst" frame={f} />
    : <LedStrip n={CHIP_LEDS} class="mini" frame={(tm, pos, age) => f(tm, pos, CHIP_LEDS, age)} />;
}

/* The state grid of Customize printer lights at every width: seven tiles in NODE_ORDER that wrap to the panel width, each with a
 * sample of the state light and the state name. A tile is a pressed button that only picks the shown editor; it saves
 * nothing. music turns the Idle tile into Music mode; now marks the current state with the Now tag. */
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
            <ChipSample id={id} p={nodeProfile(id, prof, music)} />
            <b>{name}</b>
            {/* The hidden branch note, so a branch tile reads "Paused (can happen while printing)". */}
            {id === 'paused' || id === 'error' ? <span class="vh">{t('life_branch')}</span> : null}
            {now === id ? <span class="nowtag">{t('now')}</span> : null}
          </button>
        );
      })}
    </div>
  );
}
