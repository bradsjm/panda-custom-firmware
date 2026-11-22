// SPDX-FileCopyrightText: 2026 Jonathan Bradshaw
// SPDX-License-Identifier: GPL-3.0-or-later
/* Theme presets. Each one writes all seven state profiles. Classic equals the firmware defaults. */
import { STATES, type LightState, type Profile } from '../api/types';

/* Returns one complete light profile. Theme profiles do not follow the fan. */
const prof = (effect: Profile['effect'], color: string, brightness: number, speed: number, fill = false, rest = '#000000'): Profile =>
  ({ effect, color, brightness, speed, speed_fan: false, fill, rest });

/* Theme presets, by theme name. */
export const THEMES = {
  classic: { states: {
    idle: prof('breathing', '#ffffff', 25, 30), preparing: prof('wave', '#ffb000', 70, 50), heating: prof('thermometer', '#ffb000', 70, 50), printing: prof('static', '#ffffff', 80, 50, true, '#101010'),
    paused: prof('breathing', '#ffb000', 70, 40), finished: prof('static', '#00c853', 80, 50), error: prof('breathing', '#ff1a1a', 100, 35) } },
  calm: { states: {
    idle: prof('static', '#fff1dc', 12, 20), preparing: prof('breathing', '#fff1dc', 40, 25), heating: prof('thermometer', '#fff1dc', 40, 25), printing: prof('static', '#fff1dc', 45, 20, true, '#1c1710'),
    paused: prof('breathing', '#ffcf7a', 40, 20), finished: prof('static', '#a8ffcb', 50, 20), error: prof('breathing', '#ff8a3d', 60, 30) } },
  party: { states: {
    idle: prof('color_cycle', '#ff00aa', 40, 30), preparing: prof('marquee', '#00e5ff', 80, 70), heating: prof('thermometer', '#00e5ff', 80, 70), printing: prof('rainbow', '#ffffff', 80, 50, true, '#120018'),
    paused: prof('breathing', '#ff00aa', 70, 40), finished: prof('rainbow', '#ffffff', 100, 80), error: prof('strobe', '#ff1f3d', 100, 70) } },
  work: { states: {
    idle: prof('static', '#ffffff', 90, 1), preparing: prof('static', '#ffffff', 90, 1), heating: prof('thermometer', '#ffffff', 90, 1), printing: prof('static', '#ffffff', 100, 1),
    paused: prof('static', '#ffd27a', 90, 1), finished: prof('static', '#ffffff', 100, 1), error: prof('breathing', '#ff1f3d', 100, 50) } },
};

/* One theme name. */
export type ThemeId = keyof typeof THEMES;

/* The theme ids in card order. */
export const THEME_IDS = Object.keys(THEMES) as ThemeId[];
/* The profile fields in the fixed order that themeOf compares them. */
const PROF_KEYS = ['effect', 'color', 'brightness', 'speed', 'speed_fan', 'fill', 'rest'] as const;

/* Returns the theme id that matches the given states, or "" for custom states. */
export function themeOf(states: Record<LightState, Profile>): ThemeId | '' {
  /* j: the states as JSON in a fixed field order. */
  const j = (s: Record<LightState, Profile>): string => JSON.stringify(STATES.map(id => PROF_KEYS.map(k => s[id][k])));
  return THEME_IDS.find(id => j(THEMES[id].states) === j(states)) ?? '';
}
