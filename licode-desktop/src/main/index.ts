// SPDX-License-Identifier: GPL-3.0-or-later
// SPDX-FileCopyrightText: 2026 Licode contributors

// Entry point of the Licode desktop app (`licode-desktop [DIR]`).

import { app, dialog } from 'electron';
import * as path from 'node:path';

import { findAppServer } from './appserver';
import { Desktop, directoryArgument, prepareApp } from './desktop';

// Chromium state stays off persistent storage where a runtime folder
// exists; Licode keeps no session content anyway.
const runtimeDir = process.env.XDG_RUNTIME_DIR;
if (runtimeDir && path.isAbsolute(runtimeDir)) {
  app.setPath('userData', path.join(runtimeDir, 'licode-desktop'));
  app.setPath('sessionData', path.join(runtimeDir, 'licode-desktop'));
}
app.setName('Licode');
app.setDesktopName('org.kde.licode.desktop');
prepareApp();

function folderArguments(argv: string[], cwd: string): string[] {
  const out: string[] = [];
  for (const a of argv) {
    const d = directoryArgument(a, cwd);
    if (d) out.push(d);
  }
  return out;
}

if (process.getuid?.() === 0 && (process.env.SUDO_USER || process.env.KDESU_USER)) {
  process.stderr.write('licode-desktop: refusing to run as root through sudo/kdesu.\n');
  app.exit(1);
} else if (!app.requestSingleInstanceLock()) {
  app.exit(0);
} else {
  // argv: electron, the app folder, then the person's arguments.
  const appDir = app.getAppPath();
  const args = process.argv.slice(1).filter((a) => path.resolve(a) !== appDir);
  const serverPath = findAppServer();
  const desktop = new Desktop({
    rendererDir: path.join(__dirname, 'renderer'),
    preloadPath: path.join(__dirname, 'preload.js'),
    serverPath: serverPath ?? '',
    initialDirectories: folderArguments(args, process.cwd()),
    devTools: process.env.LICODE_DESKTOP_DEVTOOLS === '1',
  });
  desktop.installLifetime();
  app.on('second-instance', (_e, argv, cwd) => desktop.openFromSecondInstance(argv.slice(1), cwd));
  app.whenReady().then(async () => {
    if (!serverPath) {
      dialog.showErrorBox(
        'Licode',
        'The licode command was not found. Install Licode, or start licode-desktop with the launcher that the build creates.',
      );
      app.exit(5);
      return;
    }
    await desktop.start();
  });
}
