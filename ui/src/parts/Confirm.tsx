// SPDX-FileCopyrightText: 2026 Jonathan Bradshaw
// SPDX-License-Identifier: GPL-3.0-or-later
/* The confirm dialog that ask() opens, and the restart question that every restart button shares. */
import type { ComponentChildren, JSX } from 'preact';
import { signal } from '@preact/signals';
import { useEffect, useRef } from 'preact/hooks';
import { t } from '../i18n';

/* One open question: its texts and the resolver of its answer. */
interface Ask {
  title: string;
  body: ComponentChildren[];
  yes: string;
  danger: boolean;
  resolve: (v: boolean) => void;
}

/* The question that the dialog shows, or null. */
const pending = signal<Ask | null>(null);

/* Opens the confirm dialog. Resolves true when the user confirms. A new question answers the open one false. */
export function ask(title: string, body: ComponentChildren[], yes: string, danger?: boolean): Promise<boolean> {
  return new Promise(res => {
    pending.value?.resolve(false);
    pending.value = { title, body, yes, danger: !!danger, resolve: res };
  });
}

/* Asks before a device restart. Resolves true when the user confirms. */
export const confirmRestart = (): Promise<boolean> => ask(t('cf_restart_t'), [t('cf_restart_p')], t('cf_restart_yes'));

/* The confirm dialog. The title names it and the body describes it. A close, by Escape or by a button, answers false unless a button
 * already answered. */
export function Confirm(): JSX.Element {
  /* a: the open question. */
  const a = pending.value;
  /* ref: the dialog element. */
  const ref = useRef<HTMLDialogElement>(null);
  useEffect(() => {
    /* d: the dialog element. */
    const d = ref.current;
    if (!d) return;
    if (a && !d.open) d.showModal();
    else if (!a && d.open) d.close();
  }, [a]);
  /* Closes the dialog and resolves with the answer. */
  const done = (v: boolean): void => {
    /* cur: the question that closes. */
    const cur = pending.value;
    pending.value = null;
    cur?.resolve(v);
  };
  return (
    // A question whose title states the whole action has no body, so the dialog has no description.
    <dialog id="dlg" ref={ref} aria-labelledby="dlgT" aria-describedby={a?.body.length ? 'dlgP' : undefined} onClose={() => done(false)}>
      <h2 id="dlgT">{a?.title}</h2>
      <div id="dlgP">{a?.body.map(x => (typeof x === 'string' ? <p>{x}</p> : x))}</div>
      <div class="btns">
        <button class="btn" type="button" id="dlgNo" onClick={() => done(false)}>{t('cancel')}</button>
        <button class={a?.danger ? 'btn danger' : 'btn primary'} type="button" id="dlgYes" onClick={() => done(true)}>{a?.yes}</button>
      </div>
    </dialog>
  );
}
