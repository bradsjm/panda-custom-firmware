// SPDX-FileCopyrightText: 2026 Jonathan Bradshaw
// SPDX-License-Identifier: GPL-3.0-or-later
/* A password field with the show/hide eye button. */
import type { JSX, TargetedInputEvent } from 'preact';
import { useState } from 'preact/hooks';
import { t } from '../i18n';
import { eye, eyeOff } from '../icons';
import { Icon } from './Icon';

/* A password field. The eye button switches between hidden and plain text, and invalid marks the field. */
export function PasswordInput({ id, value, onInput, placeholder, autocomplete, describedBy, invalid }: {
  id: string;
  value: string;
  onInput: (v: string) => void;
  placeholder?: string;
  autocomplete?: string;
  describedBy?: string;
  invalid?: boolean;
}): JSX.Element {
  /* show: true while the text is visible; label: the eye button label. */
  const [show, setShow] = useState(false);
  const label = t(show ? 'pw_hide' : 'pw_show');
  /* shared: the input attributes, apart from the type. */
  const shared = {
    id,
    value,
    placeholder,
    autocomplete,
    'aria-describedby': describedBy,
    'aria-invalid': invalid ? ('true' as const) : undefined,
    onInput: (e: TargetedInputEvent<HTMLInputElement>) => onInput(e.currentTarget.value),
  };
  return (
    <span class="pw">
      {show ? <input type="text" {...shared} /> : <input type="password" {...shared} />}
      <button type="button" class="iconbtn" onClick={() => setShow(!show)} aria-label={label} title={label} aria-pressed={show}>
        <Icon i={show ? eyeOff : eye} />
      </button>
    </span>
  );
}
