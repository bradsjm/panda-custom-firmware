// SPDX-FileCopyrightText: 2026 Jonathan Bradshaw
// SPDX-License-Identifier: GPL-3.0-or-later
// @ts-nocheck -- Bun test file; bun:test types are not installed for tsc.
/* Test of the heater copy gate of en.ts and zh.ts (UI contract 13.2).
 * Contract: every literal key that a heater-only file passes to t(), and every text key in the status and fault tables, exists in
 * en.ts and is outside the light-only block that the heater build drops; every heater key has a Chinese text.
 * Defect: a key placed in, or later moved into, the light-only block, so the heater page shows the raw key name; a heater key with
 * no English or Chinese entry.
 * Why no stronger test: tsc checks only that a key exists in the Key type, which still includes the gated keys, and no test renders
 * the heater build. Shared files (Device, Home Assistant, the setup wizard) are not scanned: their light-only branches pass gated
 * keys on purpose, and the light-only block was derived from the keys of the built heater bundle. */
import { expect, test } from 'bun:test';
import { readFileSync } from 'node:fs';

/* Reads a source file next to this test. */
const src = (p: string): string => readFileSync(new URL(p, import.meta.url), 'utf8');
/* Returns the keys of the gated block that starts at a marker comment. */
function block(text: string, marker: string): Set<string> {
  /* i: the block start; j: the block end. */
  const i = text.indexOf(marker);
  const j = text.indexOf('    : {}),', i);
  return new Set([...text.slice(i, j).matchAll(/^ {6}([a-z0-9_]+):/gm)].map(m => m[1]));
}

test('heater-only files use no light-only key', () => {
  /* en, zh: the string files; lightOnly, heater: the gated key sets; all: every English key. */
  const en = src('../i18n/en.ts'), zh = src('../i18n/zh.ts');
  const lightOnly = block(en, '/* Light-only copy');
  const heater = block(en, '/* Heater copy');
  const all = new Set([...en.matchAll(/^ +([a-z0-9_]+):/gm)].map(m => m[1]));
  expect(lightOnly.size).toBeGreaterThan(100);
  expect(heater.size).toBeGreaterThan(300);
  /* used: the literal keys of the heater-only files and tables. */
  const used = new Set<string>();
  for (const f of ['../screens/Heater.tsx', '../screens/HeaterPrinter.tsx', '../parts/HeaterBits.tsx', '../parts/HeaterGraph.tsx', '../parts/HeaterBind.tsx', '../parts/HeaterDeviceSettings.tsx', '../screens/HeaterSetup.tsx']) {
    /* s: the file text, or empty when the file does not exist yet. */
    let s = '';
    try {
      s = src(f);
    } catch {
      continue;
    }
    for (const m of s.matchAll(/\bt\('([a-z0-9_]+)'/g)) used.add(m[1]);
    for (const m of s.matchAll(/'((?:ht|hm|hx|hi|hd|hg|hf|hp|hs|hsu)_[a-z0-9_]+)'/g)) used.add(m[1]);
  }
  for (const m of src('./heater.ts').matchAll(/'((?:ht|hm|hx|hi)_[a-z0-9_]+)'/g)) used.add(m[1]);
  expect(used.size).toBeGreaterThan(100);
  /* bad: keys that are missing or gated away from the heater build. */
  const bad = [...used].filter(k => !all.has(k) || lightOnly.has(k));
  expect(bad).toEqual([]);
  /* noZh: heater keys without a Chinese text. */
  const zhHeater = block(zh, '/* Heater copy');
  expect([...heater].filter(k => !zhHeater.has(k))).toEqual([]);
});
