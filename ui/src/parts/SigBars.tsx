// SPDX-FileCopyrightText: 2026 Jonathan Bradshaw
// SPDX-License-Identifier: GPL-3.0-or-later
/* Signal bars for a Wi-Fi RSSI value. */
import type { JSX } from 'preact';
import { t } from '../i18n';
import { bars } from '../lib/format';

/* Four signal bars, with the first bars(rssi) lit. */
export function SigBars({ rssi }: { rssi: number }): JSX.Element {
  /* k: the number of lit bars. */
  const k = bars(rssi);
  return (
    <span class="sig" role="img" aria-label={t('signal', k)}>
      {[1, 2, 3, 4].map(i => <i key={i} class={i <= k ? 'on' : ''} />)}
    </span>
  );
}
