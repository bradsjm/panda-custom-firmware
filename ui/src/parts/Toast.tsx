// SPDX-FileCopyrightText: 2026 Jonathan Bradshaw
// SPDX-License-Identifier: GPL-3.0-or-later
/* The short message at the bottom of the screen, with an optional action button such as Undo. A toast with an action closes when
 * the page changes. */
import type { JSX } from 'preact';
import { effect, signal } from '@preact/signals';
import { useEffect, useRef } from 'preact/hooks';
import { screen, trackHeight } from '../store';

/* Media query for reduced motion; with it, the scroll that clears a link from the toast is instant. The toast reads it itself,
 * so importing the toast does not start the preview animation loop of lib/fx (main's Bun tests import it without a browser). */
const RM = matchMedia('(prefers-reduced-motion: reduce)');

/* One action of a toast: the button label and the function that the button runs. */
export type ToastAction = { label: string; run: () => void };

/* The message that shows, or null when the toast is hidden. */
const toastMsg = signal<string | null>(null);
/* The action of the toast that shows, or null for a plain message. */
const toastAct = signal<ToastAction | null>(null);
/* The timer that hides the toast. */
let toastTimer = 0;
/* How long the current toast shows in milliseconds; a pause restarts this full time. */
let toastMs = 0;
/* The element that had focus before the keyboard entered the toast, so focus returns there after the action. */
let focusFrom: HTMLElement | null = null;
/* True while the pointer is over the toast. */
let hovered = false;
/* True while the keyboard focus is in the toast. */
let focused = false;
/* The observer that keeps an element clear of the shown toast while its page changes size, or null when no element is kept clear. */
let clearObs: ResizeObserver | null = null;

/* Stops keeping an element clear of the toast. */
function stopClear(): void {
  clearObs?.disconnect();
  clearObs = null;
}

/* Hides the toast and its action. A hidden toast has no pointer over it and no focus in it, so both pauses end. */
function hide(): void {
  clearTimeout(toastTimer);
  stopClear();
  hovered = false;
  focused = false;
  toastMsg.value = null;
  toastAct.value = null;
}

/* Starts the hide timer with the full time of the current toast. A toast with an action stays paused while the pointer is over it
 * or the focus is in it, so the timer starts only when neither holds. This also applies when a new toast replaces the old one. */
function arm(): void {
  clearTimeout(toastTimer);
  if (toastAct.peek() && (hovered || focused)) return;
  toastTimer = setTimeout(hide, toastMs);
}

/* Shows a short message at the bottom of the screen: 3.2 s for a plain message, 8 s with an action. A new toast replaces the old one. */
export function toast(msg: string, act?: ToastAction): void {
  stopClear();
  toastMsg.value = msg;
  toastAct.value = act ?? null;
  toastMs = act ? 8000 : 3200;
  arm();
}

/* Returns true while the toast shows this action, so a caller can tell that its toast has not closed or been replaced. */
export function toastShows(act: ToastAction): boolean {
  return toastAct.peek() === act;
}

/* Scrolls the page up just enough that an element clears the toast, when the shown toast covers it, and keeps it clear while the
 * toast shows. The first check runs on the next frame, after the toast renders. Each later size change of the page that holds the
 * element checks again, because content above it can still grow after the call, for example when the Now showing text of the Lights
 * page takes a second line after a theme pick saves. A check does nothing unless the element box overlaps the toast box, so the page
 * moves only for a control that the toast hides, such as the link under the theme cards. The next toast or the hide ends it. */
export function keepClearOfToast(el: Element | null): void {
  stopClear();
  /* page: the screen section that holds the element; goal: the scroll position that the last scroll of this call aims at, or -1;
   * step: the size of that scroll in pixels. */
  const page = el?.closest('.screen');
  if (!el || !page) return;
  let goal = -1;
  let step = 0;
  /* clear: one check. ahead is the part of the last scroll that a smooth scroll has not run yet, so a check during that scroll does
   * not count the same overlap twice. A position outside that scroll means the user scrolled, so the check starts from the view. */
  const clear = (): void => {
    /* box: the toast element. */
    const box = document.getElementById('toast');
    if (!box || box.hidden) return stopClear();
    /* left: the distance from the view to the goal. */
    const left = goal - scrollY;
    const ahead = goal >= 0 && left > 0 && left <= step ? left : 0;
    /* r, tr: the element and toast boxes; over: how far the element bottom, plus 8px for its focus ring, reaches into the toast
     * after the running scroll ends. */
    const r = el.getBoundingClientRect();
    const tr = box.getBoundingClientRect();
    const over = r.bottom - ahead + 8 - tr.top;
    if (over > 0 && r.top - ahead < tr.bottom && r.left < tr.right && r.right > tr.left) {
      step = ahead + over;
      goal = scrollY + step;
      scrollTo({ top: goal, behavior: RM.matches ? 'instant' : 'smooth' });
    }
  };
  requestAnimationFrame(clear);
  clearObs = new ResizeObserver(() => clear());
  clearObs.observe(page);
}

/* Hides a toast with an action when the page changes, because its action belongs to the page that showed it. A plain message
 * keeps its timer. The effect also runs once at load, when no toast shows. */
effect(() => {
  void screen.value;
  if (toastAct.peek()) hide();
});

/* The toast element. The hide timer pauses while the pointer or the keyboard focus is in the toast, so the action stays reachable.
 * The two pauses are separate: the timer starts again only when the pointer has left and the focus has left. */
export function Toast(): JSX.Element {
  /* m: the message that shows; a: its action, or null. */
  const m = toastMsg.value;
  const a = toastAct.value;
  /* ref: the toast element, whose height sets --toast-h for the bottom scroll padding while an action toast shows (style.css). */
  const ref = useRef<HTMLDivElement>(null);
  /* Publishes the toast height as --toast-h. A hidden toast measures 0. */
  useEffect(() => (ref.current ? trackHeight(ref.current, '--toast-h') : undefined), []);
  return (
    <div
      id="toast"
      ref={ref}
      role="status"
      hidden={!m}
      data-act={a ? '' : undefined}
      onPointerEnter={() => {
        hovered = true;
        if (a) clearTimeout(toastTimer);
      }}
      onPointerLeave={() => {
        hovered = false;
        if (a && toastMsg.peek()) arm();
      }}
      onFocusIn={e => {
        /* The focus moves inside the toast only when it was already in; then focusFrom keeps the element from outside. */
        if (!focused) focusFrom = e.relatedTarget instanceof HTMLElement ? e.relatedTarget : null;
        focused = true;
        clearTimeout(toastTimer);
      }}
      onFocusOut={e => {
        if (e.currentTarget.contains(e.relatedTarget as Node | null)) return;
        focused = false;
        if (toastMsg.peek()) arm();
      }}
    >
      <span>{m}</span>
      {a
        ? (
          <button
            type="button"
            class="toastact"
            onClick={() => {
              /* back: the element to focus again, because the button leaves the page with the toast. */
              const back = focusFrom;
              hide();
              a.run();
              if (back?.isConnected) back.focus();
            }}
          >
            {a.label}
          </button>
        )
        : null}
    </div>
  );
}
