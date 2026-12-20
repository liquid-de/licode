// SPDX-License-Identifier: GPL-3.0-or-later
// SPDX-FileCopyrightText: 2026 Licode contributors

// The renderer's requests, checked by the main process before anything
// reaches licode app-server: only the listed methods, only the listed
// parameters with the listed types, and project folders only when the
// person chose them in a native dialog or on the command line.

import { ATTACHMENT_LIMITS } from '../shared/protocol';

type FieldType = 'string' | 'boolean' | 'integer' | 'string-or-null' | 'attachments' | 'answers';

interface Field {
  type: FieldType;
  required?: boolean;
  max?: number; // string length
  values?: readonly string[];
}

const SESSION_ID: Field = { type: 'string', required: true, max: 64 };
const CONTEXT_ID: Field = { type: 'string', required: true, max: 4096 };
const CONTEXT_CONTENT: Field = { type: 'string', required: true, max: 512 * 1024 };
const SHA256: Field = { type: 'string', max: 64 };
const MODES = ['manual', 'accept-edits', 'auto', 'plan', 'bypass'] as const;
const EFFORTS = ['low', 'medium', 'high', 'xhigh', 'max'] as const;
const RUNTIMES = ['claude', 'codex'] as const;

// Every method the renderer may call. `initialize` and `shutdown` belong to
// the main process only.
export const BRIDGE_METHODS: Record<string, Record<string, Field>> = {
  'config/read': {},
  'config/write': {
    allow_bypass_permissions: { type: 'boolean' },
    diff_max_file_bytes: { type: 'integer' },
    diff_max_total_bytes: { type: 'integer' },
    claude_path: { type: 'string', max: 4096 },
    codex_path: { type: 'string', max: 4096 },
    appearance: { type: 'string', values: ['system', 'light', 'dark'] },
    user_name: { type: 'string', max: 64 },
    share_system_prompt: { type: 'boolean' },
    shared_system_prompt: { type: 'string', max: 32768 },
    claude_system_prompt: { type: 'string', max: 32768 },
    codex_system_prompt: { type: 'string', max: 32768 },
  },
  'runtime/check': {
    runtime: { type: 'string', values: RUNTIMES },
    claude_path: { type: 'string', max: 4096 },
    codex_path: { type: 'string', max: 4096 },
  },
  'developer/setEnabled': { enabled: { type: 'boolean', required: true } },
  'project/inspect': {
    directory: { type: 'string', required: true, max: 4096 },
    mode: { type: 'string', values: MODES },
    runtime: { type: 'string', values: RUNTIMES },
  },
  'session/start': {
    parent_session_id: { type: 'string', max: 64 },
    directory: { type: 'string', max: 4096 },
    scratch: { type: 'boolean' },
    save: { type: 'boolean' },
    mode: { type: 'string', values: MODES },
    model: { type: 'string', max: 200 },
    effort: { type: 'string-or-null', values: EFFORTS },
    trust: { type: 'string', values: ['open_restricted', 'trust_project'] },
    always_trust: { type: 'boolean' },
    runtime: { type: 'string', values: RUNTIMES },
    resume: { type: 'string', max: 200 },
  },
  'import/list': {
    what: { type: 'string', values: ['sessions', 'projects', 'skills'] },
    runtime: { type: 'string', values: RUNTIMES },
    limit: { type: 'integer' },
  },
  'import/read': { ref: { type: 'string', required: true, max: 200 } },
  'saved/list': {},
  'saved/read': { id: SESSION_ID },
  'saved/delete': { id: SESSION_ID },
  'recent/list': {},
  'recent/remove': { path: { type: 'string', required: true, max: 4096 } },
  'session/list': {},
  'session/close': { session_id: SESSION_ID },
  'session/clear': { session_id: SESSION_ID },
  'session/setTrust': { session_id: SESSION_ID, trust: { type: 'string', required: true, values: ['open_restricted', 'trust_project'] } },
  'session/events': { session_id: SESSION_ID },
  'session/setModel': { session_id: SESSION_ID, model: { type: 'string', required: true, max: 200 } },
  'session/setMode': { session_id: SESSION_ID, mode: { type: 'string', required: true, values: MODES } },
  'session/setEffort': { session_id: SESSION_ID, effort: { type: 'string-or-null', required: true, values: EFFORTS } },
  'session/compact': { session_id: SESSION_ID },
  'session/requestUsage': { session_id: SESSION_ID },
  'runtime/requestUsage': { runtime: { type: 'string', required: true, values: RUNTIMES } },
  'turn/start': {
    session_id: SESSION_ID,
    text: { type: 'string', required: true, max: 1024 * 1024 },
    attachments: { type: 'attachments' },
  },
  'turn/interrupt': { session_id: SESSION_ID },
  'approval/answer': {
    session_id: SESSION_ID,
    request_id: { type: 'string', required: true, max: 256 },
    decision: { type: 'string', required: true, values: ['allow', 'deny', 'allow_and_switch_mode'] },
    mode: { type: 'string', values: MODES },
    answers: { type: 'answers' },
  },
  'diff/get': { session_id: SESSION_ID, view: { type: 'string', values: ['session', 'working_tree'] } },
  // The session panel. Files are named by the server's ids, never by path;
  // the server looks every id up again and writes only listed files.
  'context/get': { session_id: SESSION_ID },
  'context/read': { session_id: SESSION_ID, id: CONTEXT_ID },
  'context/preview': { session_id: SESSION_ID, id: CONTEXT_ID, content: CONTEXT_CONTENT, base_sha256: SHA256 },
  'context/write': { session_id: SESSION_ID, id: CONTEXT_ID, content: CONTEXT_CONTENT, base_sha256: { ...SHA256, required: true } },
  'context/delete': { session_id: SESSION_ID, id: CONTEXT_ID, base_sha256: { ...SHA256, required: true } },
};

export class BridgeRejection extends Error {}

function isPlainObject(v: unknown): v is Record<string, unknown> {
  if (v === null || typeof v !== 'object' || Array.isArray(v)) return false;
  const proto = Object.getPrototypeOf(v);
  return proto === Object.prototype || proto === null;
}

// Pasted pictures and text files: data the person pasted, never a path. A
// fresh copy with only the known keys, within the server's limits.
function validateAttachments(value: unknown): Record<string, string>[] {
  if (!Array.isArray(value)) throw new BridgeRejection('"attachments" must be a list');
  if (value.length > ATTACHMENT_LIMITS.count) throw new BridgeRejection('too many attachments');
  let total = 0;
  return value.map((item: unknown) => {
    if (!isPlainObject(item)) throw new BridgeRejection('an attachment must be an object');
    const allowed = item.type === 'image' ? ['type', 'name', 'media_type', 'data'] : item.type === 'text' ? ['type', 'name', 'text'] : null;
    if (!allowed) throw new BridgeRejection('an attachment has an unknown type');
    const out: Record<string, string> = {};
    for (const key of Object.keys(item)) {
      if (!allowed.includes(key)) throw new BridgeRejection(`unexpected attachment field "${key}"`);
      const v = item[key];
      if (typeof v !== 'string') throw new BridgeRejection(`attachment "${key}" must be a string`);
      out[key] = v;
    }
    if ((out.name ?? '').length > 255) throw new BridgeRejection('an attachment name is too long');
    if (item.type === 'image') {
      if (!(ATTACHMENT_LIMITS.imageTypes as readonly string[]).includes(out.media_type ?? '')) throw new BridgeRejection('an attachment has an unknown image type');
      if (!out.data || out.data.length > ATTACHMENT_LIMITS.imageBase64Chars || !/^[A-Za-z0-9+/]+={0,2}$/.test(out.data))
        throw new BridgeRejection('an image attachment is empty, too large or not base64');
      total += out.data.length;
    } else {
      if (out.text === undefined || out.text.length > ATTACHMENT_LIMITS.textChars) throw new BridgeRejection('a text attachment is missing or too large');
      total += out.text.length;
    }
    if (total > ATTACHMENT_LIMITS.totalChars) throw new BridgeRejection('the attachments are too large together');
    return out;
  });
}

// Returns a fresh copy of the parameters that are allowed, or throws.
export function validateRequest(
  method: unknown,
  params: unknown,
  grantedDirectories: ReadonlySet<string>,
): { method: string; params: Record<string, unknown> } {
  if (typeof method !== 'string' || !Object.prototype.hasOwnProperty.call(BRIDGE_METHODS, method)) {
    throw new BridgeRejection(`method not allowed: ${String(method).slice(0, 80)}`);
  }
  const schema = BRIDGE_METHODS[method]!;
  const input = params === undefined ? {} : params;
  if (!isPlainObject(input)) throw new BridgeRejection('params must be an object');
  const out: Record<string, unknown> = {};
  for (const key of Object.keys(input)) {
    if (!Object.prototype.hasOwnProperty.call(schema, key)) throw new BridgeRejection(`unexpected parameter "${key}"`);
  }
  for (const [key, field] of Object.entries(schema)) {
    const has = Object.prototype.hasOwnProperty.call(input, key);
    const value = input[key];
    if (!has || value === undefined) {
      if (field.required) throw new BridgeRejection(`missing parameter "${key}"`);
      continue;
    }
    switch (field.type) {
      case 'boolean':
        if (typeof value !== 'boolean') throw new BridgeRejection(`"${key}" must be a boolean`);
        break;
      case 'integer':
        if (typeof value !== 'number' || !Number.isSafeInteger(value) || value < 0)
          throw new BridgeRejection(`"${key}" must be a whole number`);
        break;
      case 'string':
      case 'string-or-null':
        if (value === null && field.type === 'string-or-null') break;
        if (typeof value !== 'string') throw new BridgeRejection(`"${key}" must be a string`);
        if (field.max !== undefined && value.length > field.max) throw new BridgeRejection(`"${key}" is too long`);
        if (field.values && !field.values.includes(value)) throw new BridgeRejection(`"${key}" has an unknown value`);
        break;
      case 'answers':
        if (!Array.isArray(value) || value.length > 100 || value.some((row) =>
          !Array.isArray(row) || row.length > 100 || row.some((item) =>
            !(typeof item === 'string' && item.length <= 32768) &&
            !(typeof item === 'number' && Number.isSafeInteger(item) && item >= 0))))
          throw new BridgeRejection('Invalid question answers');
        break;
      case 'attachments':
        out[key] = validateAttachments(value);
        continue;
    }
    out[key] = value;
  }
  // Project folders: only ones the person picked.
  if ((method === 'session/start' || method === 'project/inspect') && typeof out.directory === 'string') {
    if (!grantedDirectories.has(out.directory)) throw new BridgeRejection('folder was not chosen by the person');
  }
  if (method === 'session/start' && out.directory === undefined && out.scratch !== true) {
    throw new BridgeRejection('session/start needs a chosen folder or scratch');
  }
  return { method, params: out };
}
