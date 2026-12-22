// SPDX-FileCopyrightText: 2026 Jonathan Bradshaw
// SPDX-License-Identifier: GPL-3.0-or-later
/* Copies text that a page shows, for the Home Assistant automation and the printer codes of Status. The device serves plain HTTP,
 * where a browser can block the clipboard, so a refused copy selects the shown text for a manual copy. */
import { t, type Key } from '../i18n';
import { toast } from '../parts/Toast';

/* Copies text and confirms with the done message, or selects the content of el and says so. */
export async function copyShown(text: string, el: HTMLElement | null, done: Key): Promise<void> {
  try {
    await navigator.clipboard.writeText(text);
    toast(t(done));
  } catch {
    /* sel: the page selection. */
    const sel = getSelection();
    if (sel && el) sel.selectAllChildren(el);
    toast(t('copy_select'));
  }
}
