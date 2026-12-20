// SPDX-License-Identifier: GPL-3.0-or-later
// SPDX-FileCopyrightText: 2026 Licode contributors

// Bundles the desktop app for Electron:
//   node scripts/build.mjs --out DIR [--test-out DIR]
// DIR receives package.json, main.js, preload.js and renderer/ (the files
// licode-desktop runs). --test-out also builds the E18 hardening check.

import { build } from 'esbuild';
import { copyFileSync, mkdirSync, readFileSync, rmSync, writeFileSync } from 'node:fs';
import { dirname, join, resolve } from 'node:path';
import { fileURLToPath } from 'node:url';

const here = dirname(fileURLToPath(import.meta.url));
const root = resolve(here, '..');

function arg(name) {
  const i = process.argv.indexOf(name);
  return i >= 0 ? resolve(process.argv[i + 1]) : null;
}

const out = arg('--out');
const testOut = arg('--test-out');
if (!out) {
  console.error('usage: node scripts/build.mjs --out DIR [--test-out DIR]');
  process.exit(2);
}

const pkg = JSON.parse(readFileSync(join(root, 'package.json'), 'utf8'));
const common = {
  bundle: true,
  logLevel: 'warning',
  target: 'es2023',
  sourcemap: false,
  legalComments: 'inline',
  define: { 'process.env.NODE_ENV': '"production"' },
};

rmSync(out, { recursive: true, force: true });
mkdirSync(join(out, 'renderer'), { recursive: true });

await build({
  ...common,
  entryPoints: [join(root, 'src/main/index.ts')],
  outfile: join(out, 'main.js'),
  platform: 'node',
  format: 'cjs',
  external: ['electron'],
});
await build({
  ...common,
  entryPoints: [join(root, 'src/preload/preload.ts')],
  outfile: join(out, 'preload.js'),
  // A sandboxed preload may require only 'electron'.
  platform: 'node',
  format: 'cjs',
  external: ['electron'],
});
await build({
  ...common,
  entryPoints: [join(root, 'src/renderer/app.ts')],
  outfile: join(out, 'renderer/app.js'),
  platform: 'browser',
  format: 'iife',
  // Model icons (src/renderer/modelicons.ts), shown through <img> only.
  loader: { '.svg': 'dataurl' },
});
for (const f of ['index.html', 'style.css']) copyFileSync(join(root, 'src/renderer', f), join(out, 'renderer', f));
copyFileSync(join(root, 'src/main/icon.png'), join(out, 'icon.png'));
copyFileSync(join(root, '..', 'LICENSE'), join(out, 'LICENSE'));
copyFileSync(join(root, 'third-party', 'lobe-icons.LICENSE'), join(out, 'lobe-icons.LICENSE'));
writeFileSync(
  join(out, 'package.json'),
  JSON.stringify(
    { name: pkg.name, productName: 'Licode', version: pkg.version, license: pkg.license, private: true, main: 'main.js' },
    null,
    2,
  ) + '\n',
);

if (testOut) {
  rmSync(testOut, { recursive: true, force: true });
  mkdirSync(testOut, { recursive: true });
  await build({
    ...common,
    entryPoints: [join(root, 'test/e18.ts')],
    outfile: join(testOut, 'main.js'),
    platform: 'node',
    format: 'cjs',
    external: ['electron'],
  });
  writeFileSync(
    join(testOut, 'package.json'),
    JSON.stringify({ name: 'licode-desktop-e18', version: pkg.version, private: true, main: 'main.js' }, null, 2) + '\n',
  );
}
