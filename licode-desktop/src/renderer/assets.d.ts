// SPDX-License-Identifier: GPL-3.0-or-later
// SPDX-FileCopyrightText: 2026 Licode contributors

// SVG files are bundled by esbuild as data: URLs (scripts/build.mjs).
declare module '*.svg' {
  const url: string;
  export default url;
}
