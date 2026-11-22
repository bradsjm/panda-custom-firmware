// SPDX-FileCopyrightText: 2026 Jonathan Bradshaw
// SPDX-License-Identifier: GPL-3.0-or-later
/* At-once saving of light settings for the Lights and Customize printer lights pages: partial POSTs, a 500 ms debounce for sliders
 * and colors, and pinned controls while the user edits. */
import { signal } from '@preact/signals';
import { useEffect, useRef, useState } from 'preact/hooks';
import type { LightSettings, Profile } from '../api/types';
import { saveCfg } from '../api/http';
import { t } from '../i18n';
import { toast } from '../parts/Toast';
import { cfg } from '../store';

/* A partial light settings change. Nested profiles, the optional music and logo groups, and each printer state profile in states may
 * also be partial, as POST /api/settings allows. */
export type LightPatch = {
  [K in keyof LightSettings]?: K extends 'states'
    ? { [S in keyof LightSettings['states']]?: Partial<Profile> }
    : NonNullable<LightSettings[K]> extends object ? Partial<NonNullable<LightSettings[K]>> : LightSettings[K]
};

/* The state of the last at-once save, which the Beacon shows as a small status. */
export const autoState = signal<'idle' | 'saving' | 'saved' | 'failed'>('idle');

/* The debounce for sliders and color pickers in milliseconds. */
const SLOW_MS = 500;
/* How long the saved and failed status stays in milliseconds. */
const SHOW_MS = { saved: 2000, failed: 5000 };
/* The timer that clears the saved or failed status. */
let stateTimer = 0;

/* Sets the save status. Saved and failed clear themselves after a short time. */
function setAuto(v: 'saving' | 'saved' | 'failed'): void {
  autoState.value = v;
  clearTimeout(stateTimer);
  if (v !== 'saving') stateTimer = setTimeout(() => (autoState.value = 'idle'), SHOW_MS[v]);
}

/* Returns a deep merge of plain objects: b wins, and nested objects merge key by key. */
function merge<T>(a: T, b: unknown): T {
  if (!b || typeof b !== 'object' || !a || typeof a !== 'object') return (b === undefined ? a : b) as T;
  /* out: a shallow copy of a that takes the merged keys of b. */
  const out: Record<string, unknown> = { ...(a as Record<string, unknown>) };
  for (const [k, v] of Object.entries(b as Record<string, unknown>)) out[k] = merge(out[k], v);
  return out as T;
}

/* The light settings that the page shows, a setter that saves each change at once, and a call that ends a waiting debounce.
 * Edited fields stay pinned to the user's value until no drag, no debounce, and no save is pending, so a state update
 * from the server never moves a control under the finger. Other fields follow the live settings. */
export function useAutoLight(): {
  v: LightSettings | null;
  set: (p: LightPatch, slow?: boolean) => void;
  now: () => void;
  hold: () => void;
} {
  /* bump: re-renders after an edit or a settle. */
  const [, bump] = useState(0);
  /* S: the pinned values, the unsent change, the debounce timer, the running save (0 or 1), and the pointer hold. */
  const S = useRef({ over: {} as LightPatch, pend: {} as LightPatch, timer: 0, busy: 0, hold: false }).current;
  /* settle: drops the pinned values once nothing is pending, so the controls follow the live settings again. */
  const settle = (): void => {
    if (S.hold || S.timer || S.busy || !Object.keys(S.over).length) return;
    S.over = {};
    bump(n => n + 1);
  };
  /* flush: sends the unsent change as one partial POST and reverts it when the device refuses.
   * Only one save runs at a time, so the device applies changes in edit order. Edits made during a save
   * stay in S.pend. They go out as one POST when that save ends, unless a slider debounce is still waiting;
   * then its timer sends them. */
  const flush = async (): Promise<void> => {
    clearTimeout(S.timer);
    S.timer = 0;
    if (S.busy) return;
    /* body: the change to send. */
    const body = S.pend;
    S.pend = {};
    if (!Object.keys(body).length) return settle();
    S.busy = 1;
    setAuto('saving');
    try {
      await saveCfg({ light: body });
      setAuto('saved');
    } catch (err) {
      S.over = merge({}, S.pend);
      setAuto('failed');
      toast(t('auto_failed', (err as Error).message));
      bump(n => n + 1);
    }
    S.busy = 0;
    if (Object.keys(S.pend).length && !S.timer) return flush();
    settle();
  };
  useEffect(() => {
    /* up: ends a pointer hold anywhere on the page. */
    const up = (): void => {
      if (!S.hold) return;
      S.hold = false;
      settle();
    };
    addEventListener('pointerup', up);
    addEventListener('pointercancel', up);
    return () => {
      removeEventListener('pointerup', up);
      removeEventListener('pointercancel', up);
    };
  }, []);
  /* c: the settings document. */
  const c = cfg.value;
  return {
    v: c ? merge(c.light, S.over) : null,
    set: (p, slow) => {
      S.over = merge(S.over, p);
      S.pend = merge(S.pend, p);
      bump(n => n + 1);
      clearTimeout(S.timer);
      S.timer = 0;
      if (slow) S.timer = setTimeout(() => void flush(), SLOW_MS);
      else void flush();
    },
    /* Sends a change that waits for its debounce at once, for a committed pick such as a closed color picker. */
    now: () => {
      if (S.timer) void flush();
    },
    hold: () => {
      S.hold = true;
    },
  };
}
