/* The short message at the bottom of the screen. */
import type { JSX } from 'preact';
import { signal } from '@preact/signals';

/* The message that shows, or null when the toast is hidden. */
const toastMsg = signal<string | null>(null);
/* The timer that hides the toast. */
let toastTimer = 0;

/* Shows a short message at the bottom of the screen for 3.2 s. */
export function toast(msg: string): void {
  toastMsg.value = msg;
  clearTimeout(toastTimer);
  toastTimer = setTimeout(() => {
    toastMsg.value = null;
  }, 3200);
}

/* The toast element. */
export function Toast(): JSX.Element {
  /* m: the message that shows. */
  const m = toastMsg.value;
  return <div id="toast" role="status" hidden={!m}>{m}</div>;
}
