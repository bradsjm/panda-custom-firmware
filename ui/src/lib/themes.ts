// SPDX-FileCopyrightText: 2026 Jonathan Bradshaw
// SPDX-License-Identifier: GPL-3.0-or-later
/* Theme presets. Each one writes all seven state profiles. Lagoon equals the firmware defaults. */
import { STATES, THEME_FXS, type LightState, type Profile, type ThemeFx } from '../api/types';

/* Returns one complete light profile. Theme profiles do not follow the fan. */
const prof = (effect: Profile['effect'], color: string, brightness: number, fill = false): Profile =>
  ({ effect, color, brightness, speed: 50, speed_fan: false, fill, rest: '#000000' });

/* Returns the preset of one theme effect: the effect in every state except Heating, which shows both heaters. color is the main color
 * of the palette, which the profile keeps for an effect that uses it. */
const preset = (fx: ThemeFx, color: string): { states: Record<LightState, Profile> } => ({ states: {
  idle: prof(fx, color, 35), preparing: prof(fx, color, 70), heating: prof('dual_heat', '#35b5ff', 70), printing: prof(fx, color, 80, true),
  paused: prof(fx, color, 70, true), finished: prof(fx, color, 80), error: prof(fx, color, 100),
} });

/* Theme presets, by theme name. */
export const THEMES = {
  lagoon: preset('lagoon', '#126cef'),
  sunset: preset('sunset', '#be3489'),
  arcade: preset('arcade', '#aa50ff'),
  prism: preset('prism', '#fc5489'),
};

/* One theme name, which is also the name of its effect. */
export type ThemeId = ThemeFx;

/* The theme ids in card order. */
export const THEME_IDS = THEME_FXS;
/* The profile fields in the fixed order that themeOf compares them. */
const PROF_KEYS = ['effect', 'color', 'brightness', 'speed', 'speed_fan', 'fill', 'rest'] as const;

/* Returns the theme id that matches the given states, or "" for custom states. */
export function themeOf(states: Record<LightState, Profile>): ThemeId | '' {
  /* j: the states as JSON in a fixed field order. */
  const j = (s: Record<LightState, Profile>): string => JSON.stringify(STATES.map(id => PROF_KEYS.map(k => s[id][k])));
  return THEME_IDS.find(id => j(THEMES[id].states) === j(states)) ?? '';
}
