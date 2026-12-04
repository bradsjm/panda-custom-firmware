// SPDX-FileCopyrightText: 2026 Jonathan Bradshaw
// SPDX-License-Identifier: GPL-3.0-or-later
// @ts-nocheck -- Bun test file; bun:test types are not installed for tsc.
/* Test of the light and power copy gates of the en and zh dictionaries.
 * Contract: every key that a file of the light or power build passes to t() or hasText() resolves in the dictionary of that
 * family build, also for a file that several families render, and every Chinese key of a family build has an English key in
 * that build. The family define of each build comes
 * from the shipped Vite setup, so these checks cover the boundary that builds the pages.
 * Defect: a call site key that the dictionary of its family build does not hold, because the key sits in the block of the other
 * family or was deleted from en.ts, which the page shows as the raw key name; a Chinese entry placed in the wrong block silently
 * falls back to English; a build define that keeps every block makes the gates meaningless.
 * Why no stronger test: heaterCopy.test.ts covers only the heater build, and tsc sees the Key type of the full dictionary, so it
 * accepts both a key in the wrong block and a key deleted from en.ts. This test compiles the dictionaries with the define of the
 * production Vite setup and checks them against the call sites of the family files.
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

/* viteConfig: the shipped Vite setup, loaded by URL so tsc does not add the config outside src to its program. */
const viteConfig = (await import(new URL('../../vite.config.ts', import.meta.url).href)).default;

/* Returns the __PD_FAMILY__ define that the shipped Vite setup passes to the build of one family. */
function familyDefine(mode: 'light' | 'power' | 'heater'): string {
  /* c: the resolved config of that build; v: its family define. */
  const c = viteConfig({ command: 'build', mode });
  const v = c.define && c.define.__PD_FAMILY__;
  if (typeof v !== 'string') throw new Error(`vite.config.ts passes no __PD_FAMILY__ define for --mode ${mode}.`);
  return v;
}

/* Returns the module of one source file compiled as the build of one family does. */
async function familyBuild(file: string, mode: 'light' | 'power') {
  /* r: the build result. The built text becomes a data URL module, so its specifier is runtime-selected and not a static import. */
  const r = await Bun.build({
    entrypoints: [fileURLToPath(new URL(file, import.meta.url))],
    define: { __PD_FAMILY__: familyDefine(mode) },
    format: 'esm',
    target: 'bun',
  });
  if (!r.success) throw new Error(`${mode} build of ${file} failed: ${r.logs.join('; ')}`);
  const text = await r.outputs[0].text();
  return await import('data:text/javascript;base64,' + Buffer.from(text).toString('base64'));
}

/* The files that the light build renders, relative to this file. A file that several families render is in each of their lists. */
const LIGHT_FILES = [
  '../parts/PrinterBind.tsx', '../parts/HaBroker.tsx',
  '../screens/Status.tsx', '../screens/Lights.tsx', '../screens/PrinterLights.tsx', '../screens/Setup.tsx',
  '../parts/Beacon.tsx', '../parts/Lifecycle.tsx', '../parts/ThemeCards.tsx', '../parts/MusicBlock.tsx', '../parts/StripSettings.tsx',
  '../parts/LightDeviceSettings.tsx', '../parts/ProfileFields.tsx', '../parts/LedStrip.tsx', '../parts/SourcePicker.tsx',
  '../parts/PowerSwitch.tsx', '../parts/Automation.tsx', '../parts/PrinterAddress.tsx',
  '../parts/Range.tsx', '../parts/ColorPick.tsx', './fx.ts', './now.ts', './autoLight.ts', './themes.ts', './fwError.ts',
];
/* The files that the power build renders, relative to this file. */
const POWER_FILES = [
  '../parts/HaBroker.tsx', './fwError.ts', './stopRun.ts',
  '../screens/Power.tsx', '../screens/PowerSetup.tsx', '../parts/MeterGraph.tsx', '../parts/TouchLink.tsx', '../parts/Protection.tsx',
  '../parts/BrandMark.tsx', '../parts/PowerStop.tsx', '../parts/PowerFlow.tsx', '../parts/AutoOff.tsx',
  '../parts/PowerDeviceSettings.tsx',
  './power.ts',
];

/* Returns the first argument of the call whose opening parenthesis is at open: its text up to the top-level comma or the
 * matching close, with single-quoted strings kept, so a conditional key and its branches stay visible. A template literal
 * names its key at run time, so its text and substitutions are replaced by an empty placeholder. */
function firstArg(src: string, open: number): string {
  /* depth: the open brackets; quote: the open quote character, or ''; out: the argument text. */
  let depth = 0;
  let quote = '';
  let out = '';
  for (let i = open; i < src.length; i++) {
    /* c: the current character. */
    const c = src[i];
    if (quote) {
      if (c === '\\') {
        out += c + (src[++i] ?? '');
      } else {
        if (c === quote) quote = '';
        out += c;
      }
      continue;
    }
    if (c === '`') {
      /* close: the index of the closing backtick, or the end of the file. */
      let close = i + 1;
      while (close < src.length && src[close] !== '`') close += src[close] === '\\' ? 2 : 1;
      out += '``';
      i = close;
    } else if (c === "'" || c === '"') {
      quote = c;
      out += c;
    } else if (c === '(' || c === '[' || c === '{') {
      if (++depth > 1) out += c;
    } else if (c === ')' || c === ']' || c === '}') {
      if (--depth === 0) break;
      out += c;
    } else if (c === ',' && depth === 1) {
      break;
    } else {
      out += c;
    }
  }
  return out;
}

/* Returns every key that one family file names, with the file that names it: the literal first argument of each t() and
 * hasText() call and each literal branch of a conditional first argument, so a key deleted from en.ts is still collected, and
 * each quoted literal that is a key of the full dictionary, so a key kept in a table and passed to t() later is collected too. */
async function keyLiterals(files: string[]): Promise<[string, string][]> {
  /* out: the file and key pairs; seen: the pairs already collected. */
  const out: [string, string][] = [];
  const seen = new Set<string>();
  for (const f of files) {
    /* src: the file text. */
    const src = await Bun.file(fileURLToPath(new URL(f, import.meta.url))).text();
    /* calls: the key of each call site, whether a whole literal or one branch of a conditional; tables: the quoted literals
     * that name a key of the full dictionary. */
    const calls: string[] = [];
    for (const m of src.matchAll(/\b(?:t|hasText)\s*\(/g)) {
      calls.push(...[...firstArg(src, m.index + m[0].length - 1).matchAll(/(?:^|[?:])\s*'([a-z][a-z0-9_]*)'/g)].map(x => x[1]));
    }
    const tables = [...src.matchAll(/'([a-z][a-z0-9_]*)'/g)].map(m => m[1]).filter(k => k in en);
    for (const k of [...calls, ...tables]) {
      if (!seen.has(f + ':' + k)) {
        seen.add(f + ':' + k);
        out.push([f, k]);
      }
    }
  }
  return out;
}

/* lightEn, lightZh, powerEn, powerZh: the dictionaries of the light and power builds. */
const lightEn = (await familyBuild('../i18n/en.ts', 'light')).en;
const lightZh = (await familyBuild('../i18n/zh.ts', 'light')).zh;
const powerEn = (await familyBuild('../i18n/en.ts', 'power')).en;
const powerZh = (await familyBuild('../i18n/zh.ts', 'power')).zh;

/* Contract: each key that a light-only file passes to t() or hasText() is in the light build, where the lookup reads the key
 * itself.
 * Defect: a light key moved into the power block, or deleted from en.ts, which renders as the raw key name. */
test('the light files name only keys of the light build', async () => {
  /* used: the key literals of the light call sites; the count floor keeps an empty scan from passing. */
  const used = await keyLiterals(LIGHT_FILES);
  expect(used.length).toBeGreaterThan(300);
  expect(used.filter(([, k]) => typeof lightEn[k] !== 'string').map(([f, k]) => `${f}: ${k}`)).toEqual([]);
});

/* Contract: each key that a power-only file passes to t() or hasText() is in the power build, either the key or the _power
 * variant that the lookup reads first.
 * Defect: a power key moved into the light block, or deleted from en.ts, which renders as the raw key name. */
test('the power files name only keys of the power build', async () => {
  /* used: the key literals of the power call sites; the count floor keeps an empty scan from passing. */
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

/* Contract: the compiled dictionaries are the gated ones of the shipped Vite setup, so the checks above cannot pass vacuously,
 * and a shared key keeps the source text in both builds.
 * Defect: a build define that does not reach the dictionary, which would make the gate checks meaningless; or a shared key
 * placed inside a family block, which drops it from the other family pages.
 * Why no stronger test: only the compiled page shows which block the build keeps. */
test('each family build drops the other family block', () => {
  expect(lightEn.pw_relay).toBeUndefined();
  expect(powerEn.cap_test).toBeUndefined();
  /* The shared key keeps the source text, so the check names the dictionary data, not the product wording. */
  expect(typeof en.save).toBe('string');
  expect(lightEn.save).toBe(en.save);
  expect(powerEn.save).toBe(en.save);
});
