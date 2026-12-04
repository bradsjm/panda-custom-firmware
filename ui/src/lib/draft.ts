// SPDX-FileCopyrightText: 2026 Jonathan Bradshaw
// SPDX-License-Identifier: GPL-3.0-or-later
/* The unsaved edits of the settings forms. The app renders only the active screen, so a form unmounts on a tab switch; its edits
 * wait here by form key until the form shows again. Owner: the forms that call useDraft. Contract: a draft holds only the edits
 * and the saved values that they started from; the caller supplies the current saved values on each call. */
import { signal, type Signal } from '@preact/signals';

/* One held draft: the saved values as JSON text when the edit started, and the edited values. */
interface Held {
  /* The saved values as JSON text when the first edit started. */
  b: string;
  /* The edited values. */
  d: unknown;
}

/* The held drafts by form key. Each key has its own signal, so an edit renders only the forms that read that key. A key holds a
 * draft only while its edits differ from the saved values that they started from and from the current saved values; otherwise
 * it holds null. */
const held = new Map<string, Signal<Held | null>>();

/* The draft of one form: the values to show, its flags, and its actions. */
export interface Draft<T> {
  /* The values to show: the edits while the draft is dirty, else the saved values. */
  d: T;
  /* True while a draft is held: its edits differ from the saved values that they started from and from the current saved values. */
  dirty: boolean;
  /* True when the saved values changed elsewhere during an edit. */
  moved: boolean;
  /* Changes some edited values. Edits that return to the saved values drop the draft. */
  set: (p: Partial<T>) => void;
  /* Drops the edits, so the form shows the current saved values. A form calls it on Discard and after a successful save. */
  reset: () => void;
}

/* Returns the draft of the form with this key. Read in a component render, it subscribes the component to the draft. It holds no
 * hook state, so a form can call it conditionally, and the edits outlive the component. */
export function useDraft<T extends object>(key: string, saved: T): Draft<T> {
  /* slot: the signal of this key, made on the first call. */
  let slot = held.get(key);
  if (!slot) held.set(key, (slot = signal<Held | null>(null)));
  const s = slot;
  /* k: the current saved values as text; h: the held draft. */
  const k = JSON.stringify(saved);
  let h = s.value;
  /* Saved values that already hold the edits, as after a save elsewhere of the same values, drop the draft. A later change of the
   * saved values then shows them, and the old edits do not come back as a change. */
  if (h && JSON.stringify(h.d) === k) {
    s.value = null;
    h = null;
  }
  /* dirty: a draft is held; set never holds edits equal to the saved values that they started from. */
  const dirty = h !== null;
  return {
    d: h ? (h.d as T) : saved,
    dirty,
    moved: !!h && h.b !== k,
    set: p => {
      /* cur: the held draft now, which an earlier set of the same event can have changed; base: the draft that this edit continues,
       * or a new one from the saved values of the last render when no draft is held or the saved values already hold its edits;
       * nd: the new edits. */
      const cur = s.peek();
      const base = cur && JSON.stringify(cur.d) !== k ? cur : { b: k, d: saved };
      const nd = { ...(base.d as T), ...p };
      s.value = JSON.stringify(nd) === base.b ? null : { b: base.b, d: nd };
    },
    reset: () => {
      s.value = null;
    },
  };
}
