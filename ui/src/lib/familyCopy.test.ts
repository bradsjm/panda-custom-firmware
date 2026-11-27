// SPDX-FileCopyrightText: 2026 Jonathan Bradshaw
// SPDX-License-Identifier: GPL-3.0-or-later
// @ts-nocheck -- Bun test file; bun:test types are not installed for tsc.
/* Test of the light and power copy gates of the en and zh dictionaries.
 * Contract: every dictionary key that a light-only or power-only file names as a string literal resolves in the dictionary of its
 * own family build, and every Chinese key of a family build has an English key in that build.
 * Defect: a key placed in the block of the other family renders as its raw key name on that family's page, and a Chinese entry
 * placed in the wrong block silently falls back to English.
 * Why no stronger test: heaterCopy.test.ts covers only the heater build, and tsc sees every gated key. This test compiles the
 * dictionaries with the same Vite define that builds each page and checks them against the key literals of the family files.
 * Keys built at run time from a prefix, such as `fx_${k}`, are not literals and are not checked here. */
import { afterAll, expect, test } from 'bun:test';
import { fileURLToPath } from 'node:url';
import { en } from '../i18n/en';

/* matchMedia: the browser API that the store of the bundled i18n reads at load; it is not part of bun test. */
const realMatchMedia = globalThis.matchMedia;
globalThis.matchMedia ??= () => ({ matches: false, addEventListener() {} });

afterAll(() => {
  if (realMatchMedia === undefined) delete globalThis.matchMedia;
  else globalThis.matchMedia = realMatchMedia;
});

/* Returns the module of one source file compiled as the build of one family does. */
async function familyBuild(file: string, fam: 'light' | 'power') {
  /* r: the build result. The built text becomes a data URL module, so its specifier is runtime-selected and not a static import. */
  const r = await Bun.build({
    entrypoints: [fileURLToPath(new URL(file, import.meta.url))],
    define: { __PD_FAMILY__: JSON.stringify(fam) },
    format: 'esm',
    target: 'bun',
  });
  if (!r.success) throw new Error(`${fam} build of ${file} failed: ${r.logs.join('; ')}`);
  const text = await r.outputs[0].text();
  return await import('data:text/javascript;base64,' + Buffer.from(text).toString('base64'));
}

/* The files that only the light build renders, relative to this file. */
const LIGHT_FILES = [
  '../screens/Status.tsx', '../screens/Lights.tsx', '../screens/PrinterLights.tsx', '../screens/Setup.tsx',
  '../parts/Beacon.tsx', '../parts/Lifecycle.tsx', '../parts/ThemeCards.tsx', '../parts/MusicBlock.tsx', '../parts/StripSettings.tsx',
  '../parts/LightDeviceSettings.tsx', '../parts/ProfileFields.tsx', '../parts/LedStrip.tsx', '../parts/SourcePicker.tsx',
  '../parts/PowerSwitch.tsx', '../parts/Automation.tsx', '../parts/PrinterAddress.tsx',
  '../parts/Range.tsx', '../parts/ColorPick.tsx', './fx.ts', './now.ts', './autoLight.ts', './themes.ts', './fwError.ts',
];
/* The files that only the power build renders, relative to this file. */
const POWER_FILES = [
  '../screens/Power.tsx', '../screens/PowerSetup.tsx', '../parts/MeterGraph.tsx', '../parts/TouchLink.tsx', '../parts/Protection.tsx',
  '../parts/BrandMark.tsx', '../parts/PowerStop.tsx', '../parts/PowerFlow.tsx', '../parts/AutoOff.tsx',
  '../parts/PowerDeviceSettings.tsx',
  './power.ts',
];
/* String literals of the family files that equal a dictionary key but are not passed to t(). Each entry names its call site. */
const IGNORE: string[] = [];

/* Returns every quoted literal of the files that is a key of the full dictionary, with the file that names it. */
async function keyLiterals(files: string[]): Promise<[string, string][]> {
  /* out: the file and key pairs. */
  const out: [string, string][] = [];
  for (const f of files) {
    /* src: the file text. */
    const src = await Bun.file(fileURLToPath(new URL(f, import.meta.url))).text();
    for (const m of src.matchAll(/'([a-z][a-z0-9_]*)'/g)) if (m[1] in en && !IGNORE.includes(m[1])) out.push([f, m[1]]);
  }
  return out;
}

/* lightEn, lightZh, powerEn, powerZh: the dictionaries of the light and power builds. */
const lightEn = (await familyBuild('../i18n/en.ts', 'light')).en;
const lightZh = (await familyBuild('../i18n/zh.ts', 'light')).zh;
const powerEn = (await familyBuild('../i18n/en.ts', 'power')).en;
const powerZh = (await familyBuild('../i18n/zh.ts', 'power')).zh;

/* Contract: each key literal of a light-only file is in the light build, where t() reads the key itself.
 * Defect: a light key moved into the power block. */
test('the light files name only keys of the light build', async () => {
  /* used: the key literals of the light files; the count floor keeps an empty scan from passing. */
  const used = await keyLiterals(LIGHT_FILES);
  expect(used.length).toBeGreaterThan(300);
  expect(used.filter(([, k]) => typeof lightEn[k] !== 'string').map(([f, k]) => `${f}: ${k}`)).toEqual([]);
});

/* Contract: each key literal of a power-only file is in the power build, either the key or the _power variant that t() reads first.
 * Defect: a power key moved into the light block. */
test('the power files name only keys of the power build', async () => {
  /* used: the key literals of the power files; the count floor keeps an empty scan from passing. */
  const used = await keyLiterals(POWER_FILES);
  expect(used.length).toBeGreaterThan(100);
  expect(used.filter(([, k]) => typeof powerEn[k] !== 'string' && typeof powerEn[`${k}_power`] !== 'string').map(([f, k]) => `${f}: ${k}`))
    .toEqual([]);
});

/* Contract: the Chinese dictionary of each family build holds only keys that its English dictionary holds.
 * Defect: a Chinese entry in another block than its English key, which drops the Chinese text from the family that shows the key. */
test('each family build keeps its Chinese keys beside their English keys', () => {
  expect(Object.keys(lightZh).filter(k => !(k in lightEn))).toEqual([]);
  expect(Object.keys(powerZh).filter(k => !(k in powerEn))).toEqual([]);
});

/* Contract: the compiled dictionaries are the gated ones, so the checks above cannot pass vacuously.
 * Defect: a build define that does not reach the dictionary.
 * Why no stronger test: only the compiled page shows which block the build keeps. */
test('each family build drops the other family block', () => {
  expect(lightEn.pw_relay).toBeUndefined();
  expect(powerEn.cap_test).toBeUndefined();
  expect(lightEn.save).toBe('Save');
  expect(powerEn.save).toBe('Save');
});
