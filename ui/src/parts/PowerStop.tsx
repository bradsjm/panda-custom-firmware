// SPDX-FileCopyrightText: 2026 Jonathan Bradshaw
// SPDX-License-Identifier: GPL-3.0-or-later
/* The Emergency off action of the power header, on every screen of a power product. Power build only.
 * Contract: the first press arms it for 3 s and asks screen reader users to press again; a second press inside that time sends
 * protect_trip, which switches the AC output off and latches a lockout (products/pwr/API.md). Blur, Escape, or the timeout disarms
 * it, so a stray tap does nothing. It is disabled while the lockout already holds the AC output off, and while its command runs.
 * The result shows from the next state: the trip note and the flow map; a 202 answer and a failure show in a toast. */
import type { JSX } from 'preact';
import { useEffect, useRef, useState } from 'preact/hooks';
import { t } from '../i18n';
import { cmd, loadState } from '../api/http';
import { octagonX } from '../icons';
import { powerState } from '../store';
import { Icon } from './Icon';
import { toast } from './Toast';

/* The time in milliseconds that the first press keeps Emergency off armed. */
const ARM_MS = 3000;

/* The header Emergency off button, or nothing before the first power state document. */
export function PowerStop(): JSX.Element | null {
  /* armed: true from the first press until the second press, a disarm, or the timeout; busy: true while protect_trip runs. */
  const [armed, setArmed] = useState(false);
  const [busy, setBusy] = useState(false);
  /* timer: the disarm timeout of the armed state, or 0. */
  const timer = useRef(0);
  useEffect(() => () => clearTimeout(timer.current), []);
  /* p: the power snapshot; locked: the lockout already holds the AC output off, so the stop has nothing to do. */
  const p = powerState.value?.power;
  const locked = !!p?.protect.lockout;
  /* Leaves the armed state. */
  const disarm = (): void => {
    clearTimeout(timer.current);
    timer.current = 0;
    setArmed(false);
  };
  /* A lockout that arrives while the stop is armed, such as an automatic trip, disarms it, so it never asks for a second press. */
  useEffect(() => {
    if (locked) disarm();
  }, [locked]);
  if (!p) return null;
  /* Arms on the first press and sends protect_trip on the second. The state is read again after the answer or a failure. */
  const press = async (): Promise<void> => {
    if (locked || busy) return;
    if (!armed) {
      setArmed(true);
      timer.current = window.setTimeout(disarm, ARM_MS);
      return;
    }
    disarm();
    setBusy(true);
    try {
      /* r: the command answer; pending means accepted, with the result in the next state. */
      const r = await cmd('protect_trip');
      if (r.pending) toast(t('cmd_pending'));
    } catch (e) {
      toast((e as Error).message);
    }
    await loadState().catch(() => undefined);
    setBusy(false);
  };
  return (
    <>
      <button
        type="button"
        class="estop"
        data-armed={armed ? '' : undefined}
        aria-disabled={locked || busy ? 'true' : undefined}
        aria-describedby="estopH"
        onClick={() => void press()}
        onBlur={disarm}
        onKeyDown={e => { if (e.key === 'Escape') disarm(); }}
      >
        <Icon i={octagonX} /><span>{t(armed ? 'pr_off_again' : 'pr_off')}</span>
      </button>
      {/* The description states what the stop does and that it takes two presses; the assertive region speaks the armed prompt once. */}
      <span class="vh" id="estopH">{t('pr_off_h')}</span>
      <span class="vh" aria-live="assertive">{armed ? t('pr_off_say') : ''}</span>
    </>
  );
}
