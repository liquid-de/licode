// SPDX-License-Identifier: GPL-3.0-or-later
// SPDX-FileCopyrightText: 2026 Licode contributors

// Reads a safe, human-friendly display name for the current OS user in the
// main process so the sandboxed renderer can personalize greetings without
// any Node or filesystem access.

import * as fs from 'node:fs';
import * as os from 'node:os';

export const MAX_DISPLAY_NAME_CHARS = 40;

// Strip C0/C1 control characters and Unicode bidi override/isolate controls.
const UNSAFE_CHARS = /[\u0000-\u001f\u007f-\u009f\u202a-\u202e\u2066-\u2069]/g;

export function sanitizeDisplayName(raw: string): string | null {
  const cleaned = raw.replace(UNSAFE_CHARS, '').replace(/\s+/g, ' ').trim();
  if (!cleaned) return null;
  const chars = Array.from(cleaned);
  return chars.length > MAX_DISPLAY_NAME_CHARS ? chars.slice(0, MAX_DISPLAY_NAME_CHARS).join('').trim() || null : cleaned;
}

function capitalizeWord(word: string): string {
  const chars = Array.from(word);
  if (chars.length === 0) return '';
  return chars[0]!.toLocaleUpperCase() + chars.slice(1).join('');
}

export function extractGecosName(passwdContent: string, uid: number | null, username: string | null): string | null {
  const uidStr = uid !== null && uid >= 0 ? String(uid) : null;
  for (const line of passwdContent.split('\n')) {
    if (!line || line.startsWith('#')) continue;
    const fields = line.split(':');
    if (fields.length < 5) continue;
    const login = fields[0] ?? '';
    const lineUid = fields[2] ?? '';
    const matched = (uidStr !== null && lineUid === uidStr) || (uidStr === null && username !== null && login === username);
    if (!matched) continue;
    const rawGecos = (fields[4] ?? '').split(',')[0] ?? '';
    const expanded = login ? rawGecos.replace(/&/g, capitalizeWord(login)) : rawGecos;
    return sanitizeDisplayName(expanded);
  }
  return null;
}

export function formatGreetingName(gecosName: string | null, username: string | null): string | null {
  const cleanGecos = gecosName ? sanitizeDisplayName(gecosName) : null;
  if (cleanGecos) {
    // Use the given (first) name for a natural, concise greeting.
    const first = cleanGecos.split(' ')[0] ?? '';
    if (first) return first;
  }
  const cleanUser = username ? sanitizeDisplayName(username) : null;
  if (!cleanUser) return null;
  // Title-case simple all-lowercase alphabetic login names (e.g. "mara" -> "Mara").
  if (/^[a-z]+$/.test(cleanUser)) return capitalizeWord(cleanUser);
  return cleanUser;
}

export function readUserDisplayName(): string | null {
  let username: string | null = null;
  let uid: number | null = null;
  try {
    const info = os.userInfo();
    username = info.username || null;
    uid = typeof info.uid === 'number' && info.uid >= 0 ? info.uid : null;
  } catch {
    username = process.env.USER || process.env.LOGNAME || null;
    uid = typeof process.getuid === 'function' ? process.getuid() : null;
  }

  let gecosName: string | null = null;
  if (process.platform !== 'win32' && (uid !== null || username !== null)) {
    try {
      const passwd = fs.readFileSync('/etc/passwd', 'utf8');
      gecosName = extractGecosName(passwd, uid, username);
    } catch {
      // /etc/passwd unavailable; fall back to username.
    }
  }

  return formatGreetingName(gecosName, username);
}
