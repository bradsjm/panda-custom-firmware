// SPDX-FileCopyrightText: 2026 Jonathan Bradshaw
// SPDX-License-Identifier: GPL-3.0-or-later
/* A range slider that publishes its filled share as --p, so the custom track of src/light.css draws the fill in --accent over a
 * --well track. Every other attribute passes through to the native input, which keeps the keyboard, the value text, and the 44px
 * hit area. */
import type { InputHTMLAttributes, JSX } from 'preact';

/* The slider props: the native input attributes, with the value and its bounds as numbers. A range input keeps its implicit slider role. */
type RangeProps = Omit<InputHTMLAttributes<HTMLInputElement>, 'type' | 'value' | 'min' | 'max' | 'role'> & {
  value: number;
  min: number;
  max: number;
  /* The words under the two ends, for a scale whose numbers mean little. */
  ends?: [string, string];
};

/* One range slider. */
export function Range({ value, min, max, ends, ...rest }: RangeProps): JSX.Element {
  /* p: the filled share in percent, 0 for an empty range; input: the native slider. */
  const p = max > min ? ((value - min) * 100) / (max - min) : 0;
  const input = <input type="range" {...rest} min={min} max={max} value={value} style={{ '--p': `${p}%` }} />;
  return ends ? <>{input}<span class="ends" aria-hidden="true"><span>{ends[0]}</span><span>{ends[1]}</span></span></> : input;
}
