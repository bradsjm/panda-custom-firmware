// SPDX-FileCopyrightText: 2026 Jonathan Bradshaw
// SPDX-License-Identifier: GPL-3.0-or-later
/* Radio choices for the printer-data source, shared by Device and Setup. */
import type { JSX } from 'preact';
import { hasText, t, type Key } from '../i18n';
import { house, lightbulb, printer, radioReceiver } from '../icons';
import { Icon } from './Icon';
import type { Source } from '../api/types';

/* The four choices in picker order, with their icon. */
const CHOICES: { k: Source; icon: string }[] = [
  { k: 'bambu', icon: printer },
  { k: 'ha', icon: house },
  { k: 'ddp', icon: radioReceiver },
  { k: 'none', icon: lightbulb },
];

/* The source picker. onPick runs with the picked value.
 * only: the choices to show, in picker order; all four when absent. bare: leaves out the fieldset, so a caller that wraps the
 * choices in its own fieldset keeps one radio group. */
export function SourcePicker({ name, value, onPick, only, bare }: {
  name: string;
  value: Source | '';
  onPick: (v: Source) => void;
  only?: Source[];
  bare?: boolean;
}): JSX.Element {
  /* rows: the shown choice labels, in picker order. */
  const rows = CHOICES.filter(({ k }) => !only || only.includes(k)).map(({ k, icon }) => {
    /* nk: the description key, which the choices that need no description omit. */
    const nk = `src_${k}_n` as Key;
    return (
      <label key={k} class="choice">
        <input type="radio" name={name} value={k} checked={value === k} onChange={() => onPick(k)} />
        <Icon i={icon} />
        <span class="grow"><b>{t(`src_${k}`)}</b>{hasText(nk) ? <small>{t(nk)}</small> : null}</span>
      </label>
    );
  });
  if (bare) return <>{rows}</>;
  return (
    <fieldset class="srcs">
      <legend class="vh">{t('src_legend')}</legend>
      {rows}
    </fieldset>
  );
}
