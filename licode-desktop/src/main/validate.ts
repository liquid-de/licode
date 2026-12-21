// SPDX-License-Identifier: GPL-3.0-or-later
// SPDX-FileCopyrightText: 2026 Licode contributors

// The renderer's requests, checked by the main process before anything
// reaches licode app-server: only the listed methods, only the listed
// parameters with the listed types, and project folders only when the
// person chose them in a native dialog or on the command line.

import { ATTACHMENT_LIMITS, SIDE_QUESTION_LIMITS } from '../shared/protocol';

type FieldType = 'string' | 'boolean' | 'integer' | 'string-or-null' | 'attachments' | 'answers' | 'side-history' | 'import-skills' | 'import-commands' | 'model-params';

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
const RUNTIMES = ['claude', 'codex', 'gemini', 'local'] as const;
const LOCAL_BACKENDS = ['ollama', 'open-webui'] as const;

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
    gemini_system_prompt: { type: 'string', max: 32768 },
    local_system_prompt: { type: 'string', max: 32768 },
    session_naming: { type: 'boolean' },
    session_naming_prompt: { type: 'string', max: 4096 },
    gemini_api_key: { type: 'string', max: 4096 },
    gemini_base_url: { type: 'string', max: 4096 },
    gemini_default_model: { type: 'string', max: 200 },
    image_provider: { type: 'string', values: ['gpt', 'gemini'] },
    image_provider_fallback: { type: 'boolean' },
    local_backend: { type: 'string', values: LOCAL_BACKENDS },
    ollama_url: { type: 'string', max: 4096 },
    open_webui_url: { type: 'string', max: 4096 },
    open_webui_api_key: { type: 'string', max: 4096 },
    open_terminal_path: { type: 'string', max: 4096 },
    open_terminal_url: { type: 'string', max: 4096 },
    open_terminal_api_key: { type: 'string', max: 4096 },
    local_model_params: { type: 'model-params' },
  },
  'runtime/check': {
    runtime: { type: 'string', values: RUNTIMES },
    claude_path: { type: 'string', max: 4096 },
    codex_path: { type: 'string', max: 4096 },
    gemini_base_url: { type: 'string', max: 4096 },
    gemini_api_key: { type: 'string', max: 4096 },
    local_backend: { type: 'string', values: LOCAL_BACKENDS },
    ollama_url: { type: 'string', max: 4096 },
    open_webui_url: { type: 'string', max: 4096 },
    open_webui_api_key: { type: 'string', max: 4096 },
  },
  'localModels/list': {},
  'localModels/pull': { model: { type: 'string', required: true, max: 200 } },
  'localModels/cancelPull': { pull_id: { type: 'string', required: true, max: 64 } },
  'localModels/delete': { model: { type: 'string', required: true, max: 200 } },
  'skills/list': {},
  'skills/save': {
    slug: { type: 'string', max: 64 },
    name: { type: 'string', required: true, max: 128 },
    description: { type: 'string', max: 512 },
    content: { type: 'string', required: true, max: 65536 },
    enabled: { type: 'boolean' },
    source: { type: 'string', max: 64 },
  },
  'skills/delete': { slug: { type: 'string', required: true, max: 64 } },
  'commands/list': {},
  'commands/save': {
    name: { type: 'string', required: true, max: 64 },
    title: { type: 'string', max: 128 },
    description: { type: 'string', max: 512 },
    content: { type: 'string', required: true, max: 32768 },
    argument_hint: { type: 'string', max: 128 },
    source: { type: 'string', max: 64 },
  },
  'commands/delete': { name: { type: 'string', required: true, max: 64 } },
  'openWebUi/previewImport': {
    source: { type: 'string', required: true, values: ['server', 'json'] },
    json: { type: 'string', max: 2 * 1024 * 1024 },
    url: { type: 'string', max: 4096 },
    api_key: { type: 'string', max: 4096 },
  },
  'openWebUi/applyImport': {
    skills: { type: 'import-skills' },
    commands: { type: 'import-commands' },
    overwrite: { type: 'boolean' },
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
    hide_archived: { type: 'boolean' },
  },
  'import/read': { ref: { type: 'string', required: true, max: 200 } },
  'saved/list': { archived: { type: 'boolean' } },
  'saved/read': { id: SESSION_ID },
  'saved/archive': { id: SESSION_ID },
  'saved/restore': { id: SESSION_ID },
  'saved/delete': { id: SESSION_ID },
  'recent/list': {},
  'recent/remove': { path: { type: 'string', required: true, max: 4096 } },
  'session/list': {},
  'session/close': { session_id: SESSION_ID },
  'session/rename': { session_id: { type: 'string', max: 64 }, id: { type: 'string', max: 64 }, title: { type: 'string', max: 200 } },
  'session/clear': { session_id: SESSION_ID },
  'session/setTrust': { session_id: SESSION_ID, trust: { type: 'string', required: true, values: ['open_restricted', 'trust_project'] } },
  'session/readImage': { session_id: SESSION_ID, id: SESSION_ID },
  'session/events': { session_id: SESSION_ID },
  'session/setModel': { session_id: SESSION_ID, model: { type: 'string', required: true, max: 200 } },
  'session/setMode': { session_id: SESSION_ID, mode: { type: 'string', required: true, values: MODES } },
  'session/setEffort': { session_id: SESSION_ID, effort: { type: 'string-or-null', required: true, values: EFFORTS } },
  'session/compact': { session_id: SESSION_ID },
  'session/requestUsage': { session_id: SESSION_ID },
  'session/sideQuestion': {
    session_id: SESSION_ID,
    text: { type: 'string', required: true, max: SIDE_QUESTION_LIMITS.questionChars },
    history: { type: 'side-history' },
  },
  'runtime/requestUsage': { runtime: { type: 'string', required: true, values: RUNTIMES } },
  'session/editPrompt': {
    session_id: SESSION_ID,
    conversation: { type: 'integer' },
    turn: { type: 'integer', required: true },
    text: { type: 'string', required: true, max: 1024 * 1024 },
    attachments: { type: 'attachments' },
  },
  'turn/start': {
    session_id: SESSION_ID,
    text: { type: 'string', required: true, max: 1024 * 1024 },
    attachments: { type: 'attachments' },
  },
  'turn/interrupt': { session_id: SESSION_ID, turn: { type: 'integer' } },
  'approval/answer': {
    session_id: SESSION_ID,
    request_id: { type: 'string', required: true, max: 256 },
    decision: { type: 'string', required: true, values: ['allow', 'deny', 'allow_and_switch_mode'] },
    mode: { type: 'string', values: MODES },
    answers: { type: 'answers' },
    message: { type: 'string', max: 20000 },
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

function validateImportSkills(value: unknown): Record<string, unknown>[] {
  if (!Array.isArray(value)) throw new BridgeRejection('"skills" must be a list');
  if (value.length > 200) throw new BridgeRejection('too many skills to import');
  const allowed = new Set(['slug', 'name', 'description', 'content', 'enabled', 'source']);
  return value.map((item: unknown) => {
    if (!isPlainObject(item)) throw new BridgeRejection('a skill item must be an object');
    const out: Record<string, unknown> = {};
    for (const key of Object.keys(item)) {
      if (!allowed.has(key)) throw new BridgeRejection(`unexpected skill field "${key}"`);
      const v = item[key];
      if (key === 'enabled') {
        if (typeof v !== 'boolean') throw new BridgeRejection('skill "enabled" must be a boolean');
        out[key] = v;
      } else {
        if (typeof v !== 'string') throw new BridgeRejection(`skill "${key}" must be a string`);
        const max = key === 'content' ? 65536 : key === 'description' ? 512 : key === 'name' ? 128 : 64;
        if (v.length > max) throw new BridgeRejection(`skill "${key}" is too long`);
        out[key] = v;
      }
    }
    if (typeof out.name !== 'string' || typeof out.content !== 'string')
      throw new BridgeRejection('a skill item requires "name" and "content"');
    return out;
  });
}

// Earlier `/btw` questions and answers, sent back as context.
function validateSideHistory(value: unknown): { question: string; response: string }[] {
  if (!Array.isArray(value) || value.length > SIDE_QUESTION_LIMITS.history) throw new BridgeRejection('Invalid side question history');
  return value.map((item: unknown) => {
    if (!isPlainObject(item) || Object.keys(item).length !== 2) throw new BridgeRejection('Invalid side question history');
    const { question, response } = item;
    if (typeof question !== 'string' || question.length > SIDE_QUESTION_LIMITS.questionChars
        || typeof response !== 'string' || response.length > SIDE_QUESTION_LIMITS.responseChars)
      throw new BridgeRejection('Invalid side question history');
    return { question, response };
  });
}

// Shape only; licode checks the ranges and refuses bad values itself.
const MODEL_PARAM_KEYS = new Set(['think', 'reasoning_effort', 'temperature', 'top_p', 'top_k', 'min_p', 'repeat_penalty', 'num_ctx', 'max_tokens', 'seed', 'stop']);
function validateModelParams(value: unknown): Record<string, unknown> {
  if (!isPlainObject(value)) throw new BridgeRejection('"local_model_params" must be an object');
  const models = Object.keys(value);
  if (models.length > 256) throw new BridgeRejection('too many models in "local_model_params"');
  const out: Record<string, unknown> = {};
  for (const model of models) {
    if (!model.trim() || model.length > 256) throw new BridgeRejection('a model name in "local_model_params" is empty or too long');
    const params = value[model];
    if (!isPlainObject(params)) throw new BridgeRejection('model params must be an object');
    const copy: Record<string, unknown> = {};
    for (const key of Object.keys(params)) {
      if (!MODEL_PARAM_KEYS.has(key)) throw new BridgeRejection(`unexpected model param "${key}"`);
      const v = params[key];
      if (key === 'think') {
        if (typeof v !== 'boolean') throw new BridgeRejection('"think" must be a boolean');
      } else if (key === 'reasoning_effort') {
        if (typeof v !== 'string' || v.length > 16) throw new BridgeRejection('"reasoning_effort" must be a string');
      } else if (key === 'stop') {
        if (!Array.isArray(v) || v.length > 8 || !v.every((x) => typeof x === 'string' && x.length <= 64))
          throw new BridgeRejection('"stop" must be up to 8 short strings');
        copy[key] = [...v];
        continue;
      } else if (typeof v !== 'number' || !Number.isFinite(v)) {
        throw new BridgeRejection(`model param "${key}" must be a number`);
      }
      copy[key] = v;
    }
    out[model] = copy;
  }
  return out;
}

function validateImportCommands(value: unknown): Record<string, unknown>[] {
  if (!Array.isArray(value)) throw new BridgeRejection('"commands" must be a list');
  if (value.length > 200) throw new BridgeRejection('too many commands to import');
  const allowed = new Set(['name', 'title', 'description', 'content', 'argument_hint', 'source']);
  return value.map((item: unknown) => {
    if (!isPlainObject(item)) throw new BridgeRejection('a command item must be an object');
    const out: Record<string, unknown> = {};
    for (const key of Object.keys(item)) {
      if (!allowed.has(key)) throw new BridgeRejection(`unexpected command field "${key}"`);
      const v = item[key];
      if (typeof v !== 'string') throw new BridgeRejection(`command "${key}" must be a string`);
      const max = key === 'content' ? 32768 : key === 'description' ? 512 : (key === 'title' || key === 'argument_hint') ? 128 : 64;
      if (v.length > max) throw new BridgeRejection(`command "${key}" is too long`);
      out[key] = v;
    }
    if (typeof out.name !== 'string' || typeof out.content !== 'string')
      throw new BridgeRejection('a command item requires "name" and "content"');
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
      case 'side-history':
        out[key] = validateSideHistory(value);
        continue;
      case 'attachments':
        out[key] = validateAttachments(value);
        continue;
      case 'import-skills':
        out[key] = validateImportSkills(value);
        continue;
      case 'import-commands':
        out[key] = validateImportCommands(value);
        continue;
      case 'model-params':
        out[key] = validateModelParams(value);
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
