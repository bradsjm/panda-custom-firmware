// SPDX-FileCopyrightText: 2026 Jonathan Bradshaw
// SPDX-License-Identifier: GPL-3.0-or-later
/* The offline notice of a page without the Beacon band: shown while the device does not answer, with the age of the last state
 * document. The app shell shows it on the power and heater pages and on the light pages outside the band; the Heater page places it
 * in its own notice order. */
import type { JSX } from 'preact';
import { useEffect, useState } from 'preact/hooks';
import { t } from '../i18n';
import { triangleAlert } from '../icons';
import { fmtAgo } from '../lib/format';
import { reach, seenAt } from '../store';
import { Note } from './Note';

/* The offline notice, or nothing while the device answers. */
export function OfflineNote(): JSX.Element | null {
  /* setTick: re-renders the notice once per second, so the age counts up. */
  const [, setTick] = useState(0);
  /* off: true while the device does not answer. */
  const off = !reach.value;
  useEffect(() => {
    if (!off) return;
    /* id: the age timer. */
    const id = setInterval(() => setTick(n => n + 1), 1000);
    return () => clearInterval(id);
  }, [off]);
  if (!off) return null;
  /* at: the time of the last state document, 0 before the first one. */
  const at = seenAt.value;
  return <Note tone="warn" icon={triangleAlert} title={t('dev_off_t')} body={t('dev_off_p', fmtAgo(at ? Math.round((Date.now() - at) / 1000) : null))} />;
}
