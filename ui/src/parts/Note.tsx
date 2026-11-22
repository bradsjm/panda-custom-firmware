// SPDX-FileCopyrightText: 2026 Jonathan Bradshaw
// SPDX-License-Identifier: GPL-3.0-or-later
/* A note box with a tone, an icon, a title, and optional body text, and the What to check disclosure of failure states. */
import type { ComponentChildren, JSX } from 'preact';
import { t } from '../i18n';
import { Icon } from './Icon';

/* One tone of a note box. */
type Tone = 'ok' | 'info' | 'warn' | 'bad';

/* A note box. The role is alert for bad and warn, and status for the other tones. */
export function Note({ tone, icon, title, body, children }: {
  tone: Tone;
  icon: string;
  title: string;
  body?: string;
  children?: ComponentChildren;
}): JSX.Element {
  return (
    <div class={`note ${tone}`} role={tone === 'bad' || tone === 'warn' ? 'alert' : 'status'}>
      <Icon i={icon} />
      <div>
        <p><b>{title}</b></p>
        {body ? <p>{body}</p> : null}
        {children}
      </div>
    </div>
  );
}

/* A native What to check disclosure with a short list of checks in the hint register, for a failure note or form.
 * It starts collapsed, so the failure text and its action stay first. items: the check sentences; empty strings are left out. */
export function Checks({ items }: { items: string[] }): JSX.Element {
  return (
    <details class="how">
      <summary>{t('chk_t')}</summary>
      <ul>{items.filter(Boolean).map(s => <li key={s}>{s}</li>)}</ul>
    </details>
  );
}
