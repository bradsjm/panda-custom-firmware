// Vite setup for the Panda Status device UI: Preact, one inlined HTML file, and the gzip packing step.
import { createRequire } from 'node:module';
import { fileURLToPath } from 'node:url';
import { defineConfig } from 'vite';
import preact from '@preact/preset-vite';
import { viteSingleFile } from 'vite-plugin-singlefile';

// The packer, loaded as CommonJS.
const require = createRequire(import.meta.url);
const pack = require('./pack.cjs') as (htmlPath: string, outPath: string) => void;
// The page that Vite writes, with every script and stylesheet inlined.
const page = fileURLToPath(new URL('./dist/index.html', import.meta.url));
// The file that components/pd_common/CMakeLists.txt embeds in the firmware.
const out = fileURLToPath(new URL('../components/pd_common/www/index.html.gz', import.meta.url));

export default defineConfig({
  plugins: [
    preact(),
    viteSingleFile(),
    {
      // Gzips the built page after Vite closes the bundle. A throw here fails the build.
      name: 'pack',
      apply: 'build',
      closeBundle() {
        pack(page, out);
      },
    },
  ],
  build: {
    target: 'es2020',
    // Stops the CSS minifier from rewriting light-dark() and the plain-color fallback in style.css.
    cssTarget: ['chrome123', 'safari17.5', 'firefox120'],
    modulePreload: { polyfill: false },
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
});
