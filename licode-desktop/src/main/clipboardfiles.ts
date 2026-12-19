// SPDX-License-Identifier: GPL-3.0-or-later
// SPDX-FileCopyrightText: 2026 Licode contributors

// Files the person copied in a file manager, for Ctrl+V in the composer.
// Chromium gives the page no File objects for them on Linux, only their
// URLs. The paths come from the system clipboard, read here: the renderer
// cannot name a file. Only regular files, a few, each within the size limit.

import { clipboard } from 'electron';
import * as fs from 'node:fs';
import * as path from 'node:path';
import { fileURLToPath } from 'node:url';

import { ATTACHMENT_LIMITS, ClipboardFile, MAX_CLIPBOARD_FILE_BYTES } from '../shared/protocol';

async function clipboardUris(): Promise<string[]> {
  const lists: string[] = [];
  const formats = ['text/uri-list', 'x-special/gnome-copied-files'];
  for (const item of await clipboard.read()) {
    for (const format of formats) {
      for (const type of [format, `electron application/osclipboard;format="${format}"`]) {
        if (!item.types.includes(type)) continue;
        try {
          const data = await item.getType(type);
          if ('text' in data) lists.push(await data.text());
        } catch {
          // Format no longer offered.
        }
      }
    }
  }
  return lists
    .join('\n')
    .split(/\r?\n/)
    .map((l) => l.trim())
    .filter((l) => l.startsWith('file://'));
}

export async function readClipboardFiles(): Promise<ClipboardFile[]> {
  const out: ClipboardFile[] = [];
  const seen = new Set<string>();
  for (const uri of await clipboardUris()) {
    if (out.length >= ATTACHMENT_LIMITS.count) break;
    let file: string;
    try {
      file = fileURLToPath(uri);
    } catch {
      continue;
    }
    if (seen.has(file)) continue;
    seen.add(file);
    let fd: number | null = null;
    try {
      // Non-blocking, so a copied FIFO cannot hang the app; checked after opening.
      fd = fs.openSync(file, fs.constants.O_RDONLY | fs.constants.O_NONBLOCK);
      const st = fs.fstatSync(fd);
      if (!st.isFile() || st.size > MAX_CLIPBOARD_FILE_BYTES) continue;
      const data = Buffer.alloc(st.size);
      let read = 0;
      while (read < st.size) {
        const n = fs.readSync(fd, data, read, st.size - read, read);
        if (n <= 0) break;
        read += n;
      }
      out.push({ name: path.basename(file).slice(0, 255), data: new Uint8Array(data.buffer, data.byteOffset, read) });
    } catch {
      // Unreadable: skipped.
    } finally {
      if (fd !== null) fs.closeSync(fd);
    }
  }
  return out;
}
