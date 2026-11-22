// SPDX-FileCopyrightText: 2026 Jonathan Bradshaw
// SPDX-License-Identifier: GPL-3.0-or-later
// Vite setup for the Panda device UI: Preact, one inlined HTML page per product family, and the gzip packing step.
import { createRequire } from 'node:module';
import { fileURLToPath } from 'node:url';
import { defineConfig } from 'vite';
import preact from '@preact/preset-vite';
import { viteSingleFile } from 'vite-plugin-singlefile';

// The packer, loaded as CommonJS.
const require = createRequire(import.meta.url);
const pack = require('./pack.cjs') as (htmlPath: string, outPath: string) => void;
// The three product families. Each build writes only the page of its own family.
const FAMILIES = ['light', 'power', 'heater'] as const;
/* One product family. */
type Family = typeof FAMILIES[number];
// Returns true when a mode names a product family.
const isFamily = (m: string): m is Family => (FAMILIES as readonly string[]).includes(m);
/* The power favicon: the dark rounded housing of the bar icon with a blue power symbol and a blurred glow. The power build writes it
 * into the <link rel="icon"> of index.html; the light build keeps the bar icon of index.html. */
const POWER_ICON = `data:image/svg+xml,${encodeURIComponent(
  "<svg xmlns='http://www.w3.org/2000/svg' viewBox='0 0 32 32'><defs><linearGradient id='h' x2='0' y2='1'><stop offset='0' stop-color='#2B2E33'/><stop offset='.6' stop-color='#121316'/></linearGradient><filter id='g' x='-50%' y='-50%' width='200%' height='200%'><feGaussianBlur stdDeviation='1.2'/></filter></defs><rect x='1' y='1' width='30' height='30' rx='8' fill='url(#h)' stroke='#fff' stroke-opacity='.16'/><g fill='none' stroke='#3D84F7' stroke-width='2.8' stroke-linecap='round' transform='translate(4 4)'><g opacity='.55' filter='url(#g)'><path d='M12 2v10'/><path d='M18.4 6.6a9 9 0 1 1-12.77.04'/></g><path d='M12 2v10'/><path d='M18.4 6.6a9 9 0 1 1-12.77.04'/></g></svg>",
)}`;
/* The heater favicon: the same dark rounded housing with a blue flame and a blurred glow. The heater build writes it into the
 * <link rel="icon"> of index.html. */
const HEATER_ICON = `data:image/svg+xml,${encodeURIComponent(
  "<svg xmlns='http://www.w3.org/2000/svg' viewBox='0 0 32 32'><defs><linearGradient id='h' x2='0' y2='1'><stop offset='0' stop-color='#2B2E33'/><stop offset='.6' stop-color='#121316'/></linearGradient><filter id='g' x='-50%' y='-50%' width='200%' height='200%'><feGaussianBlur stdDeviation='1.2'/></filter></defs><rect x='1' y='1' width='30' height='30' rx='8' fill='url(#h)' stroke='#fff' stroke-opacity='.16'/><g fill='none' stroke='#3D84F7' stroke-width='2.6' stroke-linecap='round' stroke-linejoin='round' transform='translate(4 4)'><g opacity='.55' filter='url(#g)'><path d='M8.5 14.5A2.5 2.5 0 0 0 11 12c0-1.38-.5-2-1-3-1.072-2.143-.224-4.054 2-6 .5 2.5 2 4.9 4 6.5 2 1.6 3 3.5 3 5.5a7 7 0 1 1-14 0c0-1.153.433-2.294 1-3a2.5 2.5 0 0 0 2.5 2.5z'/></g><path d='M8.5 14.5A2.5 2.5 0 0 0 11 12c0-1.38-.5-2-1-3-1.072-2.143-.224-4.054 2-6 .5 2.5 2 4.9 4 6.5 2 1.6 3 3.5 3 5.5a7 7 0 1 1-14 0c0-1.153.433-2.294 1-3a2.5 2.5 0 0 0 2.5 2.5z'/></g></svg>",
)}`;
/* The favicon that each family build writes into the page head. The light build keeps the bar icon of index.html. */
const FAMILY_ICON: Partial<Record<Family, string>> = { power: POWER_ICON, heater: HEATER_ICON };
/* Matches the one favicon link of index.html with its href. */
const ICON_LINK = /<link rel="icon" href="[^"]*">/;

export default defineConfig(({ command, mode }) => {
  if (!isFamily(mode) && command !== 'serve') {
    throw new Error(`vite build needs --mode light, --mode power, or --mode heater, not --mode ${mode}.`);
  }
  /* fam: the family of this build. A build needs a family mode. The dev server without a family mode uses light. */
  const fam: Family = isFamily(mode) ? mode : 'light';
  // The page that Vite writes, with every script and stylesheet inlined.
  const page = fileURLToPath(new URL(`./dist/${fam}/index.html`, import.meta.url));
  // The file that components/pd_common/CMakeLists.txt embeds in the firmware of this family.
  const out = fileURLToPath(new URL(`../components/pd_common/www/${fam}/index.html.gz`, import.meta.url));
  return {
    plugins: [
      preact(),
      viteSingleFile(),
      {
        // Writes the family favicon into the page head of the power and heater builds. A missing favicon link fails the build.
        name: 'family-icon',
        transformIndexHtml(html: string): string {
          /* icon: the favicon of this family, or undefined for the light build. */
          const icon = FAMILY_ICON[fam];
          if (!icon) return html;
          if (!ICON_LINK.test(html)) throw new Error(`index.html has no <link rel="icon" href="..."> for the ${fam} favicon.`);
          return html.replace(ICON_LINK, `<link rel="icon" href="${icon}">`);
        },
      },
      {
        // Gzips the built page after Vite closes the bundle. A throw here fails the build.
        name: 'pack',
        apply: 'build',
        closeBundle() {
          pack(page, out);
        },
      },
    ],
    // Replaces the build constant that the screens read. ui/src/lib must not read it, because bun test runs without this define.
    define: { __PD_FAMILY__: JSON.stringify(fam) },
    build: {
      target: 'es2020',
      // Stops the CSS minifier from rewriting light-dark() and the plain-color fallback in style.css.
      cssTarget: ['chrome123', 'safari17.5', 'firefox120'],
      modulePreload: { polyfill: false },
      // One page per family, so the output of one build never replaces the page of the other.
      outDir: `dist/${fam}`,
    },
    server: {
      proxy: {
        // The mock device API.
        '/api': 'http://127.0.0.1:8080',
        // The mock firmware upload endpoint.
        '/ota': 'http://127.0.0.1:8080',
        // The mock live connection.
        '/ws': { target: 'ws://127.0.0.1:8080', ws: true },
      },
    },
  };
});
