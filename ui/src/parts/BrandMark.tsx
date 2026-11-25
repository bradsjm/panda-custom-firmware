// SPDX-FileCopyrightText: 2026 Jonathan Bradshaw
// SPDX-License-Identifier: GPL-3.0-or-later
/* The family mark of the header brand: the family icon, then the device light dot. The light dot takes the Beacon glow, the power
 * dot mirrors the PWR status LED from power.indicator, and the heater dot mirrors the Power key LED. Without a state document the
 * dot is a hollow ring. Only the power mark has a name, because the power page draws no other copy of its LED: the icon and the dot
 * form one button whose name and tooltip state the light, and a tap or Enter shows the same text in a toast, so touch and keyboard
 * users can read it without a hover tooltip.
 * Each family bundle keeps only its own branch: __PD_FAMILY__ drops the others at build time. */
import type { JSX } from 'preact';
import { t } from '../i18n';
import { flame, lightbulb, power } from '../icons';
import { indLabel } from '../lib/power';
import { family, heaterState, otaRun, powerState, reach } from '../store';
import { Icon } from './Icon';
import { toast } from './Toast';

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
    /* up: true while this page runs a firmware update, from the upload until the device answers after the restart. The device
     * sends no state document during the upload and restarts after it, so the live link can fail meanwhile; the page then shows the
     * update pulse itself, even without a state. ind: the shown light; only a trip and an alert outrank the update in the firmware
     * priority (pwr_indicator_logic.c), so they stay. shown: a light is known; label: the name of the shown light. */
    const up = otaRun.value;
    const ind = up && p.indicator !== 'trip' && p.indicator !== 'alert' ? 'ota' : p.indicator;
    /* A firmware without power.indicator, such as an older image that Boot previous firmware started under this open page, reports
     * no light: the mark shows the icon alone, because the device answers and the hollow ring would say that it does not. */
    if ((on || up) && ind === undefined) return <Icon i={power} />;
    const shown = (on || up) && ind !== undefined;
    const label = shown ? indLabel(ind, p.protect.alerts) : t('ind_unknown');
    return (
      <button type="button" class="bmark" aria-label={label} title={label} onClick={() => toast(label)}>
        <Icon i={power} />
        {shown ? <i class="bdot" data-ind={ind} aria-hidden="true" /> : <OffDot />}
      </button>
    );
  }
  if (__PD_FAMILY__ === 'heater' && fam === 'heater') {
    /* h: the heater snapshot, absent before the first state document. */
    const h = heaterState.value?.heater;
    if (!h) return <Icon i={flame} />;
    return <><Icon i={flame} />{on ? <i class="led" aria-hidden="true" data-l={h.leds.power} style={{ '--c': '#FF5A4F' }} /> : <OffDot />}</>;
  }
  return null;
}
