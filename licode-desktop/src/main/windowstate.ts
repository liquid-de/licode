// SPDX-License-Identifier: GPL-3.0-or-later
// SPDX-FileCopyrightText: 2026 Licode contributors

// Remembers the main window's position, size and maximized state across runs.
// Stored under XDG_CONFIG_HOME (userData lives on the runtime dir and is wiped).

import { screen, type BrowserWindow } from 'electron';
import * as fs from 'node:fs';
import * as os from 'node:os';
import * as path from 'node:path';

export interface WindowState {
  x?: number;
  y?: number;
  width: number;
  height: number;
  maximized: boolean;
}

const DEFAULT: WindowState = { width: 1180, height: 820, maximized: false };

function stateFile(): string {
  const xdg = process.env.XDG_CONFIG_HOME;
  const base = xdg && path.isAbsolute(xdg) ? xdg : path.join(os.homedir(), '.config');
  return path.join(base, 'licode-desktop', 'window-state.json');
}

const isInt = (v: unknown): v is number => typeof v === 'number' && Number.isFinite(v);

export function loadWindowState(): WindowState {
  try {
    const raw = JSON.parse(fs.readFileSync(stateFile(), 'utf8')) as Partial<WindowState>;
    if (!isInt(raw.width) || !isInt(raw.height)) return { ...DEFAULT };
    const state: WindowState = {
      width: Math.max(720, Math.round(raw.width)),
      height: Math.max(480, Math.round(raw.height)),
      maximized: raw.maximized === true,
    };
    if (isInt(raw.x) && isInt(raw.y)) {
      const x = Math.round(raw.x);
      const y = Math.round(raw.y);
      // Only restore the position if it is still visible on some display.
      const visible = screen.getAllDisplays().some((d) => {
        const a = d.workArea;
        return x < a.x + a.width - 40 && x + state.width > a.x + 40 && y >= a.y - 10 && y < a.y + a.height - 40;
      });
      if (visible) {
        state.x = x;
        state.y = y;
      }
    }
    return state;
  } catch {
    return { ...DEFAULT };
  }
}

function saveWindowState(win: BrowserWindow): void {
  if (win.isDestroyed() || win.isFullScreen() || win.isMinimized()) return;
  const b = win.getNormalBounds();
  const state: WindowState = { x: b.x, y: b.y, width: b.width, height: b.height, maximized: win.isMaximized() };
  try {
    const file = stateFile();
    fs.mkdirSync(path.dirname(file), { recursive: true });
    fs.writeFileSync(file, JSON.stringify(state), { mode: 0o600 });
  } catch {
    // Not worth failing for.
  }
}

// Restores the maximized state and keeps the file current.
export function trackWindowState(win: BrowserWindow, state: WindowState): void {
  if (state.maximized) win.maximize();
  let timer: NodeJS.Timeout | null = null;
  const later = (): void => {
    if (timer) clearTimeout(timer);
    timer = setTimeout(() => saveWindowState(win), 500);
  };
  for (const e of ['resize', 'move', 'maximize', 'unmaximize'] as const) win.on(e as 'resize', later);
  win.on('close', () => {
    if (timer) clearTimeout(timer);
    saveWindowState(win);
  });
}
