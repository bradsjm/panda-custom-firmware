// SPDX-FileCopyrightText: 2026 Jonathan Bradshaw
// SPDX-License-Identifier: GPL-3.0-or-later
/* The Stop action of a device preview or a color test, and the pill that names a running preview or test with its Stop. The Beacon
 * band and the Status console show the pill, and the Now showing row of Lights shows the button alone. */
import type { JSX } from 'preact';
import { useState } from 'preact/hooks';
import { cmd } from '../api/http';
import { t } from '../i18n';
import { square } from '../icons';
import { nowShowing } from '../lib/now';
import { otaRun, pvLeft, reach, st } from '../store';
import { Icon } from './Icon';
import { toast } from './Toast';

/* Stop for the running preview or color test. A command runs once at a time, and the button is off while the device does not answer
 * or updates. id: the element id; row: true draws the small row button with its icon, else the bare pill button. */
export function StopButton({ id, row }: { id: string; row?: boolean }): JSX.Element {
  /* busy: true while the command runs. */
  const [busy, setBusy] = useState(false);
  return (
    <button
      type="button"
      id={id}
      class={row ? 'btn sm' : undefined}
      disabled={busy || !reach.value || otaRun.value}
      onClick={async () => {
        setBusy(true);
        try {
          await cmd('preview_stop');
        } catch (e) {
          toast((e as Error).message);
        }
        setBusy(false);
      }}
    >
      {row ? <><Icon i={square} /><span>{t('stop')}</span></> : t('stop')}
    </button>
  );
}

/* The pill of the override that shows now: the previewed state with its seconds left, or the color test, each with Stop. It draws
 * nothing for another light. id: the prefix of the element ids. */
export function OverridePill({ id }: { id: string }): JSX.Element | null {
  /* kind: the kind of the shown light; p: the running preview. */
  const kind = nowShowing.value?.kind, p = st.value?.light.preview;
  if (kind !== 'test' && !(kind === 'preview' && p)) return null;
  return (
    <span class="pinpill" id={`${id}Pill`}>
      <span id={`${id}Txt`}>{kind === 'preview' && p ? t('cap_preview', t(`st_${p.state}`), pvLeft.value) : t('cap_test')}</span>
      <StopButton id={`${id}Stop`} />
    </span>
  );
}
