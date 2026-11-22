// SPDX-FileCopyrightText: 2026 Jonathan Bradshaw
// SPDX-License-Identifier: GPL-3.0-or-later
/* A light on/off switch that saves at once and reverts when the device refuses. */
import type { JSX } from 'preact';
import { cmd } from '../api/http';
import { t } from '../i18n';
import { st } from '../store';
import { toast } from './Toast';

/* The switch for the light bar. Both pages that show it use this one, so both follow the state document.
 * label names the switch; the default is "Light bar on". */
export function PowerSwitch({ label }: { label?: string } = {}): JSX.Element {
  return (
    <input
      type="checkbox"
      role="switch"
      aria-label={label ?? t('light_bar_on')}
      checked={st.value?.light.power ?? false}
      onChange={async e => {
        /* el: the input, which reverts when the command fails. */
        const el = e.currentTarget;
        try {
          await cmd('power', { on: el.checked });
        } catch (err) {
          el.checked = !el.checked;
          toast((err as Error).message);
        }
      }}
    />
  );
}
