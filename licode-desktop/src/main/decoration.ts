// SPDX-License-Identifier: GPL-3.0-or-later
// SPDX-FileCopyrightText: 2026 Licode contributors

// The KDE window decoration the title bar copies: button order and size from
// kwinrc, and the button SVGs of the Aurorae theme in use. The renderer cannot
// read files, so the main process reads them here and hands over the text.
//
// The theme is the one in kwinrc ([org.kde.kdecoration2] theme=__aurorae__svg__NAME),
// with its "-dark"/"-light" sibling for each colour scheme. When the decoration is
// not an Aurorae theme (Breeze, for example) or names none, LDE's LiquidGlass
// themes are used if installed; otherwise the renderer paints its own discs.

import fs from 'node:fs';
import os from 'node:os';
import path from 'node:path';

import type { AuroraeMetrics, DecorationInfo, DecorationVariant, Palette, TitleFont } from '../shared/protocol';

const SVG_NAMES = ['close', 'minimize', 'maximize', 'restore', 'decoration'] as const;
const MAX_SVG_BYTES = 4 * 1024 * 1024;
const MAX_CONFIG_BYTES = 1024 * 1024;

// KDE's "Button size" setting, as Aurorae scales its buttons.
const SIZE_FACTORS: Record<string, number> = {
  Tiny: 0.8,
  Small: 0.9,
  Normal: 1.0,
  Large: 1.2,
  VeryLarge: 1.4,
  Huge: 1.6,
  VeryHuge: 1.8,
  Oversized: 2.0,
};

type Env = Record<string, string | undefined>;

function dirList(value: string | undefined, fallback: string[]): string[] {
  const dirs = (value ?? '').split(':').filter((d) => path.isAbsolute(d));
  return dirs.length ? dirs : fallback;
}

function configHome(env: Env): string {
  const v = env.XDG_CONFIG_HOME;
  return v && path.isAbsolute(v) ? v : path.join(env.HOME || os.homedir(), '.config');
}

function dataHome(env: Env): string {
  const v = env.XDG_DATA_HOME;
  return v && path.isAbsolute(v) ? v : path.join(env.HOME || os.homedir(), '.local', 'share');
}

function readSmallFile(file: string, limit: number): string | null {
  try {
    const st = fs.statSync(file);
    if (!st.isFile() || st.size > limit) return null;
    return fs.readFileSync(file, 'utf8');
  } catch {
    return null;
  }
}

// One group of a KConfig file. Later files override earlier ones, as KConfig
// cascades from the system folders to the user's.
export function readConfigGroup(files: string[], group: string): Map<string, string> {
  const out = new Map<string, string>();
  for (const file of files) {
    const text = readSmallFile(file, MAX_CONFIG_BYTES);
    if (text === null) continue;
    let inGroup = false;
    for (const raw of text.split('\n')) {
      const line = raw.trim();
      if (!line || line.startsWith('#')) continue;
      if (line.startsWith('[')) {
        inGroup = line === `[${group}]`;
        continue;
      }
      if (!inGroup) continue;
      const eq = line.indexOf('=');
      if (eq <= 0) continue;
      // Drop KConfig flags such as key[$i].
      const key = line.slice(0, eq).trim().replace(/\[\$[a-z]+\]$/, '');
      out.set(key, line.slice(eq + 1).trim());
    }
  }
  return out;
}

function findTheme(name: string, env: Env): string | null {
  if (!/^[A-Za-z0-9][A-Za-z0-9 ._+-]*$/.test(name)) return null;
  const roots = [dataHome(env), ...dirList(env.XDG_DATA_DIRS, ['/usr/local/share', '/usr/share'])];
  for (const root of roots) {
    const dir = path.join(root, 'aurorae', 'themes', name);
    if (fs.existsSync(path.join(dir, 'close.svg'))) return dir;
  }
  return null;
}

function rgba(value: string | undefined, fallback: string): string {
  const parts = (value ?? '').split(',').map((p) => Number(p.trim()));
  if ((parts.length !== 3 && parts.length !== 4) || parts.some((p) => !Number.isFinite(p) || p < 0 || p > 255)) return fallback;
  const [r, g, b, a = 255] = parts as [number, number, number, number?];
  return `rgba(${r}, ${g}, ${b}, ${(a / 255).toFixed(3)})`;
}

// The theme's <name>rc, read as Aurorae reads it (KWin's
// src/plugins/kdecorations/aurorae/src/lib/themeconfig.cpp), defaults included.
export function readMetrics(rcFile: string): AuroraeMetrics {
  const layout = readConfigGroup([rcFile], 'Layout');
  const general = readConfigGroup([rcFile], 'General');
  const num = (key: string, fallback: number) => {
    const v = Number(layout.get(key));
    return layout.has(key) && Number.isFinite(v) && v >= 0 && v <= 1000 ? v : fallback;
  };
  const buttonWidth = num('ButtonWidth', 20);
  const align = (general.get('TitleAlignment') ?? 'Left').toLowerCase();
  return {
    title_edge: { top: num('TitleEdgeTop', 5), bottom: num('TitleEdgeBottom', 5), left: num('TitleEdgeLeft', 5), right: num('TitleEdgeRight', 5) },
    title_edge_maximized: {
      top: num('TitleEdgeTopMaximized', 0),
      bottom: num('TitleEdgeBottomMaximized', 0),
      left: num('TitleEdgeLeftMaximized', 0),
      right: num('TitleEdgeRightMaximized', 0),
    },
    title_border_left: num('TitleBorderLeft', 5),
    title_border_right: num('TitleBorderRight', 5),
    title_height: num('TitleHeight', 20),
    button_height: num('ButtonHeight', 20),
    button_widths: {
      close: num('ButtonWidthClose', buttonWidth),
      minimize: num('ButtonWidthMinimize', buttonWidth),
      maximize: num('ButtonWidthMaximizeRestore', buttonWidth),
    },
    button_spacing: num('ButtonSpacing', 5),
    button_margin_top: num('ButtonMarginTop', 0),
    button_margin_top_maximized: num('ButtonMarginTopMaximized', 0),
    padding_top: num('PaddingTop', 0),
    active_text_color: rgba(general.get('ActiveTextColor'), 'rgba(0, 0, 0, 1)'),
    inactive_text_color: rgba(general.get('InactiveTextColor'), 'rgba(0, 0, 0, 1)'),
    title_alignment: align === 'center' ? 'center' : align === 'right' ? 'right' : 'left',
  };
}

function readVariant(name: string, env: Env): DecorationVariant | null {
  const dir = findTheme(name, env);
  if (!dir) return null;
  const svgs: Record<string, string> = {};
  for (const n of SVG_NAMES) {
    const text = readSmallFile(path.join(dir, `${n}.svg`), MAX_SVG_BYTES);
    if (text !== null) svgs[n] = text;
  }
  if (!svgs.close) return null;
  return { theme: name, svgs, metrics: readMetrics(path.join(dir, `${name}rc`)) };
}

// A Qt font description: "family,pointSize,pixelSize,styleHint,weight,italic,…".
// Qt 5 wrote weights on a 0–99 scale, Qt 6 on CSS's.
export function parseQtFont(value: string | undefined): TitleFont | null {
  if (!value) return null;
  const parts = value.split(',');
  const family = (parts[0] ?? '').trim();
  const size = Number(parts[1]);
  if (!family || !/^[\p{L}\p{N} ._-]+$/u.test(family)) return null;
  let weight = Number(parts[4]);
  if (!Number.isFinite(weight) || weight <= 0) weight = 400;
  else if (weight < 100) weight = weight >= 87 ? 900 : weight >= 81 ? 800 : weight >= 75 ? 700 : weight >= 63 ? 600 : weight >= 57 ? 500 : weight >= 50 ? 400 : 300;
  return {
    family,
    size_pt: Number.isFinite(size) && size > 0 && size < 100 ? size : 10,
    weight: Math.min(1000, Math.max(100, Math.round(weight))),
    italic: parts[5]?.trim() === '1',
  };
}

// "X-dark" and "X-Light" share the base "X".
function themeBase(name: string): string {
  for (const suffix of ['-light', '-Light', '-dark', '-Dark']) if (name.endsWith(suffix)) return name.slice(0, -suffix.length);
  return name;
}

function pickVariant(configured: string, dark: boolean, env: Env): DecorationVariant | null {
  const candidates: string[] = [];
  if (configured) {
    const base = themeBase(configured);
    const want = dark ? ['-dark', '-Dark'] : ['-light', '-Light'];
    const other = dark ? ['-light', '-Light'] : ['-dark', '-Dark'];
    candidates.push(...want.map((s) => base + s));
    // A theme with no sibling for this scheme is used as it is, unless it is
    // explicitly the other scheme's.
    if (!other.some((s) => configured.endsWith(s))) candidates.push(configured, base);
  }
  candidates.push(dark ? 'LiquidGlass-Dark' : 'LiquidGlass-Light');
  for (const c of [...new Set(candidates)]) {
    const v = readVariant(c, env);
    if (v) return v;
  }
  return null;
}

function buttonOrder(value: string | undefined, fallback: string): string {
  // X close, I minimize, A maximize; other buttons (menu, on all desktops, …)
  // are not offered in Licode's title bar.
  return [...(value ?? fallback)].filter((c) => c === 'X' || c === 'I' || c === 'A').join('');
}

function dataDirs(env: Env): string[] {
  return [dataHome(env), ...dirList(env.XDG_DATA_DIRS, ['/usr/local/share', '/usr/share'])];
}

function kdeglobalsFiles(env: Env): string[] {
  return [...dirList(env.XDG_CONFIG_DIRS, ['/etc/xdg']).reverse().map((d) => path.join(d, 'kdeglobals')), path.join(configHome(env), 'kdeglobals')];
}

function rgb(value: string | undefined): [number, number, number] | null {
  const p = (value ?? '').split(',').map((v) => Number(v.trim()));
  if (p.length < 3 || p.slice(0, 3).some((v) => !Number.isInteger(v) || v < 0 || v > 255)) return null;
  return [p[0]!, p[1]!, p[2]!];
}

function luminance(c: [number, number, number]): number {
  return (0.2126 * c[0] + 0.7152 * c[1] + 0.0722 * c[2]) / 255;
}

// The colours of a colour scheme file (or kdeglobals, which holds the
// active scheme's), when it has the groups the app needs.
export function readPalette(files: string[], scheme: string): { palette: Palette; dark: boolean } | null {
  const view = readConfigGroup(files, 'Colors:View');
  const win = readConfigGroup(files, 'Colors:Window');
  const button = readConfigGroup(files, 'Colors:Button');
  const sel = readConfigGroup(files, 'Colors:Selection');
  const css = (c: [number, number, number] | null, fallback: string) => (c ? `rgb(${c[0]}, ${c[1]}, ${c[2]})` : fallback);
  const bg = rgb(view.get('BackgroundNormal'));
  const text = rgb(view.get('ForegroundNormal'));
  if (!bg || !text) return null;
  const B = css(bg, '');
  return {
    dark: luminance(bg) < 0.5,
    palette: {
      scheme,
      bg: B,
      sidebar: css(rgb(win.get('BackgroundNormal')), B),
      panel: css(rgb(button.get('BackgroundNormal')), B),
      code_bg: css(rgb(view.get('BackgroundAlternate')), B),
      text: css(text, ''),
      muted: css(rgb(view.get('ForegroundInactive')), css(text, '')),
      accent: css(rgb(sel.get('BackgroundNormal')) ?? rgb(view.get('DecorationFocus')), 'rgb(61, 174, 233)'),
      accent_text: css(rgb(sel.get('ForegroundNormal')), 'rgb(255, 255, 255)'),
      link: css(rgb(view.get('ForegroundLink')), 'rgb(41, 128, 185)'),
      danger: css(rgb(view.get('ForegroundNegative')), 'rgb(218, 68, 83)'),
      warn: css(rgb(view.get('ForegroundNeutral')), 'rgb(246, 116, 0)'),
      ok: css(rgb(view.get('ForegroundPositive')), 'rgb(39, 174, 96)'),
    },
  };
}

function findColorScheme(name: string, env: Env): string | null {
  if (!/^[A-Za-z0-9][A-Za-z0-9 ._+-]*$/.test(name)) return null;
  for (const root of dataDirs(env)) {
    const file = path.join(root, 'color-schemes', `${name}.colors`);
    if (fs.existsSync(file)) return file;
  }
  return null;
}

// The colour scheme a look-and-feel package sets (contents/defaults).
function lookAndFeelScheme(id: string | undefined, env: Env): string | null {
  if (!id || !/^[A-Za-z0-9][A-Za-z0-9._-]*$/.test(id)) return null;
  for (const root of dataDirs(env)) {
    const file = path.join(root, 'plasma', 'look-and-feel', id, 'contents', 'defaults');
    if (fs.existsSync(file)) return readConfigGroup([file], 'kdeglobals][General').get('ColorScheme') ?? null;
  }
  return null;
}

// "XDark" and "XLight" (or "X-Dark", "X Light") are the same scheme's modes.
function schemeSibling(name: string, dark: boolean): string | null {
  const m = /^(.*?)([ -]?)(Dark|Light)$/i.exec(name);
  if (m) return `${m[1]}${m[2]}${dark ? 'Dark' : 'Light'}`;
  return dark ? `${name}Dark` : null;
}

// The app's colours for each mode: the schemes of KDE's default dark and light
// look-and-feel packages, else the active scheme (kdeglobals) and its sibling.
export function readPalettes(env: Env = process.env): { dark: Palette | null; light: Palette | null } {
  const globals = kdeglobalsFiles(env);
  const kde = readConfigGroup(globals, 'KDE');
  const active = readConfigGroup(globals, 'General').get('ColorScheme') ?? '';
  const out: { dark: Palette | null; light: Palette | null } = { dark: null, light: null };
  const fromScheme = (name: string | null, dark: boolean) => {
    const file = name ? findColorScheme(name, env) : null;
    const p = file ? readPalette([file], name!) : null;
    return p && p.dark === dark ? p.palette : null;
  };
  for (const dark of [true, false]) {
    const key = dark ? 'dark' : 'light';
    out[key] =
      fromScheme(lookAndFeelScheme(kde.get(dark ? 'DefaultDarkLookAndFeel' : 'DefaultLightLookAndFeel'), env), dark) ??
      fromScheme(active || null, dark) ??
      (active ? fromScheme(schemeSibling(active, dark), dark) : null);
  }
  // The active colours themselves, for their own mode.
  const current = readPalette(globals, active || 'kdeglobals');
  if (current) {
    const key = current.dark ? 'dark' : 'light';
    if (!out[key]) out[key] = current.palette;
    // Its sibling, named after the active scheme's file.
    const other = current.dark ? 'light' : 'dark';
    if (!out[other] && active) out[other] = fromScheme(schemeSibling(active, !current.dark), !current.dark);
  }
  return out;
}

export function readDecoration(env: Env = process.env): DecorationInfo {
  const files = [
    ...dirList(env.XDG_CONFIG_DIRS, ['/etc/xdg']).reverse().map((d) => path.join(d, 'kwinrc')),
    path.join(configHome(env), 'kwinrc'),
  ];
  const group = readConfigGroup(files, 'org.kde.kdecoration2');
  const library = group.get('library') ?? '';
  const aurorae = library.startsWith('org.kde.kwin.aurorae');
  const configured = aurorae ? (group.get('theme') ?? '').replace(/^__aurorae__svg__/, '') : '';
  let left = buttonOrder(group.get('ButtonsOnLeft'), 'MS');
  let right = buttonOrder(group.get('ButtonsOnRight'), 'HIAX');
  if (!left && !right) right = 'IAX';
  // Each button appears once, at its first place.
  const seen = new Set<string>();
  const once = (s: string) => [...s].filter((c) => (seen.has(c) ? false : (seen.add(c), true))).join('');
  left = once(left);
  right = once(right);
  const wm = readConfigGroup(
    [...dirList(env.XDG_CONFIG_DIRS, ['/etc/xdg']).reverse().map((d) => path.join(d, 'kdeglobals')), path.join(configHome(env), 'kdeglobals')],
    'WM',
  );
  return {
    library,
    configured_theme: configured,
    buttons_left: left,
    buttons_right: right,
    size_factor: SIZE_FACTORS[group.get('ButtonSize') ?? 'Normal'] ?? 1,
    title_font: parseQtFont(wm.get('activeFont')),
    ui_font: parseQtFont(readConfigGroup(kdeglobalsFiles(env), 'General').get('font')),
    mono_font: parseQtFont(readConfigGroup(kdeglobalsFiles(env), 'General').get('fixed')),
    colors: readPalettes(env),
    dark: pickVariant(configured, true, env),
    light: pickVariant(configured, false, env),
  };
}
