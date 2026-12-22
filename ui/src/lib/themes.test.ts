// SPDX-FileCopyrightText: 2026 Jonathan Bradshaw
// SPDX-License-Identifier: GPL-3.0-or-later
// @ts-nocheck -- Bun test file; bun:test types are not installed for tsc.
/* Test of the theme presets.
 * Contract: a theme preset writes exactly the profiles that the firmware uses as defaults (Lagoon), so a device after a reset shows
 * Lagoon as its current theme, and one changed field makes the lights custom.
 * Defect: a preset value that drifts from the firmware default, so a new device asks to replace custom lights that the user never made.
 * Why no stronger test: the firmware suite checks the C defaults only, and no other test reads the presets. */
import { expect, test } from 'bun:test';
import { themeOf } from './themes';

/* Returns the default light.states of the firmware settings document as literals, for one theme effect and its main color. */
const states = (effect: string, color: string) => {
  const base = { speed: 50, speed_fan: false, rest: '#000000' };
  return {
    idle: { ...base, effect, color, brightness: 35, fill: false },
    preparing: { ...base, effect, color, brightness: 70, fill: false },
    heating: { ...base, effect: 'dual_heat', color: '#35b5ff', brightness: 70, fill: false },
    printing: { ...base, effect, color, brightness: 80, fill: true },
    paused: { ...base, effect, color, brightness: 70, fill: true },
    finished: { ...base, effect, color, brightness: 80, fill: false },
    error: { ...base, effect, color, brightness: 100, fill: false },
  };
};

test('each preset matches its settings document and nothing else', () => {
  expect(themeOf(states('lagoon', '#126cef'))).toBe('lagoon');
  expect(themeOf(states('sunset', '#be3489'))).toBe('sunset');
  expect(themeOf(states('arcade', '#aa50ff'))).toBe('arcade');
  expect(themeOf(states('prism', '#fc5489'))).toBe('prism');
  const s = states('lagoon', '#126cef');
  expect(themeOf({ ...s, paused: { ...s.paused, fill: false } })).toBe('');
});
