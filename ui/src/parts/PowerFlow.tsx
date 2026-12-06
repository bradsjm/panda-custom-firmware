// SPDX-FileCopyrightText: 2026 Jonathan Bradshaw
// SPDX-License-Identifier: GPL-3.0-or-later
/* The energy flow map of the Power page: Mains with its voltage and frequency, the PWR hub with the status light in words, and the
 * three outputs, joined by wires. Power build only.
 * Contract: a wire is lit while its output is energized and flows while it carries the metered AC load (flowWires); the AC output
 * and USB1 nodes are the switches, and they show only the reported state: a press never flips a node before the next state document.
 * USB1 refuses a press while it follows the AC output or while its command runs. The caller owns the commands and their result lines.
 * A switch node draws a small toggle in place of its icon, so it reads as a switch without a hover cue; the whole tile stays the touch
 * target. */
import type { JSX } from 'preact';
import { t } from '../i18n';
import type { PowerSnap } from '../api/types';
import { cable, loaderCircle, zap } from '../icons';
import { flowWires, fmtVal, indLabel, indShown } from '../lib/power';
import { otaRun, productName, reach } from '../store';
import { Icon } from './Icon';

/* The toggle cue of a switch node, or the spinner while its command runs. Both fill one 20px slot, so the tile does not move. The
 * toggle repeats aria-checked of its node, so it is hidden from screen readers. busy: true while the command of the node runs. */
function Cue({ busy }: { busy: boolean }): JSX.Element {
  return busy ? <Icon i={loaderCircle} spin /> : <i class="fsw" aria-hidden="true" />;
}

/* The energy flow map. p: the power snapshot; busy: the running command keys of the caller (relay, usb); onRelay and onUsb: switch
 * the AC output and USB1 to the opposite of the reported state. */
export function PowerFlow({ p, busy, onRelay, onUsb }: {
  p: PowerSnap;
  busy: Record<string, boolean>;
  onRelay: () => void;
  onUsb: () => void;
}): JSX.Element {
  /* w: the wire states; ind: the shown status light; M: the meter; usbOff: true while USB1 refuses a press. */
  const w = flowWires(p.relay, p.usb1, p.meter.valid, p.meter.power_w);
  const ind = indShown(p.indicator, otaRun.value);
  /* indText: the words of the shown light, or '' when the page states the light elsewhere. */
  const indText = ind === undefined ? '' : indLabel(ind);
  const M = p.meter;
  const usbOff = p.usb1_follow || !!busy.usb;
  /* mains: the voltage and frequency of the Mains node, or the unavailable word without both readings. */
  const mains = M.voltage_v !== null && M.frequency_hz !== null ? `${fmtVal(M.voltage_v, 1, 'V')} · ${fmtVal(M.frequency_hz, 1, 'Hz')}` : t('unavail');
  return (
    <div class="pflow" role="group" aria-label={t('pw_outputs')} data-stale={reach.value ? undefined : ''}>
      <div class="fnode fin"><Icon i={zap} /><b>{t('pw_mains')}</b><small>{mains}</small></div>
      <i class="wire" data-w={w.mains} aria-hidden="true" />
      {/* The hub names the device and shows its status light. The words name only a light that the page states nowhere else, so
        * color is never the only channel (lib/power.ts indLabel); the offline notice states a lost device. A firmware without
        * power.indicator reports no light. */}
      <div class="fnode fhub">
        <b>{productName.value}</b>
        {!reach.value
          ? <i class="bdot" data-off="" aria-hidden="true" />
          : ind === undefined ? null : <><i class="bdot" data-ind={ind} aria-hidden="true" />{indText ? <small>{indText}</small> : null}</>}
      </div>
      <i class="wire" data-w={w.mains} aria-hidden="true" />
      <div class="fouts">
        <div class="forow">
          <i class="wire" data-w={w.ac} aria-hidden="true" />
          <button
            type="button"
            class="fnode"
            role="switch"
            id="pwRelay"
            aria-checked={p.relay}
            aria-labelledby="pwRelL"
            aria-busy={busy.relay ? 'true' : undefined}
            aria-disabled={busy.relay ? 'true' : undefined}
            onClick={() => { if (!busy.relay) onRelay(); }}
          >
            <Cue busy={!!busy.relay} />
            <b id="pwRelL">{t('pw_ac')}</b>
            {/* The state word repeats aria-checked, so it stays silent; during a lockout it names the trip instead. */}
            <small aria-hidden="true">{p.protect.lockout ? t('pr_tripped') : t(p.relay ? 'on' : 'off')}</small>
          </button>
        </div>
        <div class="forow">
          <i class="wire" data-w={w.usb1} aria-hidden="true" />
          <button
            type="button"
            class="fnode"
            role="switch"
            id="pwUsb"
            aria-checked={p.usb1}
            aria-labelledby="pwUsbL"
            aria-describedby={p.usb1_follow ? 'pwUsbS' : undefined}
            aria-busy={busy.usb ? 'true' : undefined}
            aria-disabled={usbOff ? 'true' : undefined}
            onClick={() => { if (!usbOff) onUsb(); }}
          >
            <Cue busy={!!busy.usb} />
            <b id="pwUsbL">{t('pw_usb1')}</b>
            {/* While USB1 follows the AC output, the word also describes the switch, so a screen reader says why a press does nothing. */}
            <small id="pwUsbS" aria-hidden="true">{p.usb1_follow ? t('pw_follows') : t(p.usb1 ? 'on' : 'off')}</small>
          </button>
        </div>
        <div class="forow">
          <i class="wire" data-w="on" aria-hidden="true" />
          <div class="fnode"><Icon i={cable} /><b>{t('pw_usb2')}</b><small>{t('pw_always_on')}</small></div>
        </div>
      </div>
    </div>
  );
}
