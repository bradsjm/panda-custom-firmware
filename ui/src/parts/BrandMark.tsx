// SPDX-FileCopyrightText: 2026 Jonathan Bradshaw
// SPDX-License-Identifier: GPL-3.0-or-later
/* The family mark of the header brand: the family icon, then the device light dot. The light dot takes the Beacon glow, the power
 * dot mirrors the PWR status LED from power.indicator, and the heater dot mirrors the light of the active mode key (not the red
 * Power key light, which would read as an error). Without a state document the dot is a hollow ring. The mark is decoration: the hub of the Power energy flow map states the status light in words.
 * Each family bundle keeps only its own branch: __PD_FAMILY__ drops the others at build time. */
import type { JSX } from 'preact';
import { flame, lightbulb, power } from '../icons';
import { indShown } from '../lib/power';
import { family, heaterState, otaRun, powerState, reach } from '../store';
import { Icon } from './Icon';

/* The key LED colors of the heater modes, as on the panel of the unit (owner bench test 2026-11-21): Auto green, On yellow, Dry blue. */
const MODE_LED = { auto: '#3DDC84', on: '#FFD43B', dry: '#4DABF7' } as const;

/* The hollow dot of a page without a current state document. */
const OffDot = (): JSX.Element => <i class="bdot" data-off="" aria-hidden="true" />;

/* The family icon and the device light dot, or nothing while the family is loading or unsupported. */
export function BrandMark(): JSX.Element | null {
  /* fam: the resolved family; on: true while the device answers. */
  const fam = family.value, on = reach.value;
  if (__PD_FAMILY__ === 'light' && fam === 'light') {
    return <><Icon i={lightbulb} />{on ? <i class="bdot glow" aria-hidden="true" /> : <OffDot />}</>;
  }
  if (__PD_FAMILY__ === 'power' && fam === 'power') {
    /* p: the power snapshot, absent before the first state document. */
    const p = powerState.value?.power;
    if (!p) return <Icon i={power} />;
    /* up: true while this page runs a firmware update, from the upload until the device answers after the restart, so the live link
     * can fail meanwhile and the update pulse still shows (indShown). ind: the shown light. */
    const up = otaRun.value;
    const ind = indShown(p.indicator, up);
    /* A firmware without power.indicator, such as an older image that Boot previous firmware started under this open page, reports
     * no light: the mark shows the icon alone, because the device answers and the hollow ring would say that it does not. */
    if ((on || up) && ind === undefined) return <Icon i={power} />;
    return <><Icon i={power} />{(on || up) && ind !== undefined ? <i class="bdot" data-ind={ind} aria-hidden="true" /> : <OffDot />}</>;
  }
  if (__PD_FAMILY__ === 'heater' && fam === 'heater') {
    /* h: the heater snapshot, absent before the first state document. */
    const h = heaterState.value?.heater;
    if (!h) return <Icon i={flame} />;
    /* The dot is unlit while the unit is off; otherwise it shows the active mode key light, steady or blinking as the key does. */
    return <><Icon i={flame} />{on ? <i class="led" aria-hidden="true" data-l={h.mode === 'off' ? 'off' : h.leds[h.mode]} style={{ '--c': h.mode === 'off' ? undefined : MODE_LED[h.mode] }} /> : <OffDot />}</>;
  }
  return null;
}
