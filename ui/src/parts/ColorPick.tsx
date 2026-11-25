// SPDX-FileCopyrightText: 2026 Jonathan Bradshaw
// SPDX-License-Identifier: GPL-3.0-or-later
/* The quick color field of a light editor: six LED presets as native radio swatches, then the native color input as the seventh
 * swatch for any other color, then the hex value. The presets are a radio group, so the arrow keys move between them. A color that
 * matches no preset marks the custom swatch and shows its color in it. */
import type { JSX } from 'preact';
import { useId } from 'preact/hooks';
import { t, type Key } from '../i18n';

/* The quick colors: six LED presets as #rrggbb, with their name keys. */
const PRESETS: readonly (readonly [string, Key])[] = [
  ['#ffffff', 'sw_white'], ['#fff1dc', 'sw_warm'], ['#ffb000', 'sw_amber'], ['#ff1a1a', 'sw_red'], ['#00c853', 'sw_green'], ['#0066ff', 'sw_blue'],
];

/* The color field. value: the saved color as #rrggbb; onPick: saves a picked color. */
export function ColorPick({ value, onPick }: { value: string; onPick: (c: string) => void }): JSX.Element {
  /* id: the radio group name, unique per field; v: the value in lower case, as the presets; custom: no preset matches. */
  const id = useId();
  const v = value.toLowerCase();
  const custom = !PRESETS.some(([c]) => c === v);
  return (
    <fieldset class="full swatches">
      <legend class="lbl">{t('color')}</legend>
      <div class="swrow">
        {PRESETS.map(([c, k]) => (
          <label key={c} class="qsw" style={{ '--c': c }} title={t(k)}>
            <input type="radio" name={id} value={c} checked={v === c} aria-label={t(k)} onChange={() => onPick(c)} />
            <span class="qdot" aria-hidden="true" />
          </label>
        ))}
        <label class="qsw qswc" data-on={custom ? '' : undefined} style={custom ? { '--c': value } : undefined} title={t('sw_custom')}>
          <input type="color" value={value} aria-label={t('sw_custom')} onInput={e => onPick(e.currentTarget.value)} />
          <span class="qdot" aria-hidden="true" />
        </label>
        <span class="mono" data-hex>{value}</span>
      </div>
    </fieldset>
  );
}
