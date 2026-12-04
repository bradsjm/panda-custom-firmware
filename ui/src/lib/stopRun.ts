// SPDX-FileCopyrightText: 2026 Jonathan Bradshaw
// SPDX-License-Identifier: GPL-3.0-or-later
/* The command runner of the header stop buttons: Emergency off of a power product (PowerStop.tsx) and Turn off of a heater
 * product (HeaterStop in HeaterBits.tsx). Owner: those two buttons. Contract: one command at a time; a 202 answer and a failure
 * show in a toast; the state is read again after the answer or the failure, because an output can already have changed. */
import { useState } from 'preact/hooks';
import { t } from '../i18n';
import { cmd, loadState } from '../api/http';
import { toast } from '../parts/Toast';

/* Returns the busy flag of the stop command and the function that sends it with the given body. */
export function useStopRun(name: string, body?: Record<string, unknown>): { busy: boolean; run: () => Promise<void> } {
  /* busy: true while the command runs. */
  const [busy, setBusy] = useState(false);
  /* Sends the command once, then reads the state again. */
  const run = async (): Promise<void> => {
    setBusy(true);
    try {
      /* r: the command answer; pending means accepted, with the result in the next state. */
      const r = await cmd(name, body);
      if (r.pending) toast(t('cmd_pending'));
    } catch (e) {
      toast((e as Error).message);
    }
    await loadState().catch(() => undefined);
    setBusy(false);
  };
  return { busy, run };
}
