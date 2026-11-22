// SPDX-FileCopyrightText: 2026 Jonathan Bradshaw
// SPDX-License-Identifier: GPL-3.0-or-later
/* The save line under a settings form: a primary Save, a Discard or Reload that shows while a change waits, the unsaved hint, and extras. */
import type { ComponentChildren, JSX } from 'preact';
import { t, type Key } from '../i18n';
import { loaderCircle, refreshCw, save, undo2 } from '../icons';
import { Icon } from './Icon';

/* The save line. Every settings form on the Device settings, Home Assistant, and Power pages uses it, so each Save looks the same.
 * id: the prefix of the button ids (`<id>Save`, `<id>Discard`); changed: true while a change waits, which enables Save and shows
 * Discard and the hint; busy: true while the save runs; onSave: the click action, or absent for a submit button of the enclosing
 * form; disabled: true while another action of the form runs, which also blocks Save; hint: the key of the unsaved hint;
 * moved: true when the saved values changed elsewhere during an edit, which turns the hint into the warning "Changed elsewhere"
 * and replaces Discard with Reload, which also calls onDiscard; children: more items after the hint, such as a status line or a
 * consequence hint. */
export function SaveLine({ id, changed, busy = false, disabled = false, onSave, onDiscard, hint = 'unsaved', moved = false, children }: {
  id: string;
  changed: boolean;
  busy?: boolean;
  disabled?: boolean;
  onSave?: () => void;
  onDiscard: () => void;
  hint?: Key;
  moved?: boolean;
  children?: ComponentChildren;
}): JSX.Element {
  /* stale: true while a change waits on saved values that changed elsewhere. */
  const stale = changed && moved;
  return (
    <div class="btns topline" data-moved={stale ? '' : undefined}>
      <button
        class="btn primary"
        type={onSave ? 'button' : 'submit'}
        id={`${id}Save`}
        disabled={busy || disabled || !changed}
        onClick={onSave}
      >
        <Icon i={busy ? loaderCircle : save} spin={busy} /><span>{t(busy ? 'saving' : 'save')}</span>
      </button>
      {changed && !busy
        ? <button class="btn" type="button" id={`${id}Discard`} onClick={onDiscard}><Icon i={stale ? refreshCw : undo2} /><span>{t(stale ? 'reload' : 'discard')}</span></button>
        : null}
      {changed ? <span class="hint">{t(stale ? 'moved_elsewhere' : hint)}</span> : null}
      {children}
    </div>
  );
}
