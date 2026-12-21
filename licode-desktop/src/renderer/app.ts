// SPDX-License-Identifier: GPL-3.0-or-later
// SPDX-FileCopyrightText: 2026 Licode contributors

// The Licode desktop interface. It only displays what licode app-server
// sends and sends the person's requests back; every check (trust, modes,
// approvals, redaction) happens in the server. Runtime text is untrusted
// and always inserted as text.

import type {
  Approval,
  ApprovalOption,
  AttachmentSummary,
  ImportedSession,
  ImportedTranscript,
  LocalModelPullProgress,
  LocalModelPullResult,
  LocalModelParams,
  LocalModelsListResult,
  ModelInfo,
  NativeCommand,
  NativeSkill,
  OpenWebUiImportApplyResult,
  OpenWebUiImportPreview,
  RuntimeName,
  BridgeResult,
  ContextFile,
  ContextFileContent,
  ContextPreview,
  ContextStatus,
  DiffFile,
  DiffView,
  EditPromptParams,
  LicodeBridge,
  Notification,
  ProjectSource,
  PromptAttachment,
  PromptCommand,
  RpcError,
  RuntimeCheck,
  SessionContextInfo,
  AssistantImage,
  SessionEvent,
  SessionSnapshot,
  TrustInfo,
  UsageReport,
  UserConfig,
} from '../shared/protocol';
import { acceptFiles, addFiles, renderTray, sentChips } from './attachments';
import { $, append, Child, clear, h, visibleText } from './dom';
import { formatGreeting } from './greetings';
import { copyButton, renderMarkdown } from './markdown';
import { icon } from './icons';
import { appIcon, modelIcon, runtimeIcon } from './modelicons';
import { TitleBar } from './titlebar';
import { commandInput } from './promptcommands';
import { cleanedParams, countModified, modelParamsEditor } from './modelparams';
import { finishDictation, dictationControl } from './dictation';
import { hideTooltip, initTooltips } from './tooltip';
import { parseBtw, SidePane } from './sidequestions';

declare global {
  interface Window {
    licode: LicodeBridge;
  }
}

const bridge = window.licode;
const MAX_DEBUG_EVENTS = 5000;

interface QueuedPrompt {
  text: string;
  attachments: PromptAttachment[];
  error?: string;
}

interface SessionUI {
  snap: SessionSnapshot;
  transcript: HTMLElement;
  events: SessionEvent[]; // Developer mode view, memory only
  turnErrors: Set<string>;
  approvals: Approval[];
  stream: { el: HTMLElement; text: string } | null;
  tools: Map<string, HTMLElement>;
  draft: string;
  promptSuggestion: string;
  usage: UsageReport | null;
  // The first prompt's first line: the session's name in the sidebar.
  title: string;
  changes: { added: number; removed: number; files: number } | null;
  // The session panel: what context/get last said, the Session diff's
  // files (Outputs) and which parts are expanded.
  context: SessionContextInfo | null;
  contextError: string;
  outputs: DiffFile[] | null;
  showAllOutputs: boolean;
  connectorsOpen: boolean;
  // The current turn's answer: one message holding its text and tool calls.
  response: HTMLElement | null;
  responseText: string[];
  activity: HTMLElement | null;
  compacting: boolean;
  promptQueue: QueuedPrompt[];
  sendingPrompt: QueuedPrompt | null;
  interruptingForPrompt: boolean;
  submittingDraft: boolean;
  answeringPlan?: boolean;
  // Pasted pictures and files waiting in the composer.
  attachments: PromptAttachment[];
  outgoing: QueuedPrompt[];
  editor?: { cancel: () => void; sending: boolean };
  // The `/btw` pane: side questions beside the conversation, memory only.
  side: SidePane;
}

const sessions = new Map<string, SessionUI>();
// Pictures and files pasted on the welcome screen, sent with the first prompt.
const welcomeAttachments: PromptAttachment[] = [];
// The runtime and model a new chat or project starts with (picked on the
// welcome screen's model button), and the models each runtime offers.
let preferred: { runtime: RuntimeName; model: string; effort: string } = { runtime: 'claude', model: '', effort: '' };
let claudeModels: ModelInfo[] = [];
let codexModels: ModelInfo[] = [];
let codexUsable = false;
let geminiModels: ModelInfo[] = [];
let geminiUsable = false;
let localModels: ModelInfo[] = [];
let localUsable = false;
let localModelsData: LocalModelsListResult | null = null;
let nativeCommands: NativeCommand[] = [];
const activePulls = new Map<string, LocalModelPullProgress>();
let pullProgressListener: ((p: LocalModelPullProgress) => void) | null = null;
interface SavedSession {
  id: string;
  title: string;
  directory: string;
  directory_exists: boolean;
  runtime: RuntimeName;
  model: string;
  effort: string;
}
interface RecentFolder {
  path: string;
  display: string;
  exists: boolean;
  last_used: string;
}
let savedSessions: SavedSession[] = [];
let recentFolders: RecentFolder[] = [];
const openingSaved = new Set<string>();
let imported: ImportedSession[] = [];
let importedTotal = 0;
let importedRequest = 0;
let current: string | null = null;
let developerMode = false;
let serverDown = false;
let debugListener: ((e: SessionEvent) => void) | null = null;

// ------------------------------------------------------------------ helpers

async function call<T = any>(method: string, params: Record<string, unknown> = {}): Promise<BridgeResult<T>> {
  try {
    return await bridge.request<T>(method, params);
  } catch (e) {
    return { ok: false, error: { code: -32603, message: String(e) } };
  }
}

function openLink(url: string): void {
  void bridge.openExternal(url);
}

function relativeTo(base: string, p: string): string {
  if (p.startsWith(base + '/')) return p.slice(base.length + 1);
  return p;
}

function plural(n: number, one: string, many = one + 's'): string {
  return `${n} ${n === 1 ? one : many}`;
}

function formatTokens(n: number): string {
  if (n >= 1_000_000) return `${(n / 1_000_000).toFixed(1)}M`;
  if (n >= 1000) return `${(n / 1000).toFixed(1)}k`;
  return String(n);
}

function formatBytes(bytes: number): string {
  if (!Number.isFinite(bytes) || bytes <= 0) return '0 B';
  const units = ['B', 'KB', 'MB', 'GB', 'TB'];
  let v = bytes;
  let i = 0;
  while (v >= 1024 && i < units.length - 1) {
    v /= 1024;
    i++;
  }
  return `${v >= 10 || i === 0 ? v.toFixed(0) : v.toFixed(1)} ${units[i]}`;
}

function stateLabel(s: SessionSnapshot, ui: SessionUI): string {
  if (ui.approvals.length) return 'Waiting for you';
  switch (s.state) {
    case 'starting':
      return 'Starting…';
    case 'idle':
      return 'Ready';
    case 'busy':
      return 'Working…';
    case 'interrupting':
      return 'Interrupting…';
    case 'ended':
      return 'Stopped';
  }
}

function runtimeTitle(name: string): string {
  if (name === 'codex') return 'Codex';
  if (name === 'gemini') return 'Gemini';
  if (name === 'local') return 'Local Models';
  return 'Claude Code';
}

function rt(ui: SessionUI): string {
  return runtimeTitle(ui.snap.runtime.name);
}

function errorText(e: RpcError): string {
  return e.data?.message ?? e.message;
}

// Through the bridge: the renderer itself may not write to the clipboard.
async function copyText(text: string): Promise<boolean> {
  try {
    return await bridge.copyText(text);
  } catch {
    return false;
  }
}

// One stable random seed per app launch so the welcome screen and empty chat
// hero stay consistent and smoothly personalize once the user's name arrives.
const greetingSeed = Math.random();
let greetingName: string | null = null;

function greeting(): string {
  return formatGreeting(new Date().getHours(), greetingName, greetingSeed);
}

function updateGreetingHeadings(): void {
  const text = greeting();
  const welcomeTitle = document.getElementById('welcome-title');
  if (welcomeTitle) welcomeTitle.textContent = text;
  const emptyTitle = document.querySelector<HTMLElement>('.empty-hero .hero h1');
  if (emptyTitle) emptyTitle.textContent = text;
}

function setGreetingName(name: string | null | undefined): void {
  const clean = typeof name === 'string' ? visibleText(name.trim()) : '';
  greetingName = clean || null;
  updateGreetingHeadings();
  const label = document.getElementById('user-menu-label');
  if (label) label.textContent = greetingName || 'Settings';
}

let promptedForName = false;

async function promptForProfileName(): Promise<void> {
  if (promptedForName) return;
  const dialog = document.getElementById('dialog') as HTMLDialogElement | null;
  if (dialog?.open) return;
  promptedForName = true;
  let suggestion = '';
  try {
    const osName = await bridge.userName();
    if (typeof osName === 'string' && osName.trim()) suggestion = visibleText(osName.trim());
  } catch {
    // No OS suggestion available.
  }
  const chosen = await showDialog<string | null>(
    'Welcome to Licode',
    (_body, close) => {
      const input = h('input', { type: 'text', id: 'profile-name-prompt' }) as HTMLInputElement;
      input.maxLength = 64;
      input.placeholder = suggestion ? `e.g. ${suggestion}` : 'Your name';
      const submit = () => {
        const val = input.value.trim();
        if (val) close(val);
      };
      input.addEventListener('keydown', (e) => {
        if (e.key === 'Enter') {
          e.preventDefault();
          submit();
        }
      });
      queueMicrotask(() => input.focus());
      return [
        h('p', null, 'What should Licode call you?'),
        input,
        h('p', { class: 'muted small' }, 'Saved in your Licode profile. You can change it anytime in Settings.'),
        buttonRow(
          h('button', { type: 'button', onclick: () => close(null) }, 'Skip'),
          h('button', { type: 'button', class: 'primary', onclick: submit }, 'Save'),
        ),
      ];
    },
    null,
  );
  if (!chosen) return;
  const clean = visibleText(chosen.trim());
  if (!clean) return;
  const saved = await call<UserConfig>('config/write', { user_name: clean });
  if (saved.ok) setGreetingName(saved.result.user_name ?? clean);
  else setGreetingName(clean);
}

async function refreshUserName(): Promise<void> {
  try {
    const r = await call<UserConfig>('config/read', {});
    if (!r.ok) return;
    const saved = typeof r.result.user_name === 'string' ? r.result.user_name.trim() : '';
    if (saved) {
      setGreetingName(saved);
      return;
    }
    await promptForProfileName();
  } catch {
    // Fall back to the anonymous time-of-day greeting.
  }
}

// The offered model in use: by its value or resolved name, else by an
// alias inside the full name ("haiku" in "claude-haiku-5-5").
function currentModelOf(s: SessionSnapshot): SessionSnapshot['models'][number] | undefined {
  return (
    s.models.find((x) => x.value === s.model || x.resolved_model === s.model) ??
    s.models.find((x) => x.value !== 'default' && x.value.length > 2 && s.model.toLowerCase().includes(x.value.toLowerCase()))
  );
}

function modelLabel(s: SessionSnapshot): string {
  return currentModelOf(s)?.display_name || s.model || 'Default model';
}

function isNearBottom(el: HTMLElement): boolean {
  return el.scrollHeight - el.scrollTop - el.clientHeight < 80;
}

// ------------------------------------------------------------------ dialogs

const dialogEl = $('#dialog') as HTMLDialogElement;

// Shows a modal dialog; resolves with the value passed to close().
function showDialog<T>(
  title: string,
  build: (body: HTMLElement, close: (v: T) => void) => Child[] | void,
  fallback: T,
  kind: boolean | 'settings' | 'search' | 'editor' = false,
  nested = false,
): Promise<T> {
  return new Promise<T>((resolve) => {
    const dialog = nested ? h('dialog') : dialogEl;
    if (nested) document.body.appendChild(dialog);
    if (dialog.open) dialog.close();
    clear(dialog);
    dialog.className = typeof kind === 'string' ? kind : kind ? 'wide' : '';
    let value = fallback;
    let done = false;
    const close = (v: T) => {
      value = v;
      dialog.close();
    };
    const titleId = nested ? 'nested-dialog-title' : 'dialog-title';
    dialog.setAttribute('aria-labelledby', titleId);
    const body = h('div', { class: 'dialog-body' });
    const header = h(
      'header',
      { class: 'dialog-header' },
      h('h2', { id: titleId }, title),
      h('button', { class: 'tool-button', tooltip: 'Close', 'aria-label': 'Close', onclick: () => close(fallback) }, icon('close')),
    );
    append(dialog, header, body);
    const extra = build(body, close);
    if (extra) append(body, ...extra);
    dialog.addEventListener(
      'close',
      () => {
        if (done) return;
        done = true;
        if (nested) dialog.remove();
        resolve(value);
      },
      { once: true },
    );
    dialog.showModal();
    hideTooltip();
  });
}

function buttonRow(...buttons: HTMLElement[]): HTMLElement {
  return h('div', { class: 'button-row' }, ...buttons);
}

async function showLaunchError(error: RpcError): Promise<void> {
  const code = error.data?.exit_code;
  const kind = error.data?.kind;
  const wantSettings = await showDialog<boolean>(
    'Cannot start the session',
    (_body, close) => [
      h('p', null, visibleText(errorText(error))),
      code !== undefined ? h('p', { class: 'muted' }, `Exit code ${code}${kind ? ` · ${kind}` : ''} — the same check as licode -p.`) : null,
      buttonRow(
        h('button', { onclick: () => close(true) }, 'Provider settings…'),
        h('button', { class: 'primary', onclick: () => close(false) }, 'Close'),
      ),
    ],
    false,
  );
  if (wantSettings) await openSettings();
}

function sourceList(sources: ProjectSource[]): HTMLElement {
  return h(
    'ul',
    { class: 'source-list' },
    ...sources.map((s) =>
      h(
        'li',
        null,
        h('code', null, visibleText(s.path)),
        h('span', { class: 'muted' }, ` ${s.kind}`),
        s.executable ? h('span', { class: 'badge warn' }, 'can run commands or change routing') : null,
      ),
    ),
  );
}

// The trust prompt: what the runtime would load from this folder.
type TrustDecision = { trust: 'open_restricted' | 'trust_project'; always_trust?: boolean };

function trustPrompt(directory: string, sources: ProjectSource[], trust: TrustInfo, runtime: RuntimeName = preferred.runtime): Promise<TrustDecision | null> {
  const name = runtimeTitle(runtime);
  return showDialog<TrustDecision | null>(
    `This folder has configuration ${name} would load`,
    (_body, close) => {
      const alwaysTrust = h('input', { type: 'checkbox', disabled: !trust.trust_project_available });
      const openBtn = h('button', { class: 'primary', onclick: () => close({ trust: 'open_restricted' }) }, 'Open restricted');
      queueMicrotask(() => openBtn.focus());
      return [
        h('p', null, h('code', null, visibleText(directory))),
        sourceList(sources),
        h(
          'p',
          null,
          `Open restricted keeps all of it inactive: ${name} starts without the project’s instructions, settings, hooks, MCP servers or helpers.`,
        ),
        trust.trust_project_available
          ? h('p', null, 'Trust project loads the project instruction files. Project hooks, MCP servers, skills, rules and settings stay inactive.')
          : h('p', { class: 'muted' }, trust.trust_project_unavailable_reason),
        h('label', { class: 'toggle' }, alwaysTrust, 'Always trust this folder on any model'),
        buttonRow(
          h('button', { onclick: () => close(null) }, 'Cancel'),
          h(
            'button',
            {
              disabled: !trust.trust_project_available,
              onclick: () => close({ trust: 'trust_project', always_trust: alwaysTrust.checked }),
              tooltip: trust.trust_project_available ? '' : trust.trust_project_unavailable_reason,
            },
            'Trust project',
          ),
          openBtn,
        ),
      ];
    },
    null,
  );
}

// ------------------------------------------------------------------ sessions

// `extra`: runtime, model or resume for this start; otherwise the runtime
// and model picked on the welcome screen.
function startChoice(extra: Record<string, unknown> = {}): Record<string, unknown> {
  const out: Record<string, unknown> = { ...extra };
  if (!out.runtime && !out.resume) {
    out.runtime = preferred.runtime;
    if (preferred.model && !out.model) out.model = preferred.model;
    if (preferred.effort && out.effort === undefined) out.effort = preferred.effort;
  }
  return out;
}

async function openProject(directory?: string | null, prompt?: string, extra: Record<string, unknown> = {}, attachments: PromptAttachment[] = [], replaceId?: string): Promise<void> {
  if (serverDown) return;
  const dir = directory ?? (await bridge.chooseDirectory());
  if (!dir) return;
  const choice = startChoice(extra);
  const runtime = (choice.runtime ?? String(choice.resume ?? '').split(':')[0] ?? 'claude') as RuntimeName;
  const inspect = await call('project/inspect', { directory: dir, runtime });
  if (!inspect.ok) {
    await showLaunchError(inspect.error);
    return;
  }
  const info = inspect.result;
  if (!info.ok) {
    await showLaunchError({ code: -32001, message: info.message, data: info });
    return;
  }
  const params: Record<string, unknown> = { directory: dir, save: true, ...choice };
  if (info.trust.required && !params.trust) {
    const decision = await trustPrompt(info.project.launch_dir, info.sources, info.trust, runtime);
    if (!decision) return;
    Object.assign(params, decision);
  }
  await startSession(params, prompt, attachments, replaceId);
}

async function newChat(prompt?: string, extra: Record<string, unknown> = {}, attachments: PromptAttachment[] = [], replaceId?: string): Promise<void> {
  if (serverDown) return;
  await startSession({ scratch: true, ...startChoice(extra) }, prompt, attachments, replaceId);
}

function replaceSessionInOrder(oldId: string, newId: string): void {
  const newUi = sessions.get(newId);
  if (!newUi || !sessions.has(oldId)) return;
  const entries = [...sessions.entries()];
  sessions.clear();
  for (const [k, v] of entries) {
    if (k === oldId) sessions.set(newId, newUi);
    else if (k !== newId) sessions.set(k, v);
  }
}

async function startSession(params: Record<string, unknown>, prompt?: string, attachments: PromptAttachment[] = [], replaceId?: string): Promise<void> {
  setBusyCursor(true);
  const r = await call<{ session: SessionSnapshot }>('session/start', params);
  setBusyCursor(false);
  if (!r.ok) {
    if (r.error.data?.kind === 'trust_required' && r.error.data.sources && r.error.data.trust) {
      // The folder changed since it was inspected: ask again.
      const decision = await trustPrompt(String(params.directory), r.error.data.sources, r.error.data.trust, (params.runtime as RuntimeName) ?? 'claude');
      if (decision) await startSession({ ...params, ...decision }, prompt, attachments, replaceId);
      return;
    }
    await showLaunchError(r.error);
    return;
  }
  const snap = r.result.session;
  const ui = registerSession(snap);
  if (replaceId && sessions.has(replaceId)) {
    const old = sessions.get(replaceId)!;
    if (old.snap.turn_count === 0 && old.snap.state !== 'busy' && old.snap.state !== 'interrupting') {
      const activeInput = current === replaceId ? document.querySelector<HTMLTextAreaElement>('#composer-input') : null;
      const draft = activeInput ? activeInput.value : old.draft;
      const files = old.attachments.slice();
      replaceSessionInOrder(replaceId, snap.session_id);
      ui.draft = draft;
      ui.attachments.push(...files);
      ui.promptQueue.push(...old.promptQueue.filter((prompt) => prompt !== old.sendingPrompt));
      old.promptQueue.length = 0;
      if (current === replaceId) current = snap.session_id;
      const dispose = old.snap.saved_id
        ? call('saved/delete', { id: old.snap.saved_id })
        : call('session/close', { session_id: replaceId });
      void dispose.then(() => { void refreshSaved(); });
      void refreshRecent();
      renderSidebar();
      renderMain();
      void drainPromptQueue(ui);
      return;
    }
  }
  if (typeof params.resume === 'string' && params.resume.startsWith('saved:')) {
    const history = await call<{ events: SessionEvent[]; truncated: boolean }>('saved/read', { id: snap.saved_id });
    if (history.ok) {
      const live = ui.events.slice();
      clear(ui.transcript);
      ui.events = [];
      ui.stream = null;
      ui.response = null;
      ui.tools.clear();
      if (history.result.truncated) notice(ui, 'info', 'Earlier messages were truncated.');
      for (const event of [...history.result.events, ...live]) onEvent(ui, event);
      updateEditButtons(ui);
    } else notice(ui, 'error', errorText(history.error));
  }
  void refreshSaved();
  void refreshRecent();
  if (prompt?.trim() || attachments.length) {
    ui.promptQueue.push({ text: prompt ?? '', attachments });
  }
  selectSession(snap.session_id);
  void drainPromptQueue(ui);
}

function registerSession(snap: SessionSnapshot): SessionUI {
  if (!sessions.has(snap.session_id)) {
    sessions.set(snap.session_id, {
      snap,
      transcript: h('div', { class: 'transcript', role: 'log', 'aria-live': 'polite', 'aria-label': 'Transcript' }),
      events: [],
      turnErrors: new Set(),
      approvals: [],
      stream: null,
      tools: new Map(),
      draft: '',
      promptSuggestion: '',
      usage: null,
      title: '',
      changes: null,
      context: null,
      contextError: '',
      outputs: null,
      showAllOutputs: false,
      connectorsOpen: false,
      response: null,
      responseText: [],
      activity: null,
      compacting: false,
      promptQueue: [],
      sendingPrompt: null,
      interruptingForPrompt: false,
      submittingDraft: false,
      attachments: [],
      outgoing: [],
      side: sidePane(snap.session_id),
    });
    const ui = sessions.get(snap.session_id)!;
    ui.side.setUnavailable(sideUnavailable(snap));
    for (const note of snap.capture_notes) notice(ui, 'info', `Diff baseline: ${note}`);
    if (snap.resumed_from) notice(ui, 'info', `Continuing ${snap.resumed_from} from your ${runtimeTitle(snap.runtime.name)} history. Licode works on a copy; the original session is not changed.`);
    void refreshChanges(ui);
    void refreshContext(ui);
  }
  const ui = sessions.get(snap.session_id)!;
  return ui;
}

function sidePane(sessionId: string): SidePane {
  return new SidePane({
    ask: async (text, history) => {
      const r = await call<{ request_id: string }>('session/sideQuestion', { session_id: sessionId, text, history });
      return r.ok ? { ok: true, requestId: r.result.request_id } : { ok: false, error: errorText(r.error) };
    },
    openLink,
    copy: copyText,
    toggled: (open) => {
      if (sessionId !== current) return;
      layoutSidePane(sessions.get(sessionId));
      // Room for the conversation first: the Session panel makes way.
      const column = document.querySelector<HTMLElement>('#session-view > .session-column');
      if (open && column && column.clientWidth < 520 && panelShown('details')) togglePanel('details');
    },
  });
}

// Why `/btw` can't be used in this session now, or ''.
function sideUnavailable(snap: SessionSnapshot): string {
  if (snap.runtime.name === 'codex') return 'Side questions are not available for Codex yet';
  if (snap.state === 'ended') return `${runtimeTitle(snap.runtime.name)} has stopped`;
  return '';
}

// Shows the current session's `/btw` pane beside the conversation, or hides it.
function layoutSidePane(ui: SessionUI | undefined): void {
  const view = $('#session-view');
  for (const pane of Array.from(view.querySelectorAll(':scope > .side-pane'))) {
    if (!ui || pane !== ui.side.el || !ui.side.open) pane.remove();
  }
  if (ui?.side.open && ui.side.el.parentElement !== view) view.appendChild(ui.side.el);
  document.body.classList.toggle('side-pane-open', !!ui?.side.open);
}

function setBusyCursor(on: boolean): void {
  document.body.classList.toggle('waiting', on);
}

function selectSession(id: string | null): void {
  if (current && sessions.has(current)) {
    const draft = document.querySelector<HTMLTextAreaElement>('#composer-input');
    if (draft) sessions.get(current)!.draft = draft.value;
  }
  current = id;
  renderSidebar();
  renderMain();
}

function forgetClosedSession(id: string): void {
  const ui = sessions.get(id);
  if (!ui) return;
  finishActivity(ui);
  sessions.delete(id);
  void refreshSaved();
  void refreshRecent();
  if (current === id) current = sessions.keys().next().value ?? null;
  renderSidebar();
  renderMain();
}

// ------------------------------------------------------------------ sidebar

const collapsedGroups = new Set<string>();
const expandedGroups = new Set<string>();
const GROUP_LIMIT = 8;

function sessionTitle(ui: SessionUI): string {
  return ui.snap.title || ui.title || (ui.snap.scratch ? ui.snap.label : 'New session');
}

function folderName(dir: string): string {
  const parts = dir.split('/').filter(Boolean);
  return parts[parts.length - 1] ?? dir;
}

// Sidebar order, kept between runs: group keys, and item keys per group.
// Anything not listed keeps its default place after the listed ones.
interface SidebarOrder { groups: string[]; items: Record<string, string[]> }

function loadOrder(): SidebarOrder {
  try {
    const o = JSON.parse(store('licode.sidebarOrder') ?? '');
    if (o && Array.isArray(o.groups) && o.items && typeof o.items === 'object') return o;
  } catch { /* no saved order */ }
  return { groups: [], items: {} };
}

function byOrder<T>(list: T[], keys: string[] | undefined, key: (t: T) => string): T[] {
  const order = keys ?? [];
  const rank = (t: T): number => {
    const i = order.indexOf(key(t));
    return i < 0 ? order.length : i;
  };
  return list.map((t, i) => [t, i] as const).sort((a, b) => rank(a[0]) - rank(b[0]) || a[1] - b[1]).map(([t]) => t);
}

let dragging: { kind: 'group' | 'item'; group: string; key: string } | null = null;

function clearDropMarks(): void {
  document.querySelectorAll('.drop-before, .drop-after').forEach(n => n.classList.remove('drop-before', 'drop-after'));
}

// Makes el draggable among its siblings that carry data-drag-key. Items only
// move inside their own group; groups only among groups.
function dragSource(el: HTMLElement, kind: 'group' | 'item', group: string, key: string): void {
  el.draggable = true;
  el.dataset.dragKey = key;
  const accepts = (): boolean => !!dragging && dragging.kind === kind && dragging.group === group && dragging.key !== key;
  const placeAfter = (e: DragEvent): boolean => {
    const r = el.getBoundingClientRect();
    return e.clientY > r.top + r.height / 2;
  };
  el.addEventListener('dragstart', e => {
    e.stopPropagation();
    dragging = { kind, group, key };
    if (e.dataTransfer) {
      e.dataTransfer.effectAllowed = 'move';
      e.dataTransfer.setData('text/plain', key);
    }
    el.classList.add('dragging');
  });
  el.addEventListener('dragend', () => {
    dragging = null;
    el.classList.remove('dragging');
    clearDropMarks();
  });
  el.addEventListener('dragover', e => {
    if (!accepts()) return;
    e.preventDefault();
    e.stopPropagation();
    clearDropMarks();
    el.classList.add(placeAfter(e) ? 'drop-after' : 'drop-before');
  });
  el.addEventListener('drop', e => {
    if (!accepts() || !el.parentElement) return;
    e.preventDefault();
    e.stopPropagation();
    const moved = dragging!.key;
    const keys = [...el.parentElement.querySelectorAll<HTMLElement>(':scope > [data-drag-key]')]
      .map(n => n.dataset.dragKey!)
      .filter(k => k !== moved);
    keys.splice(keys.indexOf(key) + (placeAfter(e) ? 1 : 0), 0, moved);
    const order = loadOrder();
    if (kind === 'group') order.groups = keys;
    else order.items[group] = keys;
    store('licode.sidebarOrder', JSON.stringify(order));
    dragging = null;
    clearDropMarks();
    renderSidebar();
  });
}

// Sessions grouped by project folder, chats last, as a tree. Groups and the
// sessions inside them can be dragged into a saved order.
function renderSidebar(): void {
  const order = loadOrder();
  const list = $('#session-groups');
  clear(list);
  type SessionRow = [string, SessionUI, number];
  type Unit = { key: string; rows?: SessionRow[]; saved?: SavedSession };
  type Group = { label: string; dir: string | null; units: Unit[] };
  const groups = new Map<string, Group>();
  const children = new Map<string, [string, SessionUI][]>();
  for (const [id, ui] of sessions) {
    const parent = ui.snap.parent_session_id;
    if (parent && sessions.has(parent)) {
      if (!children.has(parent)) children.set(parent, []);
      children.get(parent)!.push([id, ui]);
    }
  }
  function appendBranch(rows: SessionRow[], id: string, ui: SessionUI, depth: number): void {
    rows.push([id, ui, depth]);
    for (const [childId, child] of children.get(id) ?? []) appendBranch(rows, childId, child, depth + 1);
  }
  for (const [id, ui] of sessions) {
    const s = ui.snap;
    if (s.parent_session_id && sessions.has(s.parent_session_id)) continue;
    const key = s.scratch ? '\u0000chats' : s.project.launch_dir;
    if (!groups.has(key)) groups.set(key, { label: s.scratch ? 'Chats' : folderName(s.project.launch_dir), dir: s.scratch ? null : s.project.launch_dir, units: [] });
    const rows: SessionRow[] = [];
    appendBranch(rows, id, ui, 0);
    groups.get(key)!.units.push({ key: s.saved_id ?? id, rows });
  }
  // Saved sessions that are not open live in their folder's group too.
  const live = new Set([...sessions.values()].map(ui => ui.snap.saved_id));
  for (const saved of savedSessions) {
    if (live.has(saved.id)) continue;
    const key = saved.directory;
    if (!groups.has(key)) groups.set(key, { label: folderName(saved.directory), dir: saved.directory, units: [] });
    groups.get(key)!.units.push({ key: saved.id, saved });
  }
  const ordered = byOrder(
    [...groups.entries()].sort(([a], [b]) => (a.startsWith('\u0000') ? 1 : 0) - (b.startsWith('\u0000') ? 1 : 0)),
    order.groups,
    ([key]) => key,
  );
  for (const [key, g] of ordered) {
    const collapsed = collapsedGroups.has(key);
    const header = h(
      'div',
      { class: 'group-header' },
      h(
        'button',
        {
          class: 'group-toggle',
          'aria-expanded': String(!collapsed),
          tooltip: g.dir ?? 'Chats in private, empty folders',
          onclick: () => {
            if (collapsed) collapsedGroups.delete(key);
            else collapsedGroups.add(key);
            renderSidebar();
          },
        },
        h('span', { class: 'group-name' }, visibleText(g.label)),
        icon('chevron'),
      ),
      h(
        'button',
        {
          class: 'tool-button small-icon',
          tooltip: g.dir ? `New session in ${g.dir}` : 'New chat',
          'aria-label': g.dir ? `New session in ${g.label}` : 'New chat',
          onclick: () => void (g.dir ? openProject(g.dir) : newChat()),
        },
        icon('plus'),
      ),
    );
    const items = h('div', { class: 'group-items', role: 'group', hidden: collapsed });
    const rows: { el: HTMLElement; active: boolean }[] = [];
    for (const unit of byOrder(g.units, order.items[key], u => u.key)) {
      const start = rows.length;
      if (unit.saved) rows.push({ el: savedRow(unit.saved), active: false });
      for (const [id, ui, depth] of unit.rows ?? []) {
      const s = ui.snap;
      const waiting = ui.approvals.length > 0;
      const row = h(
        'div',
        { class: `session-item${id === current ? ' active' : ''}`, role: 'listitem' },
        h(
          'button',
          {
            class: 'session-open',
            'aria-current': id === current ? 'page' : undefined,
            tooltip: `${sessionTitle(ui)} · ${stateLabel(s, ui)}${s.scratch ? '' : ` · ${s.project.launch_dir}`}${s.parent_session_id ? ` · Parent ${sessions.get(s.parent_session_id) ? sessionTitle(sessions.get(s.parent_session_id)!) : s.parent_session_id}` : ''}`,
            onclick: () => selectSession(id),
          },
          h('span', { class: 'session-name' }, visibleText(`${s.parent_session_id ? '↳ ' : ''}${sessionTitle(ui)}`)),
          h('span', { class: `dot state-${waiting ? 'waiting' : s.state}`, 'aria-label': stateLabel(s, ui) }),
        ),
      );
      if (depth) row.style.marginInlineStart = `${Math.min(depth, 8) * 12}px`;
      addSessionMenu(row, () => sessionActions(ui));
      rows.push({ el: row, active: id === current });
      }
      dragSource(rows[start].el, 'item', key, unit.key);
    }
    const expanded = expandedGroups.has(key);
    rows.forEach(({ el, active }, i) => {
      if (!expanded && i >= GROUP_LIMIT && !active) el.hidden = true;
      items.appendChild(el);
    });
    if (rows.length > GROUP_LIMIT) {
      items.appendChild(h('button', {
        class: 'group-more',
        onclick: () => {
          if (expanded) expandedGroups.delete(key);
          else expandedGroups.add(key);
          renderSidebar();
        },
      }, expanded ? 'Show less' : 'Show more'));
    }
    const groupEl = h('div', { class: 'session-group', role: 'listitem' }, header, items);
    dragSource(groupEl, 'group', '', key);
    list.appendChild(groupEl);
  }
  renderRecent(list);
  renderImported(list);
}

async function refreshSaved(): Promise<void> {
  const r = await call<{ sessions: SavedSession[] }>('saved/list', {});
  if (!r.ok) return;
  savedSessions = r.result.sessions;
  renderSidebar();
}

function savedRow(saved: SavedSession): HTMLElement {
  const row = h('div', { class: 'session-item', role: 'listitem' }, h('button', {
    class: 'session-open', tooltip: saved.directory,
    onclick: () => void openSaved(saved), disabled: openingSaved.has(saved.id),
  }, h('span', { class: 'session-name' }, visibleText(saved.title || folderName(saved.directory)))));
  addSessionMenu(row, () => [
    { label: 'Open session', run: () => void openSaved(saved) },
    { label: 'Rename…', icon: 'compose', run: () => void renameSession({ id: saved.id }, saved.title) },
    { label: 'Archive', icon: 'archive', disabled: openingSaved.has(saved.id), run: () => void archiveSaved(saved.id) },
    { label: 'Delete saved session…', icon: 'trash', danger: true, run: () => void deleteSaved(saved) },
  ]);
  return row;
}

async function openSaved(saved: SavedSession): Promise<void> {
  if (openingSaved.has(saved.id)) return;
  openingSaved.add(saved.id);
  renderSidebar();
  try {
    await openProject(saved.directory, undefined, {
      resume: `saved:${saved.id}`, runtime: saved.runtime,
      ...(saved.model ? { model: saved.model } : {}),
      ...(saved.effort ? { effort: saved.effort } : {}),
    });
  } finally {
    openingSaved.delete(saved.id);
    renderSidebar();
  }
}

// A live session (`session_id`) or a saved one (`id`). Generate asks the
// session's provider for a name from the first prompt and applies it.
async function renameSession(target: { session_id: string } | { id: string }, current: string): Promise<void> {
  await showDialog<void>(
    'Rename session',
    (_body, close) => {
      const input = h('input', { type: 'text', id: 'rename-title', value: current, 'aria-label': 'Session name' }) as HTMLInputElement;
      input.maxLength = 200;
      const message = h('div', { 'aria-live': 'polite' });
      const generate = h('button', { type: 'button' }, 'Generate') as HTMLButtonElement;
      const save = h('button', { type: 'button', class: 'primary' }, 'Rename') as HTMLButtonElement;
      const run = async (title: string) => {
        clear(message);
        input.disabled = generate.disabled = save.disabled = true;
        if (!title) message.appendChild(h('p', { class: 'muted small' }, 'Generating a name…'));
        const r = await call<{ title: string }>('session/rename', { ...target, ...(title ? { title } : {}) });
        input.disabled = generate.disabled = save.disabled = false;
        clear(message);
        if (r.ok) close();
        else message.appendChild(h('p', { class: 'notice error' }, visibleText(errorText(r.error))));
      };
      generate.addEventListener('click', () => void run(''));
      save.addEventListener('click', () => {
        if (input.value.trim()) void run(input.value.trim());
      });
      input.addEventListener('keydown', (e) => {
        if (e.key === 'Enter' && input.value.trim()) {
          e.preventDefault();
          void run(input.value.trim());
        }
      });
      queueMicrotask(() => input.select());
      return [input, message, buttonRow(generate, h('button', { type: 'button', onclick: () => close() }, 'Cancel'), save)];
    },
    undefined,
  );
}

async function archiveSaved(id: string): Promise<void> {
  const r = await call('saved/archive', { id });
  if (!r.ok) {
    await showSessionChangeError('Could not archive the session', r.error, false);
  }
}

async function showSessionChangeError(title: string, error: RpcError, nested: boolean): Promise<void> {
  await showDialog<void>(
    title,
    (_body, close) => [
      h('p', { class: 'notice error' }, visibleText(errorText(error))),
      buttonRow(h('button', { class: 'primary', onclick: () => close() }, 'OK')),
    ],
    undefined, false, nested,
  );
}

async function deleteSaved(saved: Pick<SavedSession, 'id' | 'title' | 'directory' | 'runtime'>, nested = false): Promise<boolean> {
  const label = visibleText(saved.title || folderName(saved.directory));
  const ok = await showDialog<boolean>(
    'Delete saved session?',
    (_b, close) => [
      h('p', null, `This deletes “${label}” from Licode and also deletes ${runtimeTitle(saved.runtime)}’s own transcript for this session.`),
      buttonRow(h('button', { onclick: () => close(false) }, 'Cancel'), h('button', { class: 'danger', onclick: () => close(true) }, 'Delete')),
    ],
    false, false, nested,
  );
  if (!ok) return false;
  const r = await call<{ deleted: boolean; closed?: string[]; runtime_copy_removed?: boolean; error?: string }>('saved/delete', { id: saved.id });
  if (!r.ok) {
    await showSessionChangeError('Could not delete the session', r.error, nested);
    return false;
  }
  for (const id of r.result.closed ?? []) {
    forgetClosedSession(id);
  }
  if (r.result.runtime_copy_removed === false && r.result.error) {
    await showDialog<void>(
      'Runtime transcript not removed',
      (_b, close) => [
        h('p', { class: 'notice error' }, visibleText(r.result.error!)),
        buttonRow(h('button', { class: 'primary', onclick: () => close() }, 'OK')),
      ],
      undefined, false, nested,
    );
  }
  await refreshSaved();
  renderMain();
  return true;
}

async function refreshRecent(): Promise<void> {
  const r = await call<{ folders: RecentFolder[] }>('recent/list', {});
  if (!r.ok) return;
  recentFolders = r.result.folders;
  renderSidebar();
}

async function removeRecent(path: string): Promise<void> {
  const r = await call<{ folders: RecentFolder[] }>('recent/remove', { path });
  if (!r.ok) {
    await showLaunchError(r.error);
    return;
  }
  recentFolders = r.result.folders;
  renderSidebar();
}

function renderRecent(list: HTMLElement): void {
  if (!recentFolders.length) return;
  const key = 'recent-folders';
  const collapsed = collapsedGroups.has(key);
  const header = h('div', { class: 'group-header' }, h('button', {
    class: 'group-toggle', 'aria-expanded': String(!collapsed), onclick: () => {
      if (collapsed) collapsedGroups.delete(key);
      else collapsedGroups.add(key);
      renderSidebar();
    },
  }, h('span', { class: 'group-name' }, 'Recent folders'), icon('chevron')));
  const items = h('div', { class: 'group-items', role: 'group', hidden: collapsed });
  for (const folder of recentFolders) {
    const row = h(
      'div',
      { class: 'session-item', role: 'listitem' },
      h(
        'button',
        {
          class: 'session-open',
          tooltip: folder.exists ? folder.display : `${folder.display} (folder missing)`,
          disabled: !folder.exists,
          onclick: () => void openProject(folder.path),
        },
        h('span', { class: 'session-icon' }, icon('folder')),
        h('span', { class: 'session-name' }, visibleText(folderName(folder.path))),
      ),
      h(
        'button',
        {
          class: 'tool-button small-icon session-menu',
          tooltip: 'Remove from recent folders',
          'aria-label': `Remove ${folderName(folder.path)} from recent folders`,
          onclick: () => void removeRecent(folder.path),
        },
        icon('close'),
      ),
    );
    items.appendChild(row);
  }
  list.appendChild(h('div', { class: 'session-group', role: 'listitem' }, header, items));
}

// The user's own Claude Code and Codex sessions, read only: open one to see
// its (redacted) transcript and continue it in the matching runtime.
function renderImported(list: HTMLElement): void {
  if (!imported.length) return;
  const key = '\u0001imported';
  const collapsed = !collapsedGroups.has(key + ':open');
  const header = h(
    'div',
    { class: 'group-header' },
    h(
      'button',
      {
        class: 'group-toggle',
        'aria-expanded': String(!collapsed),
        tooltip: 'Sessions from your Claude Code and Codex history (read only)',
        onclick: () => {
          if (collapsed) collapsedGroups.add(key + ':open');
          else collapsedGroups.delete(key + ':open');
          renderSidebar();
        },
      },
      h('span', { class: 'group-name' }, `History (${importedTotal})`),
      icon('chevron'),
    ),
    h('button', { class: 'tool-button small-icon', tooltip: 'Reload your history', 'aria-label': 'Reload your history', onclick: () => void refreshImported() }, icon('search')),
  );
  const items = h('div', { class: 'group-items', role: 'group', hidden: collapsed });
  for (const se of imported) {
    const when = (se.updated_at || se.started_at).slice(0, 10);
    const row = h(
      'div',
      { class: 'session-item', role: 'listitem' },
      h(
        'button',
        {
          class: 'session-open',
          tooltip: `${runtimeTitle(se.runtime)} · ${when} · ${se.project || 'unknown folder'}`,
          onclick: () => void openImported(se),
        },
        h('span', { class: 'session-icon' }, runtimeIcon(se.runtime, 'model-icon tiny')),
        h('span', { class: 'session-name' }, visibleText(se.title || '(untitled)')),
      ),
    );
    addSessionMenu(row, () => [{ label: 'Open session…', run: () => void openImported(se) }]);
    items.appendChild(row);
  }
  list.appendChild(h('div', { class: 'session-group imported', role: 'listitem' }, header, items));
}

async function refreshImported(): Promise<void> {
  const request = ++importedRequest;
  const r = await call<{ sessions: ImportedSession[]; total: number }>('import/list', { what: 'sessions', limit: 100, hide_archived: true });
  if (!r.ok || request !== importedRequest) return;
  imported = r.result.sessions;
  importedTotal = r.result.total;
  renderSidebar();
}

async function openImported(se: ImportedSession): Promise<void> {
  const r = await call<ImportedTranscript>('import/read', { ref: se.ref });
  if (!r.ok) {
    await showLaunchError(r.error);
    return;
  }
  const t = r.result;
  const choice = await showDialog<'resume' | null>(
    t.session.title || `${runtimeTitle(se.runtime)} session`,
    (_body, close) => {
      const entries = h('div', { class: 'imported-transcript' });
      for (const e of t.entries) {
        if (e.role === 'tool')
          entries.appendChild(h('div', { class: 'tool' }, h('strong', null, visibleText(e.tool ?? 'tool')), ' ', h('span', { class: 'muted' }, visibleText(e.text.slice(0, 300)))));
        else
          entries.appendChild(
            h('div', { class: `msg ${e.role}` }, h('div', { class: 'msg-head' }, e.role === 'user' ? 'You' : runtimeTitle(se.runtime)), h('div', { class: 'msg-body' }, visibleText(e.text))),
          );
      }
      const where = se.project_exists ? `${se.project} (confirm it in the folder dialog)` : se.project ? `a private chat (${se.project} no longer exists)` : 'a private chat';
      const resume = h('button', { class: 'primary', onclick: () => close('resume') }, `Continue in ${runtimeTitle(se.runtime)}`);
      return [
        h('p', { class: 'muted' }, visibleText(`${runtimeTitle(se.runtime)} ${se.runtime_version} · ${se.model || 'model unknown'} · ${(se.updated_at || se.started_at).slice(0, 16).replace('T', ' ')}`)),
        entries,
        t.truncated ? h('p', { class: 'muted' }, 'Only the start of this transcript is shown.') : null,
        h('p', { class: 'muted small' }, visibleText(`Continues in ${where}, restricted, on a copy: the original session is not changed.`)),
        buttonRow(h('button', { onclick: () => close(null) }, 'Close'), resume),
      ];
    },
    null,
    true,
  );
  if (choice !== 'resume') return;
  if (!se.project_exists) {
    await newChat(undefined, { resume: se.ref });
    return;
  }
  // The folder comes from the runtime's own files: the person confirms it
  // in the folder dialog, like any project.
  const dir = await bridge.chooseDirectory(se.project);
  if (dir) await openProject(dir, undefined, { resume: se.ref });
}

// ------------------------------------------------------------------ main view

function renderMain(): void {
  const welcome = $('#welcome');
  const view = $('#session-view');
  const ui = current ? sessions.get(current) : undefined;
  // Names the window in the task manager.
  document.title = ui ? `${visibleText(sessionTitle(ui))} — Licode` : 'Licode';
  renderTitlebar(ui);
  renderUsageIndicator();
  void refreshUsage(ui?.snap.runtime.name ?? preferred.runtime);
  welcome.hidden = !!ui;
  view.hidden = !ui;
  document.body.classList.toggle('no-session', !ui);
  clear(view);
  renderDetails(ui);
  if (!ui) {
    layoutSidePane(undefined);
    document.body.classList.remove('empty-chat');
    renderWelcome();
    return;
  }
  const s = ui.snap;
  const hero = h(
    'div',
    { class: 'empty-hero' },
    h('div', { class: 'hero' }, h('span', { class: 'hero-avatar' }, modelIcon(`${s.model} ${modelLabel(s)}`)), h('h1', null, greeting())),
    h(
      'p',
      { class: 'lead' },
      visibleText(s.scratch ? 'A private chat in an empty folder' : folderName(s.project.launch_dir)),
      ` · ${rt(ui)} ${s.runtime.version}${s.runtime.version_status === "unverified" ? " (not verified)" : ""} · restricted launch`,
    ),
  );
  view.append(h('div', { class: 'session-column' }, hero, ui.transcript, h('div', { id: 'approval-area' }), h('div', { id: 'composer', class: 'composer' })));
  layoutSidePane(ui);
  renderApproval(ui);
  renderComposer(ui);
  updateEmpty(ui);
  ui.transcript.scrollTop = ui.transcript.scrollHeight;
}

// An empty chat shows a greeting with the composer in the middle, as Open
// WebUI does, until the first message.
function updateEmpty(ui: SessionUI): void {
  if (ui.snap.session_id !== current) return;
  const empty = !ui.approvals.length && !ui.transcript.querySelector('.msg, .tool, .notice.warn, .notice.error');
  document.body.classList.toggle('empty-chat', empty);
}

// The session name and its actions in the title bar.
function renderTitlebar(ui: SessionUI | undefined): void {
  const title = $('#titlebar .titlebar-title');
  const menuBox = $('#titlebar .caption-menu');
  clear(title);
  clear(menuBox);
  title.appendChild(h('span', { class: 'titlebar-session-name' }, visibleText(ui ? sessionTitle(ui) : 'Licode')));
  if (!ui) return;
  const s = ui.snap;
  // Newer-than-verified versions are not flagged here (distracting); only
  // versions Licode has no verification for (older/refused) are.
  if (s.runtime.version_status === 'refused')
    title.appendChild(h('span', { class: 'badge warn', tooltip: `${rt(ui)} ${s.runtime.version} is older than the verified versions for this Licode` }, 'not verified'));
  const button = h('button', { class: 'tool-button', tooltip: 'Session actions', 'aria-label': 'Session actions', 'aria-haspopup': 'menu' }, icon('more'));
  button.addEventListener('click', () => showMenu(button, sessionActions(ui), 'end'));
  menuBox.appendChild(button);
}

function modelSearchText(runtime: string, m: ModelInfo): string {
  return `${runtime} ${m.value} ${m.resolved_model || ''} ${m.display_name || ''} ${m.description || ''}`;
}

function appendModelItems(items: MenuItem[], models: ModelInfo[], makeItem: (m: ModelInfo) => MenuItem): void {
  const primary = models.filter((m) => !m.legacy);
  const legacy = models.filter((m) => !!m.legacy);
  for (const m of primary) items.push(makeItem(m));
  if (legacy.length) {
    items.push({
      label: `Legacy models (${legacy.length})`,
      collapsible: true,
      children: legacy.map(makeItem),
    });
  }
}

function modelMenu(ui: SessionUI): MenuItem[] {
  const s = ui.snap;
  const id = s.session_id;
  const between = s.state === 'idle';
  const items: MenuItem[] = [{ heading: true, label: 'Model' }];
  const currentModel = currentModelOf(s);
  if (s.models_reported && s.models.length) {
    appendModelItems(items, s.models, (m) => ({
      label: m.display_name || m.value,
      image: modelIcon(`${s.runtime.name} ${m.value} ${m.display_name}`),
      detail: m.description,
      searchText: modelSearchText(s.runtime.name, m),
      checked: m === currentModel,
      disabled: !between,
      run: async () => {
        const r = await call('session/setModel', { session_id: id, model: m.value });
        if (!r.ok) notice(ui, 'error', `Model: ${errorText(r.error)}`);
      },
    }));
  } else {
    items.push({ label: s.model || 'Default model', checked: true, disabled: true, detail: `${rt(ui)} did not report which models it offers, so the model cannot change in this session.` });
  }
  // The other runtime's models replace an untouched (0-turn) session in place,
  // preserving any draft and attachments, or start a new chat once a turn exists.
  const place = s.scratch ? null : s.project.launch_dir;
  const canReplace = s.turn_count === 0 && s.state !== 'busy' && s.state !== 'interrupting';
  const startElsewhere = async (extra: Record<string, unknown>) => {
    const opts: Record<string, unknown> = { ...extra };
    if (canReplace) {
      if (s.mode) opts.mode = s.mode;
      if (!s.scratch) opts.trust = s.trusted ? 'trust_project' : 'open_restricted';
      if (s.parent_session_id) opts.parent_session_id = s.parent_session_id;
    }
    const replaceId = canReplace ? id : undefined;
    if (place) await openProject(place, undefined, opts, [], replaceId);
    else await newChat(undefined, opts, [], replaceId);
  };
  if (s.runtime.name !== 'claude') {
    items.push({ separator: true, label: '' }, { heading: true, label: canReplace ? 'Claude Code' : 'Claude Code (new chat)' });
    if (claudeModels.length) {
      appendModelItems(items, claudeModels, (m) => ({
        label: m.display_name || m.value,
        image: modelIcon(`${m.value} ${m.display_name}`),
        detail: m.description,
        searchText: modelSearchText('claude', m),
        run: () => void startElsewhere({ runtime: 'claude', model: m.value }),
      }));
    } else {
      items.push({ label: 'Claude Code', image: runtimeIcon('claude-code'), searchText: 'claude code', run: () => void startElsewhere({ runtime: 'claude' }) });
    }
  }
  if (s.runtime.name !== 'codex' && codexUsable && codexModels.length) {
    items.push({ separator: true, label: '' }, { heading: true, label: canReplace ? 'Codex' : 'Codex (new chat)' });
    appendModelItems(items, codexModels, (m) => ({
      label: m.display_name || m.value,
      image: modelIcon(`codex ${m.value} ${m.display_name}`),
      detail: m.description,
      searchText: modelSearchText('codex openai', m),
      run: () => void startElsewhere({ runtime: 'codex', model: m.value }),
    }));
  }
  if (s.runtime.name !== 'gemini') {
    items.push({ separator: true, label: '' }, { heading: true, label: canReplace ? 'Gemini' : 'Gemini (new chat)' });
    if (geminiUsable && geminiModels.length) {
      appendModelItems(items, geminiModels, (m) => ({
        label: m.display_name || m.value,
        image: modelIcon(`gemini ${m.value} ${m.display_name}`),
        detail: m.description,
        searchText: modelSearchText('gemini google', m),
        run: () => void startElsewhere({ runtime: 'gemini', model: m.value }),
      }));
    } else {
      items.push({ label: 'Gemini', image: runtimeIcon('gemini'), disabled: true, detail: 'Configure Gemini API key in Settings → Models' });
    }
  }
  if (s.runtime.name !== 'local') {
    items.push({ separator: true, label: '' }, { heading: true, label: canReplace ? 'Local Models' : 'Local Models (new chat)' });
    if (localUsable && localModels.length) {
      appendModelItems(items, localModels, (m) => ({
        label: m.display_name || m.value,
        image: modelIcon(`${m.value} ${m.display_name} local`),
        detail: m.description,
        searchText: modelSearchText('local ollama', m),
        run: () => void startElsewhere({ runtime: 'local', model: m.value }),
      }));
    } else {
      items.push({
        label: 'No local models installed',
        image: runtimeIcon('local'),
        disabled: true,
        detail: 'Install a local model in Settings → Models',
      });
    }
  }
  items.push(
    { separator: true, label: '' },
    { label: 'Install local model…', icon: 'plus', run: () => void openSettings('models') },
  );
  return items;
}

function effortMenu(ui?: SessionUI): MenuItem[] {
  const s = ui?.snap;
  const supported = s ? s.supported_efforts : preferredEfforts();
  const selected = s ? s.effort ?? '' : preferred.effort;
  return [
    { heading: true, label: 'Reasoning effort' },
    ...['', ...supported].map((e) => ({
      label: effortLabel(e),
      checked: selected === e,
      disabled: (s && s.state !== 'idle') || supported.length === 0,
      run: async () => {
        if (ui) {
          const r = await call('session/setEffort', { session_id: ui.snap.session_id, effort: e || null });
          if (!r.ok) notice(ui, 'error', `Reasoning effort: ${errorText(r.error)}`);
        } else {
          preferred.effort = e;
          renderWelcome();
        }
      },
    })),
  ];
}

function effortLabel(e: string): string {
  return e ? e[0]!.toUpperCase() + e.slice(1) : 'Default';
}

function preferredEfforts(): string[] {
  if (preferred.runtime === 'claude') {
    const found = claudeModels.find((m) => (preferred.model ? m.value === preferred.model : m.is_default)) ?? (preferred.model ? undefined : claudeModels[0]);
    return found?.supported_efforts?.length ? found.supported_efforts : ['low', 'medium', 'high', 'xhigh', 'max'];
  }
  if (preferred.runtime === 'codex') {
    return codexModels.find((m) => preferred.model ? m.value === preferred.model : m.is_default)?.supported_efforts ?? [];
  }
  if (preferred.runtime === 'gemini') {
    return geminiModels.find((m) => preferred.model ? m.value === preferred.model : m.is_default)?.supported_efforts ?? [];
  }
  return localModels.find((m) => preferred.model ? m.value === preferred.model : m.is_default)?.supported_efforts ?? [];
}

// The welcome screen's picker: which runtime and model new chats use.
function startMenu(): MenuItem[] {
  const pick = (runtime: RuntimeName, model: string) => {
    preferred = { runtime, model, effort: preferred.effort };
    if (!preferredEfforts().includes(preferred.effort)) preferred.effort = '';
    renderMain();
  };
  const items: MenuItem[] = [{ heading: true, label: 'Claude Code' }];
  if (claudeModels.length) {
    const defaultClaude = claudeModels.find((m) => m.is_default) ?? claudeModels[0];
    appendModelItems(items, claudeModels, (m) => ({
      label: m.display_name || m.value,
      image: modelIcon(`${m.value} ${m.display_name}`),
      detail: m.description,
      searchText: modelSearchText('claude', m),
      checked: preferred.runtime === 'claude' && (preferred.model ? preferred.model === m.value : m === defaultClaude),
      run: () => pick('claude', m.value),
    }));
  } else {
    items.push({ label: 'Claude Code', image: runtimeIcon('claude-code'), searchText: 'claude code', checked: preferred.runtime === 'claude', run: () => pick('claude', '') });
  }
  items.push({ separator: true, label: '' }, { heading: true, label: 'Codex' });
  if (!codexUsable || !codexModels.length) {
    items.push({ label: 'Codex', disabled: true, detail: 'Codex is not installed, not verified with this Licode or not signed in (see Settings).' });
  } else {
    appendModelItems(items, codexModels, (m) => ({
      label: m.display_name || m.value,
      image: modelIcon(`codex ${m.value} ${m.display_name}`),
      detail: m.description,
      searchText: modelSearchText('codex openai', m),
      checked: preferred.runtime === 'codex' && (preferred.model === m.value || (!preferred.model && !!m.is_default)),
      run: () => pick('codex', m.value),
    }));
  }
  items.push({ separator: true, label: '' }, { heading: true, label: 'Gemini' });
  if (!geminiUsable || !geminiModels.length) {
    items.push({ label: 'Gemini', image: runtimeIcon('gemini'), disabled: true, detail: 'Configure Gemini API key in Settings → Models' });
  } else {
    appendModelItems(items, geminiModels, (m) => ({
      label: m.display_name || m.value,
      image: modelIcon(`gemini ${m.value} ${m.display_name}`),
      detail: m.description,
      searchText: modelSearchText('gemini google', m),
      checked: preferred.runtime === 'gemini' && (preferred.model === m.value || (!preferred.model && !!m.is_default)),
      run: () => pick('gemini', m.value),
    }));
  }
  items.push({ separator: true, label: '' }, { heading: true, label: 'Local Models' });
  if (!localUsable || !localModels.length) {
    items.push({
      label: 'No local models installed',
      image: runtimeIcon('local'),
      disabled: true,
      detail: localModelsData && !localModelsData.reachable
        ? (localModelsData.error || 'Ollama / Open WebUI is not reachable (see Settings → Models)')
        : 'Install a local model in Settings → Models',
    });
  } else {
    appendModelItems(items, localModels, (m) => ({
      label: m.display_name || m.value,
      image: modelIcon(`${m.value} ${m.display_name} local`),
      detail: m.description,
      searchText: modelSearchText('local ollama', m),
      checked: preferred.runtime === 'local' && (preferred.model === m.value || (!preferred.model && !!m.is_default)),
      run: () => pick('local', m.value),
    }));
  }
  items.push(
    { separator: true, label: '' },
    { label: 'Install local model…', icon: 'plus', run: () => void openSettings('models') },
  );
  return items;
}

interface MenuItem {
  label: string;
  icon?: string;
  // An image instead of a line icon (a model's).
  image?: Element;
  detail?: string;
  disabled?: boolean;
  danger?: boolean;
  // A check item; true when it is on.
  checked?: boolean;
  heading?: boolean;
  separator?: boolean;
  // A collapsible section header whose children start collapsed (and auto-expand during search).
  collapsible?: boolean;
  children?: MenuItem[];
  // Extra searchable keywords (model ID, runtime name, description).
  searchText?: string;
  run?: () => void;
}

interface MenuOptions {
  searchable?: boolean;
  searchPlaceholder?: string;
}

function addSessionMenu(row: HTMLElement, actions: () => MenuItem[]): void {
  const button = h('button', { class: 'tool-button small-icon session-menu', tooltip: 'Session actions', 'aria-label': 'Session actions', 'aria-haspopup': 'menu' }, icon('more'));
  button.addEventListener('click', () => showMenu(button, actions()));
  row.addEventListener('contextmenu', (e) => {
    e.preventDefault();
    const point = e.clientX || e.clientY ? { x: e.clientX, y: e.clientY } : undefined;
    showMenu(button, actions(), 'start', point);
  });
  row.appendChild(button);
}

function sessionActions(ui: SessionUI): MenuItem[] {
  const s = ui.snap;
  const items: MenuItem[] = [
    { label: 'New child session…', icon: 'plus', run: () => void openProject(undefined, undefined, { parent_session_id: s.session_id, runtime: s.runtime.name }) },
    { label: 'Changes…', icon: 'diff', run: () => void openDiff(ui, 'session') },
    { label: 'Usage limits…', icon: 'gauge', run: () => void openSettings('usage') },
    { label: ui.side.open ? 'Hide side questions' : 'Side questions (/btw)', icon: 'note', run: () => ui.side.toggle() },
  ];
  if (s.parent_session_id && sessions.has(s.parent_session_id)) {
    const parent = s.parent_session_id;
    items.unshift({ label: 'Open parent session', run: () => selectSession(parent) });
  }
  if (developerMode) items.push({ label: 'Events…', icon: 'events', run: () => openDebug(ui) });
  const savedId = s.saved_id;
  items.push(
    { separator: true, label: '' },
    { label: 'Rename…', icon: 'compose', run: () => void renameSession({ session_id: s.session_id }, sessionTitle(ui)) },
    { label: 'Compact context', icon: 'refresh', disabled: s.state !== 'idle', run: () => void compactContext(ui) },
    { label: 'New conversation', icon: 'refresh', disabled: s.state === 'busy' || s.state === 'interrupting', run: () => void clearConversation(ui) },
  );
  items.push(
    { label: 'Archive', icon: 'archive',
      disabled: !savedId || (s.state !== 'idle' && s.state !== 'ended') || ui.side.pending || !!ui.editor?.sending,
      run: () => { if (savedId) void archiveSaved(savedId); } },
    { label: 'Delete…', icon: 'trash', danger: true, disabled: !savedId,
      run: () => { if (savedId) void deleteSaved({ id: savedId, title: sessionTitle(ui), directory: s.project.launch_dir, runtime: s.runtime.name }); } },
  );
  return items;
}

const menuEl = $('#menu');
let menuCleanup: (() => void) | null = null;

function hideMenu(): void {
  menuEl.hidden = true;
  menuEl.classList.remove('searchable');
  menuEl.style.maxHeight = '';
  clear(menuEl);
  menuCleanup?.();
  menuCleanup = null;
}

// A menu under (or above) its button; `align` 'end' lines up right edges.
function showMenu(
  anchor: HTMLElement,
  items: MenuItem[],
  align: 'start' | 'end' = 'start',
  point?: { x: number; y: number },
  opts?: MenuOptions,
): void {
  hideMenu();
  const searchable = !!opts?.searchable;
  const hasChecks = items.some((i) => i.checked !== undefined || !!i.children?.some((c) => c.checked !== undefined));

  let searchInput: HTMLInputElement | null = null;
  let container: HTMLElement = menuEl;
  if (searchable) {
    menuEl.classList.add('searchable');
    searchInput = h('input', {
      type: 'search',
      class: 'menu-search-input',
      'aria-label': opts?.searchPlaceholder ?? 'Search',
    }) as HTMLInputElement;
    searchInput.placeholder = opts?.searchPlaceholder ?? 'Search…';
    searchInput.autocomplete = 'off';
    searchInput.spellcheck = false;
    menuEl.appendChild(h('div', { class: 'menu-search' }, icon('search'), searchInput));
    container = h('div', { class: 'menu-list' });
    menuEl.appendChild(container);
  }

  type RenderedNode =
    | { kind: 'separator'; el: HTMLElement }
    | { kind: 'heading'; el: HTMLElement }
    | { kind: 'item'; el: HTMLButtonElement; haystack: string; actionable: boolean }
    | {
        kind: 'collapse';
        toggle: HTMLButtonElement;
        body: HTMLElement;
        children: { el: HTMLButtonElement; haystack: string; actionable: boolean }[];
        userExpanded: boolean;
      };

  const makeButton = (item: MenuItem, extraSearch = ''): { el: HTMLButtonElement; haystack: string; actionable: boolean } => {
    const check = item.checked === undefined ? (hasChecks ? h('span', { class: 'icon' }) : null) : item.checked ? icon('check') : h('span', { class: 'icon' });
    if (check instanceof Element) check.classList.add('menu-check');
    const b = h(
      'button',
      {
        type: 'button',
        role: item.checked === undefined ? 'menuitem' : 'menuitemcheckbox',
        'aria-checked': item.checked === undefined ? undefined : String(item.checked),
        class: item.danger ? 'menu-item danger-text' : 'menu-item',
        disabled: item.disabled || !item.run,
        tooltip: item.detail,
      },
      item.image ?? (item.icon ? icon(item.icon) : null),
      h('span', { class: 'menu-label' }, visibleText(item.label), item.detail && !item.run ? h('span', { class: 'menu-detail' }, visibleText(item.detail)) : null),
      check,
    ) as HTMLButtonElement;
    b.addEventListener('click', () => {
      hideMenu();
      item.run?.();
    });
    const haystack = `${item.label} ${item.detail ?? ''} ${item.searchText ?? ''} ${extraSearch}`.toLowerCase();
    return { el: b, haystack, actionable: !b.disabled };
  };

  const nodes: RenderedNode[] = [];
  let applyFilter = () => {};

  for (const item of items) {
    if (item.separator) {
      const el = h('div', { class: 'menu-separator', role: 'separator' });
      container.appendChild(el);
      nodes.push({ kind: 'separator', el });
      continue;
    }
    if (item.heading) {
      const el = h('div', { class: 'menu-heading', role: 'presentation' }, item.label);
      container.appendChild(el);
      nodes.push({ kind: 'heading', el });
      continue;
    }
    if (item.collapsible && item.children) {
      const toggle = h(
        'button',
        { type: 'button', class: 'menu-item menu-collapse', 'aria-expanded': 'false' },
        icon('chevron-right'),
        h('span', { class: 'menu-label' }, visibleText(item.label)),
      ) as HTMLButtonElement;
      const body = h('div', { class: 'menu-collapse-body', hidden: true });
      const children = item.children.map((child) => {
        const rendered = makeButton(child, item.label);
        body.appendChild(rendered.el);
        return rendered;
      });
      const node: RenderedNode = { kind: 'collapse', toggle, body, children, userExpanded: false };
      toggle.addEventListener('click', () => {
        node.userExpanded = !node.userExpanded;
        applyFilter();
      });
      container.appendChild(toggle);
      container.appendChild(body);
      nodes.push(node);
      continue;
    }
    const rendered = makeButton(item);
    container.appendChild(rendered.el);
    nodes.push({ kind: 'item', ...rendered });
  }

  const emptyEl = searchable ? h('div', { class: 'menu-empty', hidden: true }, 'No matching models') : null;
  if (emptyEl) container.appendChild(emptyEl);

  applyFilter = () => {
    const query = searchInput?.value.trim().toLowerCase() ?? '';
    const tokens = query ? query.split(/\s+/).filter(Boolean) : [];
    const searching = tokens.length > 0;
    const matches = (haystack: string) => tokens.every((t) => haystack.includes(t));

    let visibleActionable = 0;
    const visibleFlags: boolean[] = new Array(nodes.length).fill(false);

    for (let idx = 0; idx < nodes.length; idx++) {
      const node = nodes[idx]!;
      if (node.kind === 'item') {
        const show = !searching || matches(node.haystack);
        node.el.hidden = !show;
        visibleFlags[idx] = show;
        if (show && node.actionable) visibleActionable++;
      } else if (node.kind === 'collapse') {
        let visibleKids = 0;
        for (const kid of node.children) {
          const showKid = !searching || matches(kid.haystack);
          kid.el.hidden = !showKid;
          if (showKid) {
            visibleKids++;
            if (kid.actionable) visibleActionable++;
          }
        }
        const showGroup = !searching || visibleKids > 0;
        node.toggle.hidden = !showGroup;
        const expanded = searching ? visibleKids > 0 : node.userExpanded;
        node.body.hidden = !showGroup || !expanded;
        node.toggle.setAttribute('aria-expanded', String(expanded));
        visibleFlags[idx] = showGroup;
      }
    }

    // Hide headings with no visible content in their section while searching.
    for (let idx = 0; idx < nodes.length; idx++) {
      const node = nodes[idx]!;
      if (node.kind !== 'heading') continue;
      if (!searching) {
        node.el.hidden = false;
        visibleFlags[idx] = true;
        continue;
      }
      let hasContent = false;
      for (let j = idx + 1; j < nodes.length; j++) {
        const next = nodes[j]!;
        if (next.kind === 'heading' || next.kind === 'separator') break;
        if (visibleFlags[j]) {
          hasContent = true;
          break;
        }
      }
      node.el.hidden = !hasContent;
      visibleFlags[idx] = hasContent;
    }

    // Hide leading, trailing, or duplicate separators while searching.
    let seenVisible = false;
    for (let idx = 0; idx < nodes.length; idx++) {
      const node = nodes[idx]!;
      if (node.kind !== 'separator') {
        if (visibleFlags[idx]) seenVisible = true;
        continue;
      }
      if (!searching) {
        node.el.hidden = false;
        continue;
      }
      let hasAfter = false;
      for (let j = idx + 1; j < nodes.length; j++) {
        if (nodes[j]!.kind === 'separator') continue;
        if (visibleFlags[j]) {
          hasAfter = true;
          break;
        }
      }
      const showSep = seenVisible && hasAfter;
      node.el.hidden = !showSep;
      if (showSep) seenVisible = false;
    }

    if (emptyEl) emptyEl.hidden = !searching || visibleActionable > 0;
  };

  if (searchInput) {
    searchInput.addEventListener('input', applyFilter);
  }

  menuEl.hidden = false;
  const r = anchor.getBoundingClientRect();
  const m = menuEl.getBoundingClientRect();
  const left = point?.x ?? (align === 'end' ? r.right - m.width : r.left);
  menuEl.style.left = `${Math.max(6, Math.min(left, window.innerWidth - m.width - 6))}px`;
  const below = point?.y ?? r.bottom + 4;
  const top = below + m.height > window.innerHeight - 6 ? Math.max(6, (point?.y ?? r.top - 4) - m.height) : Math.max(6, below);
  menuEl.style.top = `${top}px`;
  if (searchable) {
    menuEl.style.maxHeight = `${Math.max(160, Math.min(window.innerHeight * 0.7, window.innerHeight - top - 6))}px`;
    searchInput?.focus();
  } else {
    (menuEl.querySelector<HTMLElement>('button[aria-checked="true"]:not(:disabled)') ?? menuEl.querySelector<HTMLElement>('button:not(:disabled)'))?.focus();
  }
  hideTooltip();

  const visibleButtons = (): HTMLButtonElement[] =>
    [...menuEl.querySelectorAll<HTMLButtonElement>('button:not(:disabled)')].filter((b) => !b.hidden && !b.closest('[hidden]'));

  const onDown = (e: MouseEvent) => {
    if (!menuEl.contains(e.target as Node)) hideMenu();
  };
  const onKey = (e: KeyboardEvent) => {
    const buttons = visibleButtons();
    const active = document.activeElement;
    if (e.key === 'Escape') {
      if (searchInput && searchInput.value) {
        e.preventDefault();
        searchInput.value = '';
        applyFilter();
        searchInput.focus();
        return;
      }
      hideMenu();
      anchor.focus();
      return;
    }
    if (e.key === 'ArrowDown' || e.key === 'ArrowUp') {
      e.preventDefault();
      if (!buttons.length) return;
      if (searchInput && active === searchInput) {
        (e.key === 'ArrowDown' ? buttons[0] : buttons[buttons.length - 1])?.focus();
        return;
      }
      const i = buttons.indexOf(active as HTMLButtonElement);
      if (searchInput && e.key === 'ArrowUp' && i === 0) {
        searchInput.focus();
        return;
      }
      const next = buttons[(i + (e.key === 'ArrowDown' ? 1 : buttons.length - 1)) % buttons.length];
      next?.focus();
      return;
    }
    if (searchInput && active === searchInput && e.key === 'Enter') {
      const firstAction = buttons.find((b) => !b.classList.contains('menu-collapse'));
      if (firstAction) {
        e.preventDefault();
        firstAction.click();
      }
      return;
    }
    // Type-to-search: typing while focus is on a menu button redirects straight to the search box.
    if (searchInput && active !== searchInput && !e.ctrlKey && !e.metaKey && !e.altKey) {
      if (e.key === 'Backspace') {
        e.preventDefault();
        searchInput.focus();
        searchInput.value = searchInput.value.slice(0, -1);
        applyFilter();
      } else if (e.key.length === 1 && (e.key !== ' ' || searchInput.value.length > 0)) {
        e.preventDefault();
        searchInput.focus();
        searchInput.value += e.key;
        applyFilter();
      }
    }
  };
  document.addEventListener('mousedown', onDown);
  document.addEventListener('keydown', onKey);
  window.addEventListener('blur', hideMenu);
  menuCleanup = () => {
    document.removeEventListener('mousedown', onDown);
    document.removeEventListener('keydown', onKey);
    window.removeEventListener('blur', hideMenu);
  };
}

// The permission mode: a pill in the composer.
function renderControls(ui: SessionUI): void {
  if (ui.snap.session_id !== current) return;
  renderTitlebar(ui);
  const box = document.getElementById('session-controls');
  if (!box) return;
  clear(box);
  const s = ui.snap;
  const changeable = s.state === 'idle' || s.state === 'ended';
  const currentMode = s.modes.find((m) => m.mode === s.mode);
  const pill = h(
    'button',
    {
      class: 'pill',
      'aria-haspopup': 'menu',
      'aria-label': `Permission mode: ${currentMode?.title ?? s.mode}`,
      tooltip: changeable ? 'Permission mode: changes apply between turns' : 'Permission mode: change between turns',
      disabled: !changeable,
    },
    icon('shield'),
    h('span', null, visibleText(currentMode?.title ?? s.mode)),
    icon('chevron'),
  );
  pill.addEventListener('click', () =>
    showMenu(pill, [
      { heading: true, label: 'Permission mode' },
      ...s.modes.map((m) => ({
        label: m.title,
        detail: m.available ? undefined : m.reason,
        checked: m.mode === s.mode,
        disabled: !changeable || !m.available,
        run: async () => {
          const r = await call('session/setMode', { session_id: s.session_id, mode: m.mode });
          if (!r.ok) notice(ui, 'error', `Permission mode: ${errorText(r.error)}`);
          else if (r.result.applies === 'next_conversation') notice(ui, 'info', `Permission mode for the next conversation: ${m.mode}`);
        },
      })),
    ]),
  );
  box.append(pill);
  if (s.state !== 'idle' || ui.approvals.length) {
    box.append(h('span', { class: 'composer-status', 'aria-live': 'polite' }, stateLabel(s, ui)));
  }
}

// ------------------------------------------------------------------ session panel

// The right-hand panel: what this session works with (Environment,
// Instructions, Memory, Connectors, Outputs) and its controls. Everything
// comes from licode app-server; file text is shown as text only.

const OUTPUTS_SHOWN = 5;

function detailRow(iconName: string, main: Child, extra?: Child, action?: Child): HTMLElement {
  return h('div', { class: 'detail-row' }, icon(iconName), h('div', { class: 'detail-text' }, h('div', { class: 'detail-main' }, main), extra ? h('div', { class: 'detail-extra' }, extra) : null), action ?? null);
}

// A row that opens something: the whole row is the button.
function detailButton(iconName: string, main: Child, extra: Child, onclick: () => void, trailing?: Child, title?: string): HTMLElement {
  return h(
    'button',
    { class: 'detail-row detail-button', tooltip: title, onclick: () => onclick() },
    icon(iconName),
    h('span', { class: 'detail-text' }, h('span', { class: 'detail-main' }, main), extra ? h('span', { class: 'detail-extra' }, extra) : null),
    trailing ?? null,
  );
}

const STATUS_LABELS: Record<ContextStatus, string> = {
  active: 'Active',
  inactive: 'Inactive',
  unverified: 'Unverified',
  missing: 'Not created',
};

function statusBadge(status: ContextStatus | string): HTMLElement {
  const known = status in STATUS_LABELS ? (status as ContextStatus) : 'inactive';
  return h('span', { class: `ctx-badge ctx-${known}` }, STATUS_LABELS[known]);
}

function scopeLabel(f: ContextFile): string {
  const where = f.scope === 'user' ? 'You' : 'Project';
  const what = f.kind === 'rules' ? 'rule' : f.kind === 'memory' ? 'memory' : 'instructions';
  return `${where} · ${what}${f.runtime === 'codex' ? ' · Codex' : f.runtime === 'gemini' ? ' · Gemini' : f.runtime === 'local' ? ' · Local' : ''}`;
}

function sectionHeading(title: string, action?: Child): HTMLElement {
  return h('div', { class: 'details-heading-row' }, h('h3', { class: 'details-heading' }, title), action ?? null);
}

async function refreshContext(ui: SessionUI): Promise<void> {
  const r = await call<SessionContextInfo>('context/get', { session_id: ui.snap.session_id });
  if (!sessions.has(ui.snap.session_id)) return;
  ui.context = r.ok ? r.result : ui.context;
  ui.contextError = r.ok ? '' : errorText(r.error);
  if (ui.snap.session_id === current) renderDetails(ui);
}

function renderDetails(ui: SessionUI | undefined): void {
  const box = $('#details');
  const scroll = box.scrollTop;
  clear(box);
  if (!ui) return;
  const s = ui.snap;
  const ctx = ui.context;
  const group = (...rows: Child[]) => h('div', { class: 'controls-group' }, ...rows);
  const restricted = s.sources.length ? `${plural(s.sources.length, 'project item')} kept inactive` : 'No project configuration to load';

  // ---- Environment
  const env = ctx?.environment;
  const git = env?.git;
  const branch = !ctx
    ? null
    : git
      ? detailRow('branch', visibleText(git.state === 'branch' ? git.branch : git.state === 'detached' ? `Detached at ${git.detached_at}` : 'Branch unknown'), visibleText(`Git · ${git.root_display}`))
      : detailRow('branch', h('span', { class: 'muted' }, 'No branch'), s.scratch ? 'A private chat folder' : 'Not a Git folder');
  const environment = group(
    detailRow('runtime', `${env?.runtime.title ?? rt(ui)} ${s.runtime.version}${s.runtime.version_status === 'unverified' ? ' (not verified)' : ''}`, `${modelLabel(s)}${s.effort ? ` · ${s.effort} effort` : ''}`),
    env?.profile ? detailRow('layers', visibleText(env.profile), 'Environment profile') : null,
    detailRow(
      'folder',
      visibleText(s.scratch ? 'Private chat folder' : folderName(s.project.launch_dir)),
      visibleText(s.scratch ? 'Removed when the chat closes' : (env?.folder_display ?? s.project.launch_dir)),
    ),
    branch,
    detailRow('shield', s.trusted ? 'Trusted launch' : 'Restricted launch', s.trusted ? 'Project instruction files loaded at launch; other configuration inactive' : restricted),
    detailRow('state', h('span', null, h('span', { class: `dot inline state-${ui.approvals.length ? 'waiting' : s.state}` }), stateLabel(s, ui)), plural(s.turn_count, 'turn')),
  );

  // ---- Instructions
  const userFile = ctx?.instructions.find((f) => f.id === 'user/CLAUDE.md');
  const addButton =
    ctx?.can_add_user_instructions && userFile && !userFile.exists
      ? h('button', { class: 'small heading-action', tooltip: 'Create ~/.claude/CLAUDE.md: instructions Claude Code reads in every project', onclick: () => void openContextFile(ui, userFile) }, icon('plus'), 'Add')
      : null;
  const instructionFiles = ctx?.instructions.filter((f) => f.exists) ?? [];
  const instructions = group(
    ...(ctx
      ? instructionFiles.length
        ? instructionFiles.map((f) => detailButton('note', visibleText(f.display), scopeLabel(f), () => void openContextFile(ui, f), statusBadge(f.status), f.reason))
        : [detailRow('note', h('span', { class: 'muted' }, 'No instruction files'), 'Add gives Claude Code instructions for every project')]
      : [detailRow('note', h('span', { class: 'muted' }, ui.contextError ? visibleText(ui.contextError) : 'Looking…'))]),
  );

  // ---- Memory
  const mem = ctx?.memory;
  const memory = group(
    ...(mem?.entries.length
      ? mem.entries.map((f) => detailButton('memory', visibleText(f.title || f.display), visibleText(f.description || (f.display === 'MEMORY.md' ? 'The index Claude Code reads first' : 'Memory entry')), () => void openContextFile(ui, f), null, f.reason))
      : [detailRow('memory', h('span', { class: 'muted' }, 'No memory for this folder'), mem ? visibleText(mem.folder_display) : null)]),
  );

  // ---- Connectors: viewing only
  const servers = ctx?.connectors.servers ?? [];
  const activeCount = servers.filter((k) => k.status === 'active').length;
  const connectorsToggle = detailButton(
    'plug',
    'Connectors',
    servers.length ? `${plural(servers.length, 'MCP server')} configured · ${activeCount ? `${activeCount} active` : 'none active here'}` : 'No MCP servers configured',
    () => {
      ui.connectorsOpen = !ui.connectorsOpen;
      renderDetails(ui);
    },
    icon(ui.connectorsOpen ? 'chevron' : 'chevron-right'),
  );
  connectorsToggle.setAttribute('aria-expanded', String(ui.connectorsOpen));
  const connectors = group(
    connectorsToggle,
    ...(ui.connectorsOpen
      ? [
          ...servers.map((k) =>
            h(
              'div',
              { class: 'detail-row sub', tooltip: k.reason },
              h('div', { class: 'detail-text' }, h('div', { class: 'detail-main' }, visibleText(k.name)), h('div', { class: 'detail-extra' }, visibleText(`${k.scope === 'local' ? 'You, this folder' : k.scope === 'user' ? 'You' : 'Project'} · ${k.transport} · ${k.source}`))),
              statusBadge(k.status),
            ),
          ),
          h('p', { class: 'detail-note' }, servers.length ? visibleText(servers[0]!.reason) : 'Licode starts Claude Code with --strict-mcp-config.'),
          ...(ctx?.connectors.notes ?? []).map((n) => h('p', { class: 'detail-note' }, visibleText(n))),
        ]
      : []),
  );

  // ---- Outputs: the Session diff's files
  const outputs = ui.outputs ?? [];
  const shown = ui.showAllOutputs ? outputs : outputs.slice(0, OUTPUTS_SHOWN);
  const outputRows = shown.map((f) => {
    const slash = f.path.lastIndexOf('/');
    const counts = f.complete ? h('span', { class: 'output-counts' }, h('span', { class: 'plus' }, `+${f.added}`), ' ', h('span', { class: 'minus' }, `−${f.removed}`)) : h('span', { class: 'output-counts muted' }, f.binary ? 'binary' : '');
    return detailButton('output', visibleText(slash >= 0 ? f.path.slice(slash + 1) : f.path), visibleText(`${f.status}${slash >= 0 ? ` · ${f.path.slice(0, slash)}` : ''}`), () => void openDiff(ui, 'session', f.path), counts, `Open the diff of ${f.path}`);
  });
  const more =
    outputs.length > OUTPUTS_SHOWN
      ? h(
          'button',
          {
            class: 'show-more',
            onclick: () => {
              ui.showAllOutputs = !ui.showAllOutputs;
              renderDetails(ui);
            },
          },
          ui.showAllOutputs ? 'Show less' : `Show more (${outputs.length - OUTPUTS_SHOWN})`,
        )
      : null;
  const totals = ui.changes && ui.changes.files ? h('span', { class: 'heading-counts' }, h('span', { class: 'plus' }, `+${ui.changes.added}`), ' ', h('span', { class: 'minus' }, `−${ui.changes.removed}`)) : null;
  const outputsGroup = group(
    ...(outputRows.length ? outputRows : [detailRow('output', h('span', { class: 'muted' }, ui.outputs ? 'No files changed yet' : 'Comparing…'), 'Files this session created or changed')]),
    more,
    s.working_tree_available ? detailButton('diff', 'Working tree', 'All current Git changes', () => void openDiff(ui, 'working_tree')) : null,
  );

  append(
    box,
    h(
      'div',
      { class: 'details-top' },
      h('h2', null, 'Session'),
      h('button', { class: 'tool-button', tooltip: 'Close (Ctrl+Shift+B)', 'aria-label': 'Close the session panel', onclick: () => togglePanel('details') }, icon('close')),
    ),
    h('section', { class: 'panel-section', 'data-section': 'environment' }, sectionHeading('Environment'), environment),
    h('section', { class: 'panel-section', 'data-section': 'instructions' }, sectionHeading('Instructions', addButton), instructions),
    h('section', { class: 'panel-section', 'data-section': 'memory' }, sectionHeading('Memory'), memory),
    h('section', { class: 'panel-section', 'data-section': 'connectors' }, sectionHeading('Connectors'), connectors),
    h('section', { class: 'panel-section', 'data-section': 'outputs' }, sectionHeading('Outputs', totals), outputsGroup),
    h('h3', { class: 'details-heading' }, 'Account'),
    group(detailRow('gauge', 'Usage limits', `From ${rt(ui)}`, h('button', { class: 'small', onclick: () => void openSettings('usage') }, 'View'))),
    developerMode ? h('h3', { class: 'details-heading' }, 'Developer') : null,
    developerMode ? group(detailRow('events', 'Runtime events', `${ui.events.length} in memory`, h('button', { class: 'small', onclick: () => openDebug(ui) }, 'View'))) : null,
    h(
      'div',
      { class: 'details-actions' },
      h('button', { disabled: s.state !== 'idle', onclick: () => void compactContext(ui) }, 'Compact context'),
      h('button', { disabled: s.state === 'busy' || s.state === 'interrupting', tooltip: 'The Session diff keeps its start', onclick: () => void clearConversation(ui) }, 'New conversation'),
      h('button', { disabled: !s.saved_id || (s.state !== 'idle' && s.state !== 'ended'), onclick: () => void archiveSaved(s.saved_id!) }, 'Archive'),
      h('button', { class: 'danger-outline', disabled: !s.saved_id, onclick: () => void deleteSaved({ id: s.saved_id!, title: sessionTitle(ui), directory: s.project.launch_dir, runtime: s.runtime.name }) }, 'Delete…'),
    ),
  );
  box.scrollTop = scroll;
}

// Counts and Outputs for the panel, from the Session diff.
async function refreshChanges(ui: SessionUI): Promise<void> {
  const r = await call<DiffView>('diff/get', { session_id: ui.snap.session_id, view: 'session' });
  if (!r.ok || !r.result.available) return;
  ui.changes = { added: r.result.added ?? 0, removed: r.result.removed ?? 0, files: r.result.files.length };
  ui.outputs = r.result.files;
  if (ui.snap.session_id === current) renderDetails(ui);
}

async function compactContext(ui: SessionUI): Promise<void> {
  const r = await call('session/compact', { session_id: ui.snap.session_id });
  if (!r.ok) notice(ui, 'error', errorText(r.error));
}

// ------------------------------------------------------------------ instruction and memory files

// Opens an instruction file or memory entry: read it, edit it, and save
// only after the diff of the change was shown. A memory entry can be
// deleted after a confirmation. The server decides what is editable.
async function openContextFile(ui: SessionUI, file: ContextFile): Promise<void> {
  const sid = ui.snap.session_id;
  const r = await call<ContextFileContent>('context/read', { session_id: sid, id: file.id });
  if (!r.ok) {
    await showDialog<void>(visibleText(file.display), (_b, close) => [h('p', { class: 'notice error' }, visibleText(errorText(r.error))), buttonRow(h('button', { class: 'primary', onclick: () => close() }, 'Close'))], undefined);
    return;
  }
  const c = r.result;
  const creating = !file.exists;
  let changed = false;
  await showDialog<void>(
    creating ? 'New user instructions' : visibleText(file.display),
    (body, close) => {
      body.classList.add('editor-body');
      const status = h(
        'div',
        { class: 'ctx-status' },
        statusBadge(file.status),
        h('span', null, visibleText(creating ? `Creates ${file.display}. Claude Code reads it in every project.` : file.reason)),
      );
      const text = h('textarea', { class: 'ctx-editor', 'aria-label': `Contents of ${file.display}` }) as HTMLTextAreaElement;
      text.value = c.content;
      text.readOnly = !c.editable;
      text.spellcheck = false;
      if (creating) text.placeholder = 'Instructions for Claude Code in every project, in Markdown.';
      const message = h('div', { class: 'ctx-message' });
      if (!c.editable && c.not_editable_reason) message.append(h('p', { class: 'notice warn' }, visibleText(c.not_editable_reason)));
      const content = h('div', { class: 'ctx-content' }, text);
      const footer = h('div', { class: 'button-row ctx-footer' });
      const say = (level: 'error' | 'warn' | 'info', t: string) => {
        clear(message);
        message.append(h('p', { class: `notice ${level}` }, visibleText(t)));
      };

      const editMode = () => {
        clear(content);
        content.append(text);
        clear(footer);
        const review = h('button', { class: 'primary', disabled: !c.editable || !changed, onclick: () => void reviewMode() }, creating ? 'Review and create…' : 'Review changes…');
        text.oninput = () => {
          changed = text.value !== c.content;
          (review as HTMLButtonElement).disabled = !c.editable || !changed;
        };
        append(footer,
          file.deletable ? h('button', { class: 'danger-outline ctx-delete', onclick: () => deleteMode() }, icon('trash'), 'Delete…') : h('span', { class: 'spacer' }),
          h('button', { onclick: () => close() }, c.editable ? 'Cancel' : 'Close'),
          c.editable ? review : null,
        );
        queueMicrotask(() => text.focus());
      };

      const reviewMode = async () => {
        const p = await call<ContextPreview>('context/preview', { session_id: sid, id: file.id, content: text.value, base_sha256: c.sha256 });
        if (!p.ok) {
          say('error', errorText(p.error));
          return;
        }
        if (p.result.unchanged) {
          say('info', 'Nothing changed.');
          return;
        }
        clear(message);
        clear(content);
        const d = p.result;
        const asFile: DiffFile = {
          path: file.display,
          status: d.creates ? 'added' : 'modified',
          section: 'session',
          old_size: -1,
          new_size: -1,
          binary: false,
          note: d.complete ? '' : 'The change is too large to compare line by line.',
          complete: d.complete,
          added: d.added,
          removed: d.removed,
          old_missing_newline: false,
          new_missing_newline: false,
          hunks: d.hunks,
        };
        const diff = renderDiffFile(asFile);
        (diff as HTMLDetailsElement).open = true;
        content.append(
          h('p', { class: 'muted small' }, d.trust_unchanged ? 'Saving changes the file only. The project stays restricted: this file remains inactive.' : 'Check the change, then save.'),
          diff,
        );
        clear(footer);
        footer.append(
          h('span', { class: 'spacer' }),
          h('button', { onclick: () => editMode() }, 'Back to editing'),
          h('button', { class: 'primary ctx-save', onclick: () => void save() }, d.creates ? 'Create file' : 'Save'),
        );
      };

      const save = async () => {
        const w = await call('context/write', { session_id: sid, id: file.id, content: text.value, base_sha256: c.sha256 });
        if (!w.ok) {
          editMode();
          say('error', `${errorText(w.error)}${w.error.data?.kind === 'changed_on_disk' ? ' Close this and open the file again.' : ''}`);
          return;
        }
        close();
        void refreshContext(ui);
      };

      const deleteMode = () => {
        clear(footer);
        say('warn', `Delete ${file.display}? Claude Code forgets what it holds. The file is removed from ${ui.context?.memory.folder_display ?? 'the memory folder'} and cannot be restored by Licode.`);
        footer.append(
          h('span', { class: 'spacer' }),
          h('button', { onclick: () => { clear(message); editMode(); } }, 'Keep it'),
          h(
            'button',
            {
              class: 'danger ctx-confirm-delete',
              onclick: async () => {
                const d = await call('context/delete', { session_id: sid, id: file.id, base_sha256: c.sha256 });
                if (!d.ok) {
                  editMode();
                  say('error', errorText(d.error));
                  return;
                }
                close();
                void refreshContext(ui);
              },
            },
            'Delete',
          ),
        );
      };

      editMode();
      return [status, message, content, footer];
    },
    undefined,
    'editor',
  );
}

async function clearConversation(ui: SessionUI): Promise<void> {
  const r = await call('session/clear', { session_id: ui.snap.session_id });
  if (!r.ok) notice(ui, 'error', errorText(r.error));
}

function promptCommands(snap?: SessionSnapshot): PromptCommand[] {
  const commands: PromptCommand[] = [
    { name: 'compact', description: 'Compact the current context' },
    { name: 'clear', description: 'Start a new conversation' },
  ];
  if (snap && snap.runtime.name !== 'codex') {
    commands.push({ name: 'btw', description: 'Ask a side question without interrupting', argument_hint: '<question>' });
  }
  if (!snap || snap.modes.some((mode) => mode.mode === 'plan' && mode.available)) {
    commands.unshift({ name: 'plan', description: 'Switch to Plan mode' });
  }
  for (const command of snap?.commands ?? []) {
    const name = command.name.replace(/^\//, '');
    if (/^[\w:.-]+$/.test(name) && !commands.some((c) => c.name === name)) commands.push({ ...command, name });
  }
  for (const nc of nativeCommands) {
    const name = nc.name.replace(/^\//, '');
    if (/^[\w:.-]+$/.test(name) && !commands.some((c) => c.name === name)) {
      commands.push({ name, description: nc.description || nc.title, argument_hint: nc.argument_hint || undefined });
    }
  }
  return commands;
}

async function submitPrompt(ui: SessionUI, text: string, attachments: PromptAttachment[] = []): Promise<BridgeResult> {
  const session_id = ui.snap.session_id;
  if (!attachments.length) switch (text.trim()) {
    case '/plan': return call('session/setMode', { session_id, mode: 'plan' });
    case '/compact': return call('session/compact', { session_id });
    case '/clear': return call('session/clear', { session_id });
  }
  return sendMessage(ui, { text, attachments });
}

// The event can arrive before the RPC reply. Keep the original text
// (including unexpanded commands) and files only in this window.
async function sendMessage(ui: SessionUI, prompt: QueuedPrompt, turn?: number): Promise<BridgeResult> {
  const { session_id, conversation } = ui.snap;
  const { text, attachments } = prompt;
  const params = { session_id, text, ...(attachments.length ? { attachments } : {}) };
  ui.outgoing.push(prompt);
  const r = turn === undefined
    ? await call('turn/start', params)
    : await call('session/editPrompt', { ...params, conversation, turn } satisfies EditPromptParams);
  const index = ui.outgoing.indexOf(prompt);
  if (!r.ok && index !== -1) ui.outgoing.splice(index, 1);
  return r;
}

function removeQueuedPrompt(ui: SessionUI, prompt: QueuedPrompt): void {
  const index = ui.promptQueue.indexOf(prompt);
  if (index !== -1) ui.promptQueue.splice(index, 1);
}

async function drainPromptQueue(ui: SessionUI): Promise<void> {
  if (ui.snap.state !== 'idle' || ui.editor?.sending || ui.sendingPrompt || ui.interruptingForPrompt
      || ui.approvals.length || ui.answeringPlan || serverDown) return;
  const prompt = ui.promptQueue[0];
  if (!prompt || prompt.error) return;
  const snapshot = ui.snap;
  ui.sendingPrompt = prompt;
  renderPromptQueue(ui);
  const r = await submitPrompt(ui, prompt.text, prompt.attachments);
  ui.sendingPrompt = null;
  if (r.ok) {
    removeQueuedPrompt(ui, prompt);
  } else if (r.error.data?.kind !== 'not_idle' || ui.snap === snapshot) {
    prompt.error = errorText(r.error);
  }
  renderPromptQueue(ui);
  // A started turn will publish a new state before more prompts can run.
  if (r.ok && ui.snap === snapshot && (prompt.attachments.length || prompt.text.trim() !== '/plan')) return;
  void drainPromptQueue(ui);
}

async function interruptTurn(ui: SessionUI): Promise<void> {
  const r = await call('turn/interrupt', { session_id: ui.snap.session_id, turn: ui.snap.turn_count });
  if (!r.ok && r.error.data?.kind !== 'no_turn') notice(ui, 'error', errorText(r.error));
}

async function sendQueuedPromptNow(ui: SessionUI, prompt: QueuedPrompt): Promise<void> {
  if (ui.interruptingForPrompt || prompt === ui.sendingPrompt || ui.snap.state === 'ended' || serverDown) return;
  removeQueuedPrompt(ui, prompt);
  prompt.error = undefined;
  ui.promptQueue.unshift(prompt);
  if (ui.snap.state === 'busy') {
    ui.interruptingForPrompt = true;
    renderPromptQueue(ui);
    await interruptTurn(ui);
    ui.interruptingForPrompt = false;
  }
  renderPromptQueue(ui);
  void drainPromptQueue(ui);
}

function renderPromptQueue(ui: SessionUI, list = document.getElementById('composer-queue')): void {
  if (!list || ui.snap.session_id !== current) return;
  list.hidden = ui.promptQueue.length === 0;
  list.replaceChildren(...ui.promptQueue.map((prompt) => {
    const sending = prompt === ui.sendingPrompt;
    const label = [prompt.text.trim(), ...prompt.attachments.map((file) => file.name)].filter(Boolean).join(' · ');
    const state = sending ? 'Sending…' : prompt.error ? 'Failed' : 'Queued';
    const sendNow = h('button', {
      class: 'small',
      disabled: sending || ui.interruptingForPrompt || ui.snap.state === 'ended' || serverDown,
      tooltip: prompt.error ?? (ui.snap.state === 'busy' ? 'Interrupt the current turn and send this prompt' : 'Send this prompt next'),
      onclick: () => {
        document.getElementById('composer-input')?.focus();
        void sendQueuedPromptNow(ui, prompt);
      },
    }, 'Send now');
    const remove = h('button', {
      class: 'attachment-remove',
      'aria-label': 'Remove queued prompt',
      disabled: sending,
      onclick: () => {
        document.getElementById('composer-input')?.focus();
        removeQueuedPrompt(ui, prompt);
        renderPromptQueue(ui);
        void drainPromptQueue(ui);
      },
    }, icon('close'));
    return h('li', { class: 'queued-prompt' },
      h('span', { class: 'composer-status', tooltip: prompt.error }, state),
      h('span', { class: 'queued-prompt-text', tooltip: visibleText(label) }, visibleText(label)),
      sendNow, remove);
  }));
}

// Removes sent attachments from the composer.
function dropAttachments(ui: SessionUI, sent: PromptAttachment[]): void {
  if (!sent.length) return;
  ui.attachments = ui.attachments.filter((a) => !sent.includes(a));
  updateTray(ui);
}

function updateTray(ui: SessionUI): void {
  if (ui.snap.session_id === current) showTray('composer-attachments', () => ui.attachments);
}

// Draws the attachment row with this id, when it is on screen.
function showTray(id: string, list: () => PromptAttachment[], tray = document.getElementById(id)): void {
  if (tray) renderTray(tray, list(), (i) => { list().splice(i, 1); showTray(id, list); });
}

// The composer's attachment row and its paste and drop handling. `refresh`
// redraws the row on screen: reading files takes a moment, and the composer
// may have been drawn again meanwhile.
function attachmentTray(input: HTMLTextAreaElement, id: string, list: () => PromptAttachment[], refresh: () => void, onError: (message: string) => void): { tray: HTMLElement; wire: (box: HTMLElement) => void } {
  const tray = h('div', { id, class: 'attachment-list composer-attachments' });
  showTray(id, list, tray);
  const add = async (files: File[]) => {
    const errors = await addFiles(list(), files);
    refresh();
    for (const e of errors) onError(e);
  };
  return { tray, wire: (box) => acceptFiles(box, input, (files) => void add(files), () => bridge.clipboardFiles()) };
}

function composerPickers(ui?: SessionUI): HTMLElement {
  const s = ui?.snap;
  let label: string;
  let iconEl: Element;
  if (s) {
    label = modelLabel(s);
    iconEl = s.runtime.name === 'local'
      ? modelIcon(`${s.model} ${label} local`)
      : modelIcon(`${s.runtime.name} ${s.model} ${label}`);
  } else if (preferred.runtime === 'codex') {
    label = codexModels.find((m) => m.value === preferred.model)?.display_name || preferred.model || 'Codex';
    iconEl = modelIcon(`codex ${label}`);
  } else if (preferred.runtime === 'gemini') {
    label = geminiModels.find((m) => m.value === preferred.model)?.display_name || preferred.model || 'Gemini';
    iconEl = modelIcon(`gemini ${label}`);
  } else if (preferred.runtime === 'local') {
    label = localModels.find((m) => m.value === preferred.model)?.display_name || preferred.model || 'Local Models';
    iconEl = modelIcon(`${preferred.model} ${label} local`);
  } else {
    const preferredClaude = claudeModels.find((m) => (preferred.model ? m.value === preferred.model : m.is_default)) ?? (preferred.model ? undefined : claudeModels[0]);
    label = preferredClaude?.display_name || preferred.model || 'Claude Code';
    iconEl = preferredClaude || preferred.model
      ? modelIcon(`${preferred.model || preferredClaude?.value || ''} ${label}`)
      : runtimeIcon('claude-code');
  }
  const model = h('button', { class: 'pill composer-model', 'aria-haspopup': 'menu', 'aria-label': `Model: ${label}`, tooltip: 'Model', disabled: !!s && s.state !== 'idle' },
    iconEl,
    h('span', null, visibleText(label)), icon('chevron'));
  model.addEventListener('click', () =>
    showMenu(model, ui ? modelMenu(ui) : startMenu(), 'end', undefined, { searchable: true, searchPlaceholder: 'Search models…' }));
  const effort = effortLabel(s ? s.effort ?? '' : preferred.effort);
  const supported = s ? s.supported_efforts : preferredEfforts();
  const reasoning = h('button', { class: 'pill composer-effort', 'aria-haspopup': 'menu', 'aria-label': `Reasoning effort: ${effort}`,
    tooltip: supported.length ? 'Reasoning effort' : 'Reasoning effort is unavailable for this model',
    disabled: supported.length === 0 || (!!s && s.state !== 'idle') }, effort, icon('chevron'));
  reasoning.addEventListener('click', () => showMenu(reasoning, effortMenu(ui), 'end'));
  return h('div', { class: 'composer-pickers' }, model, reasoning);
}

// The rounded composer box: a growing text field over a row of controls.
function composerBox(input: HTMLTextAreaElement, controls: HTMLElement, button: HTMLElement, commands: PromptCommand[], pickers: HTMLElement, launch?: HTMLElement, tray?: HTMLElement): HTMLElement {
  input.rows = 1;
  // Grows with its text, up to a third of the window.
  const fit = () => {
    input.style.height = 'auto';
    input.style.height = `${Math.min(input.scrollHeight, window.innerHeight / 3)}px`;
  };
  input.addEventListener('input', fit);
  requestAnimationFrame(fit);
  const dictation = dictationControl(input);
  return h(
    'div',
    { class: 'composer-box' },
    tray ?? null,
    commandInput(input, commands),
    h('div', { class: 'composer-tools' }, dictation.bar, controls, launch ?? null, h('div', { class: 'composer-right' }, pickers, dictation.control, button)),
  );
}

function sendButton(disabled: boolean, send: () => void): HTMLElement {
  return h('button', { class: 'round-button send', tooltip: 'Send (Enter; Shift+Enter for a new line)', 'aria-label': 'Send', disabled, onclick: () => void send() }, icon('send'));
}

function updateComposerPlaceholder(ui: SessionUI, input = document.querySelector<HTMLTextAreaElement>('#composer-input')): void {
  if (!input || ui.snap.session_id !== current) return;
  if (ui.snap.state === 'ended') {
    input.placeholder = `${rt(ui)} has stopped. Start a new conversation to continue.`;
  } else if (ui.snap.state === 'busy' || ui.snap.state === 'interrupting') {
    input.placeholder = 'Queue a follow-up · Ctrl+Enter to send now';
  } else if (ui.snap.state === 'idle' && ui.promptSuggestion) {
    input.placeholder = `${ui.promptSuggestion} · Tab or →`;
  } else {
    input.placeholder = 'How can I help you today?';
  }
}

function renderComposer(ui: SessionUI): void {
  const box = document.getElementById('composer');
  if (!box || ui.snap.session_id !== current) return;
  const existing = document.getElementById('composer-input') as HTMLTextAreaElement | null;
  const draft = existing ? existing.value : ui.draft;
  const hadFocus = existing !== null && document.activeElement === existing;
  clear(box);
  const s = ui.snap;
  const busy = s.state === 'busy' || s.state === 'interrupting';
  const input = h('textarea', {
    id: 'composer-input',
    'aria-label': `Message to ${rt(ui)}`,
    disabled: s.state === 'ended' || serverDown,
  }) as HTMLTextAreaElement;
  updateComposerPlaceholder(ui, input);
  input.value = draft;
  const attach = attachmentTray(input, 'composer-attachments', () => ui.attachments, () => updateTray(ui), (message) => notice(ui, 'error', message));
  const send = async (now = false) => {
    if (ui.submittingDraft || input.disabled || (now && ui.interruptingForPrompt)) return;
    ui.submittingDraft = true;
    try {
      await finishDictation(input);
      if (serverDown || ui.snap.state === 'ended' || sessions.get(s.session_id) !== ui) return;
      const active = s.session_id === current ? document.querySelector<HTMLTextAreaElement>('#composer-input') : null;
      const text = active?.value ?? ui.draft;
      const files = ui.attachments.slice();
      if (!text.trim() && !files.length) {
        const next = ui.promptQueue.find((prompt) => prompt !== ui.sendingPrompt);
        if (now && next) void sendQueuedPromptNow(ui, next);
        return;
      }
      const side = files.length ? null : parseBtw(text);
      if (side !== null) {
        // A side question: answered beside the conversation, never queued.
        ui.draft = '';
        if (active) {
          active.value = '';
          active.dispatchEvent(new Event('input'));
        }
        ui.side.show(!side);
        if (side) void ui.side.ask(side);
        return;
      }
      const prompt = { text, attachments: files };
      ui.promptQueue.push(prompt);
      ui.draft = '';
      if (active) {
        active.value = '';
        active.dispatchEvent(new Event('input'));
      }
      dropAttachments(ui, files);
      if (now) void sendQueuedPromptNow(ui, prompt);
      else {
        renderPromptQueue(ui);
        void drainPromptQueue(ui);
      }
    } finally {
      ui.submittingDraft = false;
    }
  };
  input.addEventListener('input', () => {
    if (input.value && ui.promptSuggestion) {
      ui.promptSuggestion = '';
      updateComposerPlaceholder(ui, input);
    }
  });
  let lastEscape = -Infinity;
  input.addEventListener('keydown', (e) => {
    if (e.isComposing) return;
    if (e.key === 'Escape' && !e.shiftKey && !e.ctrlKey && !e.altKey && !e.metaKey
        && !input.value && !ui.attachments.length && ui.snap.state === 'idle' && menuEl.hidden) {
      if (e.repeat) return;
      if (e.timeStamp - lastEscape < 450) {
        const last = ui.transcript.querySelectorAll<HTMLButtonElement>('.msg.user .edit-prompt');
        last.item(last.length - 1)?.click();
        lastEscape = -Infinity;
      } else lastEscape = e.timeStamp;
      return;
    }
    lastEscape = -Infinity;
    if ((e.key === 'Tab' || e.key === 'ArrowRight') && !e.shiftKey && !e.ctrlKey && !e.altKey && !e.metaKey
        && !input.value && ui.snap.state === 'idle' && ui.promptSuggestion) {
      e.preventDefault();
      input.setRangeText(ui.promptSuggestion, 0, 0, 'end');
      input.dispatchEvent(new Event('input'));
    } else if (e.key === 'Enter' && !e.shiftKey && !e.altKey) {
      e.preventDefault();
      if (!e.repeat) void send(e.ctrlKey || e.metaKey);
    }
  });
  const button = busy || s.state === 'starting'
    ? h('button', { class: 'round-button send', tooltip: 'Queue prompt (Enter)', 'aria-label': 'Queue prompt', onclick: () => void send() }, icon('send'))
    : sendButton(input.disabled, () => void send());
  const stop = busy ? h('button', {
    class: 'round-button stop', tooltip: 'Interrupt the current turn (Esc)', 'aria-label': 'Interrupt',
    disabled: s.state === 'interrupting', onclick: () => void interruptTurn(ui),
  }, icon('stop')) : null;
  const canSwitch = s.state === 'idle' || s.state === 'ended';
  const launch = s.scratch ? undefined : h(
    'button',
    { class: 'pill launch-mode', 'aria-haspopup': 'menu', tooltip: 'Project launch mode', disabled: !canSwitch },
    h('span', null, s.trusted ? 'Trusted' : 'Restricted'),
    icon('chevron'),
  );
  const switchTrust = async (trusted: boolean) => {
    if (s.trusted === trusted) return;
    const confirmed = await showDialog<boolean>(
      trusted ? 'Trust this project?' : 'Switch to restricted launch?',
      (_body, close) => [
        h('p', null, trusted ? 'Project instruction files will be loaded. Hooks, MCP servers, skills, rules and settings stay inactive.' : 'Project configuration will stay inactive. Any saved trust for this folder will be removed.'),
        trusted ? sourceList(s.sources.filter((source) => source.kind === 'instructions')) : null,
        h('p', null, 'Changing launch mode starts a new conversation and clears the current conversation history.'),
        buttonRow(
          h('button', { onclick: () => close(false) }, 'Cancel'),
          h('button', { class: 'primary', onclick: () => close(true) }, trusted ? 'Trust project' : 'Open restricted'),
        ),
      ],
      false,
    );
    if (!confirmed) return;
    const r = await call('session/setTrust', { session_id: s.session_id, trust: trusted ? 'trust_project' : 'open_restricted' });
    if (!r.ok) notice(ui, 'error', errorText(r.error));
  };
  if (launch) launch.addEventListener('click', () => showMenu(launch, [
    { heading: true, label: 'Project launch mode' },
    { label: 'Restricted', checked: !s.trusted, disabled: s.trusted && !canSwitch, run: () => void switchTrust(false) },
    { label: 'Trust project', checked: s.trusted, disabled: !s.trusted && !canSwitch, run: () => void switchTrust(true) },
  ], 'end'));
  const actions = h('div', { class: 'composer-actions' }, stop, button);
  const composer = composerBox(input, h('div', { id: 'session-controls', class: 'session-controls' }), actions, promptCommands(s), composerPickers(ui), launch, attach.tray);
  const queue = h('ul', { id: 'composer-queue', 'aria-label': 'Queued prompts' });
  renderPromptQueue(ui, queue);
  attach.wire(composer);
  box.append(queue, composer);
  renderControls(ui);
  if (!ui.editor && (hadFocus || (s.state !== 'ended' && !busy && !ui.approvals.length && !dialogEl.open))) input.focus();
}

// Where a chat started from the welcome screen runs: a private folder, or
// a project picked with Open project….
function renderWelcome(): void {
  $('#welcome-title').textContent = greeting();
  const box = $('#welcome-composer');
  const existing = document.getElementById('welcome-input') as HTMLTextAreaElement | null;
  const draft = existing?.value ?? '';
  clear(box);
  const input = h('textarea', { id: 'welcome-input', 'aria-label': `Message to ${runtimeTitle(preferred.runtime)}`, disabled: serverDown }) as HTMLTextAreaElement;
  input.placeholder = 'How can I help you today?';
  input.value = draft;
  const attach = attachmentTray(input, 'welcome-attachments', () => welcomeAttachments, () => showTray('welcome-attachments', () => welcomeAttachments), (message) => void showDialog<void>('Not attached', (_b, close) => [h('p', null, message), buttonRow(h('button', { class: 'primary', onclick: () => close() }, 'OK'))], undefined));
  let sending = false;
  let composerEl: HTMLElement | null = null;
  const setSendingUI = (on: boolean) => {
    if (!composerEl) return;
    composerEl.classList.toggle('sending', on);
    input.readOnly = on;
    for (const b of composerEl.querySelectorAll<HTMLButtonElement>('button')) {
      if (on) {
        if (!b.dataset.prevDisabled) b.dataset.prevDisabled = b.disabled ? '1' : '0';
        b.disabled = true;
      } else if (b.dataset.prevDisabled !== undefined) {
        b.disabled = b.dataset.prevDisabled === '1';
        delete b.dataset.prevDisabled;
      }
    }
  };
  const send = async () => {
    if (sending) return;
    sending = true;
    setSendingUI(true);
    try {
      await finishDictation(input);
      const text = input.value;
      if ((!text.trim() && !welcomeAttachments.length) || serverDown) return;
      input.disabled = true;
      input.value = '';
      await newChat(text, {}, takeWelcomeAttachments());
    } finally {
      sending = false;
      if (composerEl?.isConnected) {
        input.disabled = serverDown;
        setSendingUI(false);
      }
    }
  };
  input.addEventListener('keydown', (e) => {
    if (e.key === 'Enter' && !e.shiftKey && !e.isComposing) {
      e.preventDefault();
      void send();
    }
  });
  const place = h('div', { class: 'session-controls' }, h('span', { class: 'pill', tooltip: 'Chat without a project. Uses an empty temporary folder that is deleted when the chat closes. Messages go to the selected AI provider.' }, icon('chat'), h('span', null, 'Private chat')));
  const composer = composerBox(input, place, sendButton(serverDown, () => void send()), promptCommands(), composerPickers(), undefined, attach.tray);
  composerEl = composer;
  attach.wire(composer);
  box.append(composer);
  if (!dialogEl.open) input.focus();
}

function welcomeDraft(): string {
  const input = document.getElementById('welcome-input') as HTMLTextAreaElement | null;
  const text = input?.value ?? '';
  if (input) { input.value = ''; input.dispatchEvent(new Event('input')); }
  return text;
}

// The welcome screen's attachments, moved to the chat being started.
function takeWelcomeAttachments(): PromptAttachment[] {
  const taken = welcomeAttachments.splice(0);
  showTray('welcome-attachments', () => welcomeAttachments);
  return taken;
}

// ------------------------------------------------------------------ transcript

function stickToBottom(ui: SessionUI, fn: () => void): void {
  const stick = isNearBottom(ui.transcript);
  fn();
  if (stick) ui.transcript.scrollTop = ui.transcript.scrollHeight;
}

function notice(ui: SessionUI, level: 'info' | 'warn' | 'error', text: string, ...extra: Child[]): void {
  stickToBottom(ui, () => {
    const el = h('div', { class: `notice ${level}`, role: level === 'error' ? 'alert' : undefined });
    if (level === 'error') {
      const dismiss = h('button', {
        class: 'tool-button small-icon', tooltip: 'Dismiss error', 'aria-label': 'Dismiss error',
        onclick: () => {
          el.remove();
          updateEmpty(ui);
        },
      }, icon('close'));
      el.append(h('div', { class: 'notice-header' }, h('span', null, visibleText(text)), dismiss));
    } else {
      append(el, visibleText(text));
    }
    append(el, ...extra);
    ui.transcript.appendChild(el);
  });
  updateEmpty(ui);
}

function noticeTurnError(ui: SessionUI, message: string): void {
  // The runtime reports a dismissed folder picker as an error. Cancellation is silent.
  if (message === 'folder was not chosen by the person' || ui.turnErrors.has(message)) return;
  ui.turnErrors.add(message);
  notice(ui, 'error', message);
}

function toolSummary(ui: SessionUI, tool: string, input: Record<string, unknown>): string {
  const s = (k: string) => (typeof input[k] === 'string' ? (input[k] as string) : '');
  const base = ui.snap.project.launch_dir;
  if (s('description')) return s('description');
  if (tool === 'Bash' || tool === 'command') return s('command').split('\n')[0] ?? '';
  if (Array.isArray(input.paths)) return (input.paths as unknown[]).map((p) => relativeTo(base, String(p))).join(', ');
  if (s('file_path')) return relativeTo(base, s('file_path'));
  if (s('notebook_path')) return relativeTo(base, s('notebook_path'));
  if (s('pattern')) return s('pattern') + (s('path') ? ` in ${relativeTo(base, s('path'))}` : '');
  if (s('url')) return s('url');
  if (s('query')) return s('query');
  if (tool === 'web_search' && Array.isArray(input.queries)) return input.queries.join(', ');
  return '';
}

function jsonBlock(value: unknown): HTMLElement {
  return h('pre', { class: 'json' }, visibleText(JSON.stringify(value, null, 2)));
}

function finishStream(ui: SessionUI): void {
  if (!ui.stream) return;
  const { el, text } = ui.stream;
  ui.stream = null;
  stickToBottom(ui, () => {
    el.classList.remove('plain', 'streaming');
    el.replaceChildren(renderMarkdown(text, openLink, copyText));
    ui.responseText.push(text);
  });
}

// The current turn's answer, created at its first text or tool call: the
// model's avatar and name, then everything it did, then Copy and the time.
function responseBody(ui: SessionUI): HTMLElement {
  if (!ui.response || !ui.transcript.contains(ui.response)) {
    ui.transcript.querySelectorAll('.msg.latest').forEach((el) => el.classList.remove('latest'));
    const texts: string[] = [];
    ui.responseText = texts;
    ui.response = h(
      'div',
      { class: 'msg assistant latest' },
      h('div', { class: 'msg-head' }, h('span', { class: 'msg-avatar' }, modelIcon(`${ui.snap.model} ${modelLabel(ui.snap)}`)), h('span', { class: 'msg-model' }, visibleText(modelLabel(ui.snap)))),
      h('div', { class: 'response-body' }),
      h('div', { class: 'msg-actions' }, copyButton('tool-button', () => texts.join('\n\n'), copyText, false), h('span', { class: 'msg-meta' })),
    );
    ui.transcript.appendChild(ui.response);
    updateEmpty(ui);
  }
  return ui.response.querySelector('.response-body') as HTMLElement;
}

// Consecutive tool calls fold into one collapsed group: "5 tool calls".
function addToolCard(ui: SessionUI, card: HTMLElement): void {
  const body = responseBody(ui);
  const last = body.lastElementChild as HTMLElement | null;
  if (last?.classList.contains('tool-group')) {
    last.querySelector('.tool-group-body')!.appendChild(card);
    updateToolGroup(last);
  } else if (last?.classList.contains('tool') && last.dataset.tool) {
    const group = h(
      'div',
      { class: 'tool-group' },
      h(
        'details',
        null,
        h('summary', null, icon('chevron-right'), h('span', { class: 'tool-name' }), h('span', { class: 'tool-summary' }), h('span', { class: 'tool-state' })),
        h('div', { class: 'tool-group-body' }),
      ),
    );
    last.replaceWith(group);
    group.querySelector('.tool-group-body')!.append(last, card);
    updateToolGroup(group);
  } else {
    body.appendChild(card);
  }
}

function updateToolGroup(group: HTMLElement | null): void {
  if (!group) return;
  const cards = [...group.querySelectorAll<HTMLElement>('.tool-group-body > .tool')];
  const counts = new Map<string, number>();
  for (const c of cards) counts.set(c.dataset.tool ?? 'tool', (counts.get(c.dataset.tool ?? 'tool') ?? 0) + 1);
  const running = cards.filter((c) => c.classList.contains('running')).length;
  const errors = cards.filter((c) => c.classList.contains('error')).length;
  group.querySelector('.tool-name')!.textContent = plural(cards.length, 'tool call');
  group.querySelector('.tool-summary')!.textContent = visibleText([...counts].map(([k, n]) => (n > 1 ? `${k} ×${n}` : k)).join(', '));
  group.querySelector('.tool-state')!.textContent = running ? '· running…' : errors ? `· ${plural(errors, 'error')}` : '';
  group.classList.toggle('running', running > 0);
  group.classList.toggle('error', errors > 0 && !running);
}

function toolActivity(tool: string): string {
  switch (tool) {
    case 'Bash': case 'command': return 'Running command…';
    case 'Read': case 'NotebookRead': case 'image_view': return 'Reading…';
    case 'Grep': case 'Glob': case 'WebSearch': case 'web_search': return 'Searching…';
    case 'Edit': case 'Write': case 'MultiEdit': case 'NotebookEdit': case 'file_change': return 'Editing…';
    case 'EnterPlanMode': case 'ExitPlanMode': case 'TodoWrite': case 'TaskCreate': case 'TaskUpdate': return 'Planning…';
    case 'Agent': case 'Task': return 'Running agent…';
    case 'WebFetch': return 'Fetching…';
    default: return 'Using tools…';
  }
}

function updateActivity(ui: SessionUI): void {
  if (!ui.activity) return;
  const running = [...ui.tools.values()].filter((card) => card.classList.contains('running'));
  const paused = ui.approvals.length > 0 || ui.snap.state === 'interrupting';
  const label = ui.snap.state === 'interrupting' ? 'Interrupting…'
    : ui.approvals.length ? 'Waiting for you'
    : running.length ? toolActivity(running[running.length - 1]!.dataset.tool ?? '')
    : ui.compacting ? 'Compacting context…'
    : ui.stream ? 'Responding…'
    : ui.snap.mode === 'plan' ? 'Planning…' : 'Thinking…';
  ui.transcript.classList.toggle('activity-paused', paused);
  ui.activity.classList.toggle('paused', paused);
  const text = ui.activity.querySelector('.activity-label')!;
  if (text.textContent !== label) text.textContent = label;
  if (ui.transcript.lastElementChild !== ui.activity)
    stickToBottom(ui, () => ui.transcript.appendChild(ui.activity!));
}

function finishActivity(ui: SessionUI): void {
  ui.activity?.remove();
  ui.activity = null;
  ui.transcript.classList.remove('activity-paused');
  for (const card of ui.tools.values()) {
    if (!card.classList.contains('running')) continue;
    card.classList.remove('running');
    card.querySelector('.tool-state')!.textContent = '· ended';
    updateToolGroup(card.closest<HTMLElement>('.tool-group'));
  }
  ui.tools.clear();
}

function renderAssistantImage(ui: SessionUI, event: SessionEvent): void {
  if (typeof event.id !== 'string') return;
  const id = event.id;
  const sessionId = ui.snap.session_id;
  const caption = typeof event.caption === 'string' ? visibleText(event.caption) : '';
  const figure = h('figure', { class: 'assistant-image' }, h('span', { class: 'muted' }, 'Loading image…'));
  stickToBottom(ui, () => responseBody(ui).appendChild(figure));

  void call<AssistantImage>('session/readImage', { session_id: sessionId, id }).then((result) => {
    const unavailable = () => figure.replaceChildren(h('figcaption', { class: 'muted' },
      caption ? `Image unavailable · ${caption}` : 'Image unavailable'));
    if (!result.ok || !/^image\/(?:png|jpeg|gif|webp|svg\+xml)$/.test(result.result.media_type)) {
      unavailable();
      return;
    }
    const source = `data:${result.result.media_type};base64,${result.result.data}`;
    const image = (className?: string) => {
      const element = h('img', { class: className });
      element.alt = caption || 'Assistant image';
      element.src = source;
      return element;
    };
    const preview = image();
    preview.addEventListener('error', unavailable, { once: true });
    const open = () => void showDialog(caption || 'Image', () => {
      const error = h('span', { role: 'status' });
      const save = h('button', { type: 'button', onclick: () => void window.licode.saveImage(sessionId, id).then((reply) => {
        error.textContent = reply.ok ? '' : errorText(reply.error);
      }) }, 'Save image');
      return [image('assistant-image-full'), h('div', { class: 'dialog-actions' }, error, save)];
    }, undefined, true);
    stickToBottom(ui, () => figure.replaceChildren(
      h('button', { class: 'assistant-image-preview', type: 'button', 'aria-label': 'View image', onclick: open }, preview),
      ...(caption ? [h('figcaption', null, caption)] : []),
    ));
  });
}

const rewindWarning = 'Files changed after this message are not reverted';

function updateEditButtons(ui: SessionUI): void {
  const { can_rewind, rewind_turns, state } = ui.snap;
  const allowed = new Set(rewind_turns);
  for (const button of ui.transcript.querySelectorAll<HTMLButtonElement>('.edit-prompt')) {
    const turn = Number(button.closest<HTMLElement>('.msg.user')?.dataset.turn);
    button.hidden = !can_rewind;
    button.disabled = serverDown || state !== 'idle' || !allowed.has(turn) || !!ui.editor?.sending;
    button.dataset.tooltip = state !== 'idle' ? 'Editing requires an idle session'
      : !allowed.has(turn) ? 'No rewind point for this message in the current context'
      : `Edit and replace this message and all later turns. ${rewindWarning}`;
    button.parentElement!.dataset.tooltip = can_rewind ? '' : 'This runtime requires a saved session to edit messages';
  }
}

function editMessage(ui: SessionUI, bubble: HTMLElement, turn: number, original: string,
                     attached: AttachmentSummary[], sent?: PromptAttachment[]): void {
  if (serverDown || ui.editor?.sending || ui.snap.state !== 'idle' || !ui.snap.rewind_turns.includes(turn)) return;
  ui.editor?.cancel();
  const previous = Array.from(bubble.childNodes);
  const input = h('textarea', { 'aria-label': 'Edit message', value: original });
  const cancel = () => {
    bubble.replaceChildren(...previous);
    bubble.classList.remove('editing');
    ui.editor = undefined;
    updateEditButtons(ui);
    if (ui.snap.session_id === current) document.getElementById('composer-input')?.focus();
  };
  const editor = { cancel, sending: false };
  ui.editor = editor;
  const submit = async () => {
    if (ui.editor !== editor || editor.sending || ui.snap.state !== 'idle' || (!input.value.trim() && !sent?.length)) return;
    editor.sending = input.disabled = send.disabled = dismiss.disabled = true;
    updateEditButtons(ui);
    const r = await sendMessage(ui, { text: input.value, attachments: sent ?? [] }, turn);
    if (!r.ok && ui.editor === editor) {
      editor.sending = input.disabled = send.disabled = dismiss.disabled = false;
      notice(ui, 'error', errorText(r.error));
      updateEditButtons(ui);
      input.focus();
    }
  };
  const send = h('button', { class: 'primary', onclick: () => void submit() }, 'Send');
  const dismiss = h('button', { onclick: cancel }, 'Cancel');
  input.addEventListener('keydown', (e) => {
    if (e.isComposing || e.shiftKey || (e.key !== 'Escape' && e.key !== 'Enter')) return;
    e.preventDefault();
    e.stopPropagation();
    if (e.key === 'Escape') cancel();
    else if (!e.repeat) void submit();
  });
  bubble.classList.add('editing');
  bubble.replaceChildren(h('div', { class: 'composer' }, h('div', { class: 'composer-box' },
    attached.length ? sent ? sentChips(attached, sent) : h('div', { class: 'edit-warning' }, 'Original attachments unavailable. They will be dropped.') : null,
    input, h('div', { class: 'edit-warning' }, `Sending replaces this message and all later turns. ${rewindWarning}.`),
    buttonRow(dismiss, send))));
  input.focus();
  input.setSelectionRange(input.value.length, input.value.length);
  bubble.scrollIntoView({ block: 'nearest' });
}

function onEvent(ui: SessionUI, e: SessionEvent): void {
  ui.events.push(e);
  if (ui.events.length > MAX_DEBUG_EVENTS) ui.events.splice(0, ui.events.length - MAX_DEBUG_EVENTS);
  if (debugListener && ui.snap.session_id === current) debugListener(e);
  const t = ui.transcript;
  switch (e.type) {
    case 'session_started':
      notice(ui, 'info', `${rt(ui)} ${String(e.runtime_version ?? '')} started · model ${String(e.model ?? '')}`);
      break;
    case 'turn_started': {
      ui.promptSuggestion = '';
      updateComposerPlaceholder(ui);
      finishStream(ui);
      ui.turnErrors.clear();
      finishActivity(ui);
      ui.response = null;
      ui.compacting = e.text === '/compact';
      ui.activity = h('div', { class: 'turn-activity' }, icon('sparkle'), h('span', { class: 'activity-label' }));
      const attached = Array.isArray(e.attachments) ? (e.attachments as AttachmentSummary[]) : [];
      // This window's own prompt: its pictures are still in memory.
      const outgoing = ui.outgoing.shift();
      const sent = outgoing?.attachments.length === attached.length ? outgoing.attachments : undefined;
      const turn = Number(e.turn);
      if (!ui.title) {
        const first = String(e.text ?? '').trim().split('\n')[0] || String(attached[0]?.name ?? '');
        ui.title = first.length > 80 ? `${first.slice(0, 79)}…` : first;
        renderSidebar();
        if (ui.snap.session_id === current) {
          document.title = `${visibleText(sessionTitle(ui))} — Licode`;
          renderTitlebar(ui);
        }
      }
      const text = String(e.text ?? '');
      stickToBottom(ui, () =>
        t.appendChild(
          h(
            'div',
            { class: 'msg user', 'data-turn': String(turn) },
            attached.length ? sentChips(attached, sent) : null,
            text.trim() || !attached.length ? h('div', { class: 'msg-body' }, visibleText(text)) : null,
            h('div', { class: 'msg-actions' }, copyButton('tool-button', () => text, copyText, false),
              h('button', { class: 'tool-button edit-prompt', 'aria-label': 'Edit', disabled: true, hidden: !ui.snap.can_rewind,
                onclick: (event) => editMessage(ui, (event.currentTarget as HTMLElement).closest<HTMLElement>('.msg.user')!,
                  turn, outgoing?.text ?? text, attached, sent) }, icon('compose'))),
          ),
        ),
      );
      t.scrollTop = t.scrollHeight;
      break;
    }
    case 'prompt_suggestion': {
      const input = ui.snap.session_id === current ? document.querySelector<HTMLTextAreaElement>('#composer-input') : null;
      if (!(input?.value ?? ui.draft) && typeof e.text === 'string') {
        ui.promptSuggestion = visibleText(e.text);
        updateComposerPlaceholder(ui, input);
      }
      break;
    }
    case 'image':
      renderAssistantImage(ui, e);
      break;
    case 'text_delta': {
      stickToBottom(ui, () => {
        if (!ui.stream) {
          const el = h('div', { class: 'msg-body plain streaming' });
          responseBody(ui).appendChild(el);
          ui.stream = { el, text: '' };
        }
        ui.stream.text += String(e.text ?? '');
        ui.stream.el.textContent = visibleText(ui.stream.text);
      });
      break;
    }
    case 'text': {
      const text = String(e.text ?? '');
      // Older local and Gemini responses can omit the streamed flag.
      const replacesPreview = e.streamed ?? (text === ui.stream?.text);
      const preview = replacesPreview ? ui.stream?.el : undefined;
      if (!preview) finishStream(ui);
      stickToBottom(ui, () => {
        const body = h('div', { class: 'msg-body' });
        body.appendChild(renderMarkdown(text, openLink, copyText));
        if (preview) preview.replaceWith(body);
        else responseBody(ui).appendChild(body);
        ui.responseText.push(text);
        ui.stream = null;
      });
      break;
    }
    case 'tool_call': {
      finishStream(ui);
      const tool = String(e.tool ?? '');
      const input = (e.input ?? {}) as Record<string, unknown>;
      // Open WebUI's tool line: a quiet summary that opens to its details.
      const card = h(
        'div',
        { class: 'tool running', 'data-tool': tool },
        h(
          'details',
          null,
          h(
            'summary',
            null,
            icon('chevron-right'),
            h('span', { class: 'tool-name' }, visibleText(tool)),
            h('span', { class: 'tool-summary' }, visibleText(toolSummary(ui, tool, input))),
            h('span', { class: 'tool-state' }, '· running…'),
          ),
          h('div', { class: 'tool-panel' }, h('div', { class: 'tool-label' }, 'Input'), jsonBlock(input)),
        ),
      );
      ui.tools.set(String(e.tool_use_id ?? ''), card);
      stickToBottom(ui, () => addToolCard(ui, card));
      break;
    }
    case 'tool_result': {
      const card = ui.tools.get(String(e.tool_use_id ?? ''));
      const content = String(e.content ?? '');
      const lines = content.split('\n');
      const label = `${e.is_error ? 'Error' : 'Result'} · ${plural(lines.length, 'line')}${e.truncated ? ' · truncated' : ''}`;
      const result = [h('div', { class: 'tool-label' }, label), h('pre', { class: e.is_error ? 'tool-error' : '' }, visibleText(content))];
      stickToBottom(ui, () => {
        if (!card) {
          responseBody(ui).appendChild(h('div', { class: `tool${e.is_error ? ' error' : ''}` }, ...result));
          return;
        }
        card.classList.remove('running');
        if (e.input && typeof e.input === 'object') {
          const input = e.input as Record<string, unknown>;
          card.querySelector('.tool-panel .json')?.replaceWith(jsonBlock(input));
          card.querySelector('.tool-summary')!.textContent = visibleText(toolSummary(ui, String(e.tool ?? ''), input));
        }
        card.querySelector('.tool-panel')!.append(...result);
        card.querySelector('.tool-state')!.textContent = e.is_error ? '· error' : `· ${plural(lines.length, 'line')}`;
        card.classList.toggle('error', Boolean(e.is_error));
        updateToolGroup(card.closest<HTMLElement>('.tool-group'));
      });
      break;
    }
    case 'approval_allowed': {
      const card = ui.tools.get(String(e.tool_use_id ?? ''));
      const then = e.then_mode ? `, then ${String(e.then_mode)} after this turn` : '';
      const line = h('div', { class: 'decision allowed' }, `✓ Allowed by you${then}`);
      stickToBottom(ui, () => (card ?? t).appendChild(line));
      break;
    }
    case 'approval_denied': {
      const card = ui.tools.get(String(e.tool_use_id ?? ''));
      const by = e.decided_by === 'claude' ? 'Claude Code'
        : e.decided_by === 'codex' ? 'Codex'
        : e.decided_by === 'gemini' ? 'Gemini'
        : e.decided_by === 'local' ? 'Local Models'
        : e.decided_by === 'licode' ? 'Licode' : 'you';
      const reason = e.reason ? `: ${String(e.reason)}` : '';
      const line = h('div', { class: 'decision denied' }, visibleText(`✗ Denied by ${by}${reason}`));
      stickToBottom(ui, () => (card ?? t).appendChild(line));
      break;
    }
    case 'approval_cancelled':
      notice(ui, 'info', e.cancelled_by === 'cancelled_by_runtime' || e.cancelled_by === 'codex' ? `${rt(ui)} withdrew an approval request.` : 'Approval request closed.');
      break;
    case 'mode_changed':
      notice(ui, 'info', `Permission mode: ${String(e.mode ?? '')}`);
      break;
    case 'model_changed':
      notice(ui, 'info', `Model: ${String(e.model ?? '')}`);
      break;
    case 'effort_changed':
      notice(ui, 'info', `Reasoning effort: ${String(e.effort ?? '')}`);
      break;
    case 'compaction': {
      finishStream(ui);
      const tokens = typeof e.tokens_before === 'number' && typeof e.tokens_after === 'number'
        ? ` · ${formatTokens(e.tokens_before)} → ${formatTokens(e.tokens_after)} tokens` : '';
      const text = `Context compacted (${String(e.trigger)})${tokens}`;
      if (ui.response && ui.transcript.contains(ui.response))
        stickToBottom(ui, () => responseBody(ui).appendChild(h('div', { class: 'notice info' }, text)));
      else
        notice(ui, 'info', text);
      break;
    }
    case 'usage': {
      const tokens = (e.tokens ?? {}) as Record<string, number>;
      const parts = [`${formatTokens(tokens.input_tokens ?? 0)} in`, `${formatTokens(tokens.output_tokens ?? 0)} out`];
      if (typeof e.cost_usd === 'number') parts.push(`$${e.cost_usd.toFixed(4)} (estimated by ${rt(ui)})`);
      stickToBottom(ui, () => {
        // The model Claude Code reported for the turn, now known.
        const name = ui.response?.querySelector('.msg-model');
        if (name) name.textContent = visibleText(modelLabel(ui.snap));
        const meta = ui.response?.querySelector('.msg-meta');
        if (meta) meta.textContent = [new Date().toLocaleTimeString([], { hour: '2-digit', minute: '2-digit' }), ...parts].join(' · ');
        else t.appendChild(h('div', { class: 'turn-meta' }, parts.join(' · ')));
      });
      break;
    }
    case 'error':
      noticeTurnError(ui, String(e.message ?? 'Error'));
      break;
    case 'turn_completed':
      finishStream(ui);
      break;
    case 'runtime_exited':
      finishStream(ui);
      finishActivity(ui);
      break;
    default:
      break; // Raw events appear only in the Events view.
  }
  updateActivity(ui);
  updateEmpty(ui);
}

// ------------------------------------------------------------------ approvals

function approvalDetails(ui: SessionUI, a: Approval): Child[] {
  const input = a.input;
  const s = (k: string) => (typeof input[k] === 'string' ? (input[k] as string) : '');
  const out: Child[] = [];
  if (a.tool === 'Bash' && s('command')) {
    out.push(h('pre', { class: 'command' }, visibleText(s('command'))));
  } else if (a.tool === 'Edit' && s('file_path')) {
    out.push(h('div', null, h('code', null, visibleText(relativeTo(ui.snap.project.launch_dir, s('file_path'))))));
    out.push(
      h(
        'pre',
        { class: 'diff' },
        ...s('old_string').split('\n').map((l) => h('div', { class: 'del' }, visibleText('- ' + l))),
        ...s('new_string').split('\n').map((l) => h('div', { class: 'add' }, visibleText('+ ' + l))),
      ),
    );
  } else if (a.tool === 'Write' && s('file_path')) {
    const lines = s('content').split('\n');
    out.push(h('div', null, h('code', null, visibleText(relativeTo(ui.snap.project.launch_dir, s('file_path')))), h('span', { class: 'muted' }, ` · ${plural(lines.length, 'line')}`)));
    out.push(h('pre', { class: 'diff' }, ...lines.slice(0, 40).map((l) => h('div', { class: 'add' }, visibleText('+ ' + l))), lines.length > 40 ? h('div', { class: 'muted' }, `… ${lines.length - 40} more lines`) : null));
  } else if (a.tool === 'ExitPlanMode' && s('plan')) {
    const plan = h('div', { class: 'plan' });
    plan.appendChild(renderMarkdown(s('plan'), openLink));
    out.push(plan);
  } else {
    out.push(jsonBlock(input));
  }
  return out;
}

interface UserQuestion {
  header?: string;
  question?: string;
  multiSelect?: boolean;
  isSecret?: boolean;
  isOther?: boolean;
  options?: { label: string; description?: string }[] | null;
}

// Mirrors questionsAnswerable() in licode-core: anything else can only be skipped.
function answerableQuestions(a: Approval): UserQuestion[] | null {
  const list = a.input.questions;
  if (!Array.isArray(list) || !list.length) return null;
  for (const q of list) {
    if (!q || typeof q !== 'object' || Array.isArray(q)) return null;
    const options = (q as UserQuestion).options;
    if (options != null && (!Array.isArray(options)
      || options.some((o) => !o || typeof o !== 'object' || typeof o.label !== 'string'))) return null;
    if (!options?.length && !allowsCustomText(q as UserQuestion)) return null;
  }
  return list as UserQuestion[];
}

// Codex "isOther": false with options means only the listed options.
function allowsCustomText(q: UserQuestion): boolean {
  return !(q.isOther === false && Array.isArray(q.options) && q.options.length > 0);
}

function renderQuestions(ui: SessionUI, a: Approval, questions: UserQuestion[], area: HTMLElement): void {
  const readers: (() => (number | string)[])[] = [];
  const submit = h('button', { class: 'primary', disabled: true }, 'Submit answers');
  const update = () => { submit.disabled = !readers.every((read) => read().length > 0); };
  const fields = questions.map((question, index) => {
    const field = h('fieldset', { class: 'question' },
      h('legend', null, visibleText(String(question.header ?? ''))),
      h('div', { class: 'question-text' }, visibleText(String(question.question ?? ''))));
    const choices = (question.options ?? []).map((option) => {
      const input = h('input', { type: question.multiSelect ? 'checkbox' : 'radio' });
      input.name = `question-${index}`;
      field.append(h('label', { class: 'question-option' }, input,
        h('span', null, h('strong', null, visibleText(option.label)),
          option.description ? h('span', { class: 'muted' }, visibleText(String(option.description))) : null)));
      input.addEventListener('change', () => {
        if (!question.multiSelect && custom) custom.value = '';
        update();
      });
      return input;
    });
    let custom: HTMLInputElement | null = null;
    if (allowsCustomText(question)) {
      const text = h('input', { type: question.isSecret ? 'password' : 'text', class: 'question-custom',
        'aria-label': `Custom answer for ${String(question.header ?? '')}` });
      text.placeholder = choices.length ? 'Other answer…' : 'Your answer…';
      text.addEventListener('input', () => {
        if (!question.multiSelect && text.value.trim()) choices.forEach((choice) => { choice.checked = false; });
        update();
      });
      field.append(text);
      custom = text;
    }
    readers.push(() => {
      const result: (number | string)[] = choices.flatMap((choice, i) => choice.checked ? [i] : []);
      if (custom?.value.trim()) result.push(custom.value);
      return result;
    });
    return field;
  });
  const skip = h('button', null, 'Skip');
  const send = async (decision: string) => {
    submit.disabled = skip.disabled = true;
    const r = await call('approval/answer', { session_id: ui.snap.session_id, request_id: a.request_id,
      decision, ...(decision === 'allow' ? { answers: readers.map((read) => read()) } : {}) });
    if (!r.ok) {
      notice(ui, 'error', `Question: ${errorText(r.error)}`);
      skip.disabled = false;
      update();
    }
  };
  submit.addEventListener('click', () => void send('allow'));
  skip.addEventListener('click', () => void send('deny'));
  area.append(h('section', { class: 'approval question-card', 'data-question-id': a.request_id, role: 'region', 'aria-label': 'Questions from ' + rt(ui) },
    h('div', { class: 'approval-title' }, `${rt(ui)} has questions`),
    h('div', { class: 'approval-body' }, ...fields),
    h('div', { class: 'button-row' }, skip, submit)));
}

// A plan to review: approve and pick the mode to continue in, or send
// feedback and keep planning. Keyed like a question card so a re-render
// keeps the typed feedback.
function renderPlanApproval(ui: SessionUI, a: Approval, area: HTMLElement): void {
  const send = async (o: ApprovalOption, message?: string) => {
    if (ui.answeringPlan) return;
    ui.answeringPlan = true;
    const params: Record<string, unknown> = { session_id: ui.snap.session_id, request_id: a.request_id, decision: o.decision };
    if (o.mode) params.mode = o.mode;
    if (message) params.message = message;
    const r = await call('approval/answer', params);
    ui.answeringPlan = false;
    if (!r.ok) notice(ui, 'error', `Plan: ${errorText(r.error)}`);
    void drainPromptQueue(ui);
  };
  const capital = (t: string) => t.charAt(0).toUpperCase() + t.slice(1);
  const approve = a.options.filter((o) => o.decision !== 'deny');
  const keep = a.options.find((o) => o.decision === 'deny');
  const plan = typeof a.input.plan === 'string' ? a.input.plan : '';
  const feedback = h('textarea', { class: 'plan-feedback', 'aria-label': 'Plan feedback' });
  feedback.rows = 1;
  feedback.placeholder = `Tell ${rt(ui)} what to change…`;
  const revise = keep
    ? h('button', { 'data-key': keep.key, tooltip: `Shortcut: ${keep.key}`, onclick: () => void send(keep, feedback.value.trim()) },
      h('kbd', null, keep.key), ' ', 'Keep planning')
    : null;
  feedback.addEventListener('input', () => {
    if (revise) revise.lastChild!.textContent = feedback.value.trim() ? 'Revise plan' : 'Keep planning';
  });
  feedback.addEventListener('keydown', (e) => {
    if (e.key === 'Enter' && (e.ctrlKey || e.metaKey) && keep && feedback.value.trim()) {
      e.preventDefault();
      void send(keep, feedback.value.trim());
    }
  });
  const buttons = approve.map((o, i) =>
    h('button', { class: i === 0 ? 'primary' : '', 'data-key': o.key, tooltip: `Shortcut: ${o.key}`, onclick: () => void send(o) },
      h('kbd', null, o.key), ' ', capital(o.label)));
  const card = h(
    'section',
    { class: 'approval plan-card', 'data-question-id': a.request_id, role: 'alertdialog', 'aria-label': `${rt(ui)} has a plan ready`, tabindex: -1 },
    h('div', { class: 'approval-title' }, icon('note'), h('strong', null, 'Plan ready for review'),
      h('span', { class: 'muted small' }, 'Approve to start implementing')),
    h(
      'div',
      { class: 'approval-body' },
      plan ? h('div', { class: 'plan' }, renderMarkdown(plan, openLink)) : jsonBlock(a.input),
      ui.approvals.length > 1 ? h('div', { class: 'muted small' }, `${ui.approvals.length - 1} more waiting`) : null,
    ),
    keep ? h('div', { class: 'plan-revise' }, feedback, revise) : null,
    h('div', { class: 'button-row' }, ...buttons),
  );
  area.appendChild(card);
  if (!dialogEl.open) card.focus();
}

function renderApproval(ui: SessionUI): void {
  const area = document.getElementById('approval-area');
  if (!area || ui.snap.session_id !== current) return;
  const a = ui.approvals[0];
  if (a && area.firstElementChild?.getAttribute('data-question-id') === a.request_id) return;
  clear(area);
  updateEmpty(ui);
  if (!a) return;
  const isQuestion = a.tool === 'AskUserQuestion' || a.tool === 'request_user_input';
  const questions = isQuestion ? answerableQuestions(a) : null;
  if (questions) {
    renderQuestions(ui, a, questions, area);
    return;
  }
  if (a.tool === 'ExitPlanMode') {
    renderPlanApproval(ui, a, area);
    return;
  }
  const answer = async (o: ApprovalOption) => {
    const params: Record<string, unknown> = { session_id: ui.snap.session_id, request_id: a.request_id, decision: o.decision };
    if (o.mode) params.mode = o.mode;
    const r = await call('approval/answer', params);
    if (!r.ok) notice(ui, 'error', `Approval: ${errorText(r.error)}`);
  };
  // A question Licode can't show can only be skipped.
  const options = isQuestion ? a.options.filter((o) => o.decision === 'deny') : a.options;
  const buttons = options.map((o) =>
    h(
      'button',
      {
        class: o.decision === 'deny' ? '' : 'primary',
        'data-key': o.key,
        tooltip: `Shortcut: ${o.key}`,
        onclick: () => void answer(o),
      },
      h('kbd', null, o.key),
      ' ',
      o.label,
    ),
  );
  const card = h(
    'section',
    { class: 'approval', role: 'alertdialog', 'aria-label': `${rt(ui)} asks to use ${a.tool}`, tabindex: -1 },
    h('div', { class: 'approval-title' }, icon('shield'), h('span', null, `${rt(ui)} asks to use `, h('strong', null, visibleText(a.tool)))),
    h(
      'div',
      { class: 'approval-body' },
      a.description ? h('div', { class: 'muted' }, visibleText(a.description)) : null,
      ...approvalDetails(ui, a),
      a.decision_reason ? h('div', { class: 'muted small' }, visibleText(`Reason: ${a.decision_reason}`)) : null,
      ...a.other_suggestions.map((sug) => h('div', { class: 'muted small' }, visibleText(`Not offered (Licode does not change Claude’s settings): ${sug}`))),
      ui.approvals.length > 1 ? h('div', { class: 'muted small' }, `${ui.approvals.length - 1} more waiting`) : null,
    ),
    h('div', { class: 'button-row' }, ...buttons),
  );
  area.appendChild(card);
  if (!dialogEl.open) card.focus();
}

// y / n / a answer the open approval, unless typing in a field.
document.addEventListener('keydown', (e) => {
  if (e.ctrlKey || e.altKey || e.metaKey || dialogEl.open) return;
  const target = e.target as HTMLElement | null;
  if (target && (target.tagName === 'TEXTAREA' || target.tagName === 'INPUT' || target.tagName === 'SELECT')) return;
  const btn = document.querySelector<HTMLButtonElement>(`#approval-area button[data-key="${CSS.escape(e.key.toLowerCase())}"]`);
  if (btn) {
    e.preventDefault();
    btn.click();
  }
});

// ------------------------------------------------------------------ diff

async function openDiff(ui: SessionUI, view: 'session' | 'working_tree', focusPath?: string): Promise<void> {
  let active = view;
  await showDialog<void>(
    'Changes',
    (_body) => {
      const tabs = h('div', { class: 'tabs', role: 'tablist' });
      const content = h('div', { class: 'diff-content', role: 'tabpanel' });
      const load = async () => {
        clear(tabs);
        for (const [key, label] of [['session', 'Session'], ['working_tree', 'Working tree']] as const) {
          const unavailable = key === 'working_tree' && !ui.snap.working_tree_available;
          tabs.appendChild(
            h(
              'button',
              {
                role: 'tab',
                class: key === active ? 'active' : '',
                'aria-selected': String(key === active),
                disabled: unavailable,
                tooltip: unavailable ? ui.snap.working_tree_unavailable_reason : key === 'session' ? 'Net changes since this session started, by anyone' : 'All current Git changes: staged, unstaged and untracked',
                onclick: () => {
                  active = key;
                  void load();
                },
              },
              label,
            ),
          );
        }
        tabs.appendChild(h('button', { class: 'refresh', onclick: () => void load() }, 'Refresh'));
        clear(content);
        content.appendChild(h('p', { class: 'muted' }, 'Comparing…'));
        const r = await call<DiffView>('diff/get', { session_id: ui.snap.session_id, view: active });
        clear(content);
        if (!r.ok) {
          content.appendChild(h('p', { class: 'notice error' }, errorText(r.error)));
          return;
        }
        renderDiffView(content, r.result);
        // From Outputs: that file's diff, open and in view.
        if (focusPath && active === 'session') {
          for (const d of content.querySelectorAll<HTMLDetailsElement>('details.diff-file')) {
            if (d.dataset.path === focusPath) {
              d.open = true;
              requestAnimationFrame(() => d.scrollIntoView({ block: 'start' }));
            }
          }
        }
      };
      void load();
      return [tabs, content];
    },
    undefined,
    true,
  );
}

function renderDiffView(box: HTMLElement, v: DiffView): void {
  if (!v.available) {
    box.appendChild(h('p', { class: 'muted' }, visibleText(v.unavailable_reason || `${v.name} is unavailable.`)));
    return;
  }
  const totals = v.added !== null && v.removed !== null ? h('span', null, h('span', { class: 'plus' }, `+${v.added}`), ' ', h('span', { class: 'minus' }, `−${v.removed}`)) : h('span', { class: 'muted' }, 'line counts incomplete');
  box.appendChild(h('div', { class: 'diff-summary' }, `${plural(v.files.length, 'changed file')} · `, totals, v.incomplete ? h('span', { class: 'badge warn' }, 'incomplete') : null));
  for (const n of v.notes) box.appendChild(h('p', { class: 'muted small' }, visibleText(n)));
  if (!v.files.length) {
    box.appendChild(h('p', { class: 'muted' }, v.name === 'Session' ? 'No changes since the session started.' : 'No changes in the working tree.'));
    return;
  }
  const expandAll = h('button', { class: 'small' }, 'Expand all');
  expandAll.addEventListener('click', () => {
    const all = box.querySelectorAll('details.diff-file');
    const open = expandAll.textContent === 'Expand all';
    all.forEach((d) => ((d as HTMLDetailsElement).open = open));
    expandAll.textContent = open ? 'Collapse all' : 'Expand all';
  });
  box.appendChild(h('div', { class: 'button-row left' }, expandAll));
  let lastSection = '';
  for (const f of v.files) {
    if (f.section !== 'session' && f.section !== lastSection) {
      box.appendChild(h('h3', { class: 'diff-section' }, f.section[0]!.toUpperCase() + f.section.slice(1)));
      lastSection = f.section;
    }
    box.appendChild(renderDiffFile(f));
  }
}

function renderDiffFile(f: DiffFile): HTMLElement {
  const counts = f.complete ? h('span', { class: 'counts' }, h('span', { class: 'plus' }, `+${f.added}`), ' ', h('span', { class: 'minus' }, `−${f.removed}`)) : h('span', { class: 'counts muted' }, f.binary ? 'binary' : '—');
  const body = h('div', { class: 'diff-body' });
  if (f.note) body.appendChild(h('p', { class: 'muted small' }, visibleText(f.note)));
  for (const hunk of f.hunks) {
    const pre = h('pre', { class: 'hunk' });
    pre.appendChild(h('div', { class: 'hunk-head' }, `@@ -${hunk.old_start},${hunk.old_count} +${hunk.new_start},${hunk.new_count} @@`));
    for (const [kind, text] of hunk.lines) {
      pre.appendChild(h('div', { class: kind === '+' ? 'add' : kind === '-' ? 'del' : 'ctx' }, visibleText(`${kind} ${text}`)));
    }
    body.appendChild(pre);
  }
  if (f.old_missing_newline || f.new_missing_newline) body.appendChild(h('p', { class: 'muted small' }, 'No newline at end of file'));
  return h('details', { class: 'diff-file', 'data-path': f.path }, h('summary', null, h('span', { class: `status ${f.status.replace(/\s/g, '-')}` }, f.status), ' ', h('code', null, visibleText(f.path)), ' ', counts), body);
}

// ------------------------------------------------------------------ usage

type UsageLimit = UsageReport['limits'][number];
interface ProviderUsage {
  report?: UsageReport;
  models: ModelInfo[];
  loading: boolean;
  error?: string;
  checkedAt: number;
}
const providerUsage: Record<RuntimeName, ProviderUsage> = {
  claude: { models: [], loading: false, checkedAt: 0 },
  codex: { models: [], loading: false, checkedAt: 0 },
  gemini: { models: [], loading: false, checkedAt: 0 },
  local: { models: [], loading: false, checkedAt: 0 },
};
const usageRefreshMs = 120_000;

async function refreshUsage(runtime: RuntimeName, force = false): Promise<void> {
  const state = providerUsage[runtime];
  if (serverDown || state.loading || (!force && Date.now() - state.checkedAt < usageRefreshMs)) return;
  state.loading = true;
  state.error = undefined;
  updateUsageViews();
  const r = await call<{ report: UsageReport; models: ModelInfo[] }>('runtime/requestUsage', { runtime });
  state.loading = false;
  state.checkedAt = Date.now();
  if (r.ok) {
    state.report = r.result.report;
    state.models = r.result.models;
    if (runtime === 'claude' && r.result.models.length) {
      claudeModels = r.result.models;
      if (!current) renderWelcome();
    }
  } else {
    state.error = errorText(r.error);
  }
  updateUsageViews();
}

function activeUsage(): { runtime: RuntimeName; model: string; label: string; state: ProviderUsage; limits: UsageLimit[] } {
  const ui = current ? sessions.get(current) : undefined;
  const runtime = ui?.snap.runtime.name ?? preferred.runtime;
  const model = ui?.snap.model ?? preferred.model;
  const state = providerUsage[runtime];
  const info = model ? state.models.find((m) => m.value === model || m.resolved_model === model) : state.models.find((m) => m.is_default);
  const label = ui ? modelLabel(ui.snap) : info?.display_name || model || runtimeTitle(runtime);
  const all = state.report?.limits ?? [];
  const modelId = (info?.resolved_model || model).toLowerCase();
  let limits: UsageLimit[];
  if (runtime === 'codex') {
    const dedicated = all.filter((l) => !!modelId && [l.model, l.bucket_id].some((id) => id?.toLowerCase() === modelId));
    limits = dedicated.length ? dedicated : all.filter((l) => !l.bucket_id || l.bucket_id === 'codex');
  } else if (runtime === 'gemini') {
    const matched = all.filter((l) => !!modelId && [l.model, l.bucket_id].some((id) => id?.toLowerCase() === modelId));
    limits = matched.length ? matched : all;
  } else {
    limits = all.filter((l) => ['session', 'five_hour', 'weekly_all', 'seven_day'].includes(l.kind) ||
      ['opus', 'sonnet', 'haiku'].some((family) => modelId.includes(family) && (l.kind === `weekly_${family}` || l.scope.toLowerCase() === family)));
  }
  return { runtime, model, label, state, limits };
}

function remaining(l: UsageLimit): number {
  const pct = 100 - Math.max(0, Math.min(100, l.used_percent));
  return l.precise ? Number(pct.toFixed(1)) : Math.round(pct);
}

function limitLabel(l: UsageLimit): string {
  if (l.kind === 'rpm') return 'Requests / min';
  if (l.kind === 'tpm') return 'Tokens / min';
  if (l.kind === 'rpd') return 'Daily requests';
  const minutes = l.window_minutes;
  if (minutes === 10080 || l.kind === 'weekly_all' || l.kind === 'seven_day') return 'Weekly limit';
  if (minutes === 300 || l.kind === 'session' || l.kind === 'five_hour') return '5-hour limit';
  if (minutes) return minutes % 1440 === 0 ? `${minutes / 1440}-day limit` : minutes % 60 === 0 ? `${minutes / 60}-hour limit` : `${minutes}-minute limit`;
  if (l.kind.startsWith('weekly_')) return `Weekly limit · ${l.kind.slice(7).replace(/_/g, ' ')}`;
  return l.kind.replace(/_/g, ' ');
}

function resetLabel(value: string): string {
  const time = Date.parse(value);
  if (!Number.isFinite(time)) return 'Reset time unavailable';
  const mins = Math.ceil((time - Date.now()) / 60_000);
  if (mins <= 0) return 'Reset due — awaiting update';
  const days = Math.floor(mins / 1440);
  const hours = Math.floor(mins % 1440 / 60);
  return `Resets in ${[days && `${days}d`, hours && `${hours}h`, mins % 60 && `${mins % 60}m`].filter(Boolean).join(' ')}`;
}

function usageSource(u: UsageReport): string {
  const plan = u.subscription_type.replace(/_/g, ' ');
  return plan ? `Usage source: ${plan.charAt(0).toUpperCase()}${plan.slice(1)} plan` : 'Account usage';
}

function usageStatus(state: ProviderUsage): string {
  if (state.loading) return 'Checking usage…';
  if (state.error) return state.error;
  return state.report?.rate_limits_unavailable_reason || 'No usage limits reported.';
}

function usageRow(l: UsageLimit, meter = false): HTMLElement {
  const row = h('div', { class: 'usage-limit-row', tabindex: 0, tooltip: resetLabel(l.resets_at), 'aria-label': `${limitLabel(l)}, ${remaining(l)}% left, ${resetLabel(l.resets_at)}` },
    h('span', null, limitLabel(l)), h('span', null, `${remaining(l)}% left`));
  row.addEventListener('pointerover', () => { row.dataset.tooltip = resetLabel(l.resets_at); });
  row.addEventListener('focusin', () => { row.dataset.tooltip = resetLabel(l.resets_at); });
  if (!meter) return row;
  const fill = h('div', { class: 'meter-fill' });
  fill.style.width = `${remaining(l)}%`;
  return h('div', { class: `limit ${l.severity}` }, row,
    h('div', { class: 'meter', role: 'meter', 'aria-label': limitLabel(l), 'aria-valuenow': String(remaining(l)), 'aria-valuemin': '0', 'aria-valuemax': '100' }, fill),
    l.resets_at ? h('small', { class: 'muted usage-reset-date' }, `Resets ${new Date(l.resets_at).toLocaleString()}`) : null);
}

function creditsRow(u: UsageReport): HTMLElement | null {
  if (u.credits) return h('div', { class: 'usage-limit-row' }, h('span', null, 'Credits'), h('span', null, u.credits.unlimited ? 'Unlimited' : u.credits.balance ? `${u.credits.balance} credits` : u.credits.has_credits ? 'Available' : '0 credits'));
  if (!u.extra_usage) return null;
  const extra = u.extra_usage;
  const amount = (n: number) => `${n.toFixed(2)}${extra.currency ? ` ${extra.currency}` : ''}`;
  const detail = !extra.enabled ? 'Disabled' : extra.used_amount !== null ? `${amount(extra.used_amount)}${extra.limit_amount !== null ? ` / ${amount(extra.limit_amount)}` : ''}` : 'Enabled';
  return h('div', { class: 'usage-limit-row' }, h('span', null, 'Extra usage'), h('span', null, detail));
}

function renderUsageSettings(box: HTMLElement): void {
  const expandedModels = new Set(Array.from(box.querySelectorAll<HTMLDetailsElement>('.usage-models[open]'), (el) => el.dataset.group));
  clear(box);
  for (const runtime of ['claude', 'codex', 'gemini'] as const) {
    const state = providerUsage[runtime];
    const u = state.report;
    const card = h('section', { class: 'usage-provider' },
      h('div', { class: 'usage-provider-heading' }, h('h3', null, runtimeTitle(runtime)),
        h('button', { class: 'small', disabled: state.loading, onclick: () => void refreshUsage(runtime, true) }, state.loading ? 'Checking…' : 'Refresh')));
    if (!u || state.error || !u.rate_limits_available) card.appendChild(h('p', { class: 'muted small' }, visibleText(usageStatus(state))));
    if (u) {
      card.appendChild(h('p', { class: 'muted small' }, usageSource(u)));
      const groups = new Map<string, UsageLimit[]>();
      for (const l of u.limits) {
        const key = l.bucket_id || 'shared';
        const group = groups.get(key) ?? [];
        group.push(l);
        groups.set(key, group);
      }
      for (const [key, limits] of groups) {
        const first = limits[0]!;
        const name = key === 'shared' || key === 'codex' ? 'Shared limits' :
          state.models.find((m) => m.value === first.model || m.resolved_model === first.model)?.display_name || first.bucket_name || first.model || key;
        card.appendChild(h('h4', null, visibleText(name)));
        if (key === 'shared' || key === 'codex') {
          const sharedModels = state.models.filter((m) => !u.limits.some((l) => l.model && (l.model === m.value || l.model === m.resolved_model)));
          if (sharedModels.length) {
            const group = `${runtime}:${key}`;
            const models = h('details', { class: 'usage-models muted small', 'data-group': group },
              h('summary', null, `Shared by ${plural(sharedModels.length, 'model')}`),
              h('ul', null, ...sharedModels.map((m) => h('li', null, visibleText(m.display_name || m.value)))));
            models.open = expandedModels.has(group);
            card.appendChild(models);
          }
        }
        for (const l of limits) card.appendChild(usageRow(l, true));
      }
      append(card, creditsRow(u));
    }
    const ui = current ? sessions.get(current) : undefined;
    if (ui?.snap.runtime.name === runtime && ui.usage?.session_cost_usd != null) {
      card.appendChild(h('p', { class: 'muted small' }, `This session: $${ui.usage.session_cost_usd.toFixed(4)} (estimated by ${runtimeTitle(runtime)})`));
    }
    box.appendChild(card);
  }
}

function placeUsageOverlay(el: HTMLElement): void {
  const anchor = $('#usage-indicator').getBoundingClientRect();
  el.style.left = `${Math.max(6, Math.min(anchor.left, window.innerWidth - el.offsetWidth - 6))}px`;
  el.style.bottom = `${window.innerHeight - anchor.top + 6}px`;
}

function renderUsageIndicator(): void {
  const active = activeUsage();
  const button = $('#usage-indicator');
  const popup = $('#usage-popup');
  const peak = (ls: UsageLimit[]) => ls.length ? Math.max(0, Math.min(100, Math.max(...ls.map((l) => l.used_percent)))) : null;
  const isWeekly = (l: UsageLimit) => l.window_minutes === 10080 || l.kind === 'seven_day' || l.kind.startsWith('weekly_');
  const session = peak(active.limits.filter((l) => !isWeekly(l)));
  const weekly = peak(active.limits.filter(isWeekly));
  const ring = (cls: string, used: number | null) => {
    const el = h('span', { class: `usage-ring ${cls}` });
    el.style.setProperty('--used', `${used ?? 0}%`);
    el.classList.toggle('critical', used !== null && used >= 90);
    el.classList.toggle('warning', used !== null && used >= 75 && used < 90);
    return el;
  };
  clear(button);
  button.appendChild(h('span', { class: 'usage-rings', 'aria-hidden': 'true' },
    ring('outer', session), weekly !== null ? ring('inner', weekly) : null));
  const pct = (n: number) => `${Number(n.toFixed(1))}%`;
  const parts = [session !== null ? `5-hour ${pct(session)} used` : '', weekly !== null ? `weekly ${pct(weekly)} used` : ''].filter(Boolean);
  button.setAttribute('aria-label', `${active.label} usage${parts.length ? `, ${parts.join(', ')}` : ''}`);
  const hints = active.limits.length ? active.limits.map((l) => `${limitLabel(l)} · ${remaining(l)}% remaining`) : [visibleText(usageStatus(active.state))];
  if (active.limits.length && active.state.error) hints.push('Refresh failed · last reported usage');
  button.dataset.tooltip = popup.hidden ? hints.join('\n') : '';
  if (popup.hidden) return;
  clear(popup);
  const u = active.state.report;
  append(popup, h('div', { class: 'usage-popup-heading' }, h('strong', null, visibleText(active.label)), u ? h('span', { class: 'muted small' }, usageSource(u)) : null),
    h('div', { class: 'usage-popup-limits' }, ...active.limits.map((l) => usageRow(l)),
      !active.limits.length || active.state.error ? h('p', { class: 'muted small' }, visibleText(usageStatus(active.state))) : null,
      u ? creditsRow(u) : null),
    h('button', { class: 'usage-manage', onclick: () => { closeUsagePopup(); void openSettings('usage'); } }, 'Manage usage', icon('chevron-right')));
  placeUsageOverlay(popup);
}

function updateUsageViews(): void {
  renderUsageIndicator();
  const settings = document.getElementById('usage-settings');
  if (settings) renderUsageSettings(settings);
}

function closeUsagePopup(): void {
  const popup = $('#usage-popup');
  if (popup.hidden) return;
  popup.hidden = true;
  $('#usage-indicator').setAttribute('aria-expanded', 'false');
  renderUsageIndicator();
}

function initUsageIndicator(): void {
  const button = $('#usage-indicator');
  const popup = $('#usage-popup');
  const refresh = () => { if (popup.hidden) void refreshUsage(activeUsage().runtime); };
  button.addEventListener('mouseenter', refresh);
  button.addEventListener('focus', refresh);
  button.addEventListener('click', () => {
    hideTooltip();
    if (!popup.hidden) { closeUsagePopup(); return; }
    popup.hidden = false;
    button.setAttribute('aria-expanded', 'true');
    renderUsageIndicator();
    void refreshUsage(activeUsage().runtime);
  });
  document.addEventListener('pointerdown', (e) => {
    if (!popup.contains(e.target as Node) && !button.contains(e.target as Node)) closeUsagePopup();
  });
  document.addEventListener('keydown', (e) => {
    if (e.key === 'Escape' && !popup.hidden) { closeUsagePopup(); button.focus(); }
  });
  window.addEventListener('resize', () => { if (!popup.hidden) placeUsageOverlay(popup); });
  window.addEventListener('blur', closeUsagePopup);
  renderUsageIndicator();
  setInterval(() => { if (!document.hidden) void refreshUsage(activeUsage().runtime); }, usageRefreshMs);
}

// ------------------------------------------------------------------ developer view

function openDebug(ui: SessionUI): void {
  void showDialog<void>(
    'Events (Developer mode, in memory)',
    (_body) => {
      const filter = h('input', { type: 'search', 'aria-label': 'Filter by type' }) as HTMLInputElement;
      filter.placeholder = 'Filter by type, e.g. raw';
      const list = h('div', { class: 'event-list' });
      const row = (e: SessionEvent) =>
        h('details', { class: `event ${e.type === 'raw' ? 'raw' : ''}`, 'data-type': e.type }, h('summary', null, `#${e.seq} ${e.type}`), jsonBlock(e));
      const apply = () => {
        const q = filter.value.trim();
        list.querySelectorAll<HTMLElement>('.event').forEach((el) => (el.hidden = q !== '' && !String(el.dataset.type).includes(q)));
      };
      for (const e of ui.events) list.appendChild(row(e));
      filter.addEventListener('input', apply);
      debugListener = (e) => {
        list.appendChild(row(e));
        apply();
      };
      void call('session/events', { session_id: ui.snap.session_id }).then((r) => {
        // Earlier raw events, kept by the server, appear once Developer mode is on.
        if (!r.ok) return;
        const seen = new Set(ui.events.map((e) => `${e.seq}`));
        for (const e of r.result.events as SessionEvent[]) if (!seen.has(`${e.seq}`)) list.appendChild(row(e));
        apply();
      });
      return [h('p', { class: 'muted small' }, 'Sanitized by Licode before display. Nothing here is written to disk.'), filter, list];
    },
    undefined,
    true,
  ).then(() => {
    debugListener = null;
  });
}

// ------------------------------------------------------------------ settings

async function viewArchivedSession(saved: SavedSession, row: HTMLElement): Promise<void> {
  const r = await call<{ events: SessionEvent[]; truncated: boolean }>('saved/read', { id: saved.id });
  if (!dialogEl.open || !row.isConnected) return;
  if (!r.ok) {
    await showSessionChangeError('Could not read the session', r.error, true);
    return;
  }
  const entries = h('div', { class: 'imported-transcript', 'aria-label': 'Transcript', tabindex: 0 });
  for (const e of r.result.events) {
    const user = e.type === 'turn_started';
    if (!user && e.type !== 'text') continue;
    const text = typeof e.text === 'string' ? e.text : '';
    const attachments = user && Array.isArray(e.attachments) ? e.attachments as AttachmentSummary[] : [];
    if (!text && !attachments.length) continue;
    entries.appendChild(h('div', { class: `msg ${user ? 'user' : 'assistant'}` },
      h('div', { class: 'msg-head' }, user ? 'You' : runtimeTitle(saved.runtime)),
      text ? h('div', { class: 'msg-body' }, visibleText(text)) : null,
      attachments.length ? sentChips(attachments) : null,
    ));
  }
  await showDialog<void>(
    visibleText(saved.title || folderName(saved.directory)),
    () => [
      h('p', { class: 'muted small' }, visibleText(saved.directory)),
      r.result.truncated ? h('p', { class: 'notice warn' }, 'Only the most recent messages are available.') : null,
      entries.childElementCount ? entries : h('p', { class: 'muted' }, 'No messages saved.'),
    ],
    undefined, true, true,
  );
}

function archivedSessionsPanel(): { content: HTMLElement; refresh: () => Promise<void> } {
  const content = h('div', { 'aria-busy': 'false' });
  const status = h('p', { class: 'muted', role: 'status' });
  const list = h('div', { role: 'list' });
  let sessions: SavedSession[] = [];
  let latest = 0;
  let actionPending = false;
  const run = (action: () => Promise<void>) => async () => {
    if (actionPending) return;
    actionPending = true;
    try {
      await action();
    } finally {
      actionPending = false;
    }
  };
  const deleteAll = h('button', { class: 'small danger', hidden: true, onclick: run(async () => {
    const targets = sessions.slice();
    if (!targets.length) return;
    const ok = await showDialog<boolean>(
      'Delete all archived sessions?',
      (_b, close) => [
        h('p', null, `This deletes ${targets.length === 1 ? 'the archived session' : `all ${targets.length} archived sessions`} from Licode and also deletes each runtime’s own transcript.`),
        buttonRow(h('button', { onclick: () => close(false) }, 'Cancel'), h('button', { class: 'danger', onclick: () => close(true) }, 'Delete all')),
      ],
      false, false, true,
    );
    if (!ok) return;
    const errors: string[] = [];
    for (const saved of targets) {
      const r = await call<{ deleted: boolean; closed?: string[]; runtime_copy_removed?: boolean; error?: string }>('saved/delete', { id: saved.id });
      const title = visibleText(saved.title || folderName(saved.directory));
      if (!r.ok) {
        errors.push(`${title}: ${errorText(r.error)}`);
        continue;
      }
      for (const id of r.result.closed ?? []) forgetClosedSession(id);
      if (r.result.runtime_copy_removed === false && r.result.error) errors.push(`${title}: ${r.result.error}`);
    }
    await refreshSaved();
    renderMain();
    await refresh();
    if (errors.length && dialogEl.open && content.isConnected) {
      await showDialog<void>(
        'Some sessions were not fully deleted',
        (_b, close) => [
          ...errors.map((e) => h('p', { class: 'notice error' }, visibleText(e))),
          buttonRow(h('button', { class: 'primary', onclick: () => close() }, 'OK')),
        ],
        undefined, false, true,
      );
    }
  }) }, 'Delete all…');
  content.append(h('div', { class: 'row archive-toolbar' }, status, deleteAll), list);

  const refresh = async () => {
    const request = ++latest;
    content.setAttribute('aria-busy', 'true');
    status.textContent = 'Loading archived sessions…';
    const r = await call<{ sessions: SavedSession[] }>('saved/list', { archived: true });
    if (request !== latest) return;
    clear(list);
    content.setAttribute('aria-busy', 'false');
    if (!r.ok) {
      sessions = [];
      deleteAll.hidden = true;
      status.textContent = visibleText(errorText(r.error));
      return;
    }
    sessions = r.result.sessions;
    deleteAll.hidden = !sessions.length;
    status.textContent = sessions.length ? '' : 'No archived sessions.';
    for (const saved of sessions) {
      const title = visibleText(saved.title || folderName(saved.directory));
      const row: HTMLDivElement = h('div', { class: 'row archive-row', role: 'listitem' },
        h('div', { class: 'archive-info' },
          h('button', { class: 'archive-title', onclick: run(() => viewArchivedSession(saved, row)) }, title),
          h('div', { class: 'muted small' }, visibleText(saved.directory)),
        ),
        h('button', { class: 'small', 'aria-label': `Restore ${title}`, onclick: run(async () => {
          const restored = await call('saved/restore', { id: saved.id });
          if (restored.ok) await refresh();
          else if (dialogEl.open && content.isConnected) await showSessionChangeError('Could not restore the session', restored.error, true);
        }) }, 'Restore'),
        h('button', { class: 'small danger', 'aria-label': `Delete ${title}`, onclick: run(async () => {
          if (await deleteSaved(saved, true)) await refresh();
        }) }, 'Delete…'),
      );
      list.appendChild(row);
    }
  };
  return { content, refresh };
}

async function openSettings(initialTab = 'general'): Promise<void> {
  const cfg = await call<UserConfig>('config/read');
  if (!cfg.ok) {
    await showDialog<void>('Settings', () => [h('p', { class: 'notice error' }, errorText(cfg.error))], undefined);
    return;
  }
  const c = cfg.result;
  await showDialog<void>(
    'Settings',
    (_body, close) => {
      const profileName = h('input', { type: 'text', id: 'profile-name', value: c.user_name ?? '' }) as HTMLInputElement;
      profileName.maxLength = 64;
      profileName.placeholder = 'Your name';
      const path = h('input', { type: 'text', id: 'claude-path', value: c.claude_path }) as HTMLInputElement;
      path.placeholder = 'Search PATH and the usual folders';
      const status = h('div', { class: 'runtime-status', 'aria-live': 'polite' });
      const bypass = h('input', { type: 'checkbox', id: 'allow-bypass' }) as HTMLInputElement;
      bypass.checked = c.allow_bypass_permissions;
      const mib = (n: number) => Math.max(1, Math.round(n / (1024 * 1024)));
      const maxFile = h('input', { type: 'number', id: 'diff-file', value: String(mib(c.diff_max_file_bytes)) }) as HTMLInputElement;
      const maxTotal = h('input', { type: 'number', id: 'diff-total', value: String(mib(c.diff_max_total_bytes)) }) as HTMLInputElement;
      maxFile.min = maxTotal.min = '1';
      const message = h('div', { 'aria-live': 'polite' });
      const promptMode = h('select', { id: 'system-prompt-mode', 'aria-label': 'System prompt scope' },
        h('option', { value: 'shared' }, 'Shared across all models'),
        h('option', { value: 'provider' }, 'Separate by provider'));
      promptMode.value = c.share_system_prompt ? 'shared' : 'provider';
      const sharedPrompt = h('textarea', { id: 'shared-system-prompt', class: 'system-prompt', value: c.shared_system_prompt });
      const claudePrompt = h('textarea', { id: 'claude-system-prompt', class: 'system-prompt', value: c.claude_system_prompt });
      const codexPrompt = h('textarea', { id: 'codex-system-prompt', class: 'system-prompt', value: c.codex_system_prompt });
      const geminiPrompt = h('textarea', { id: 'gemini-system-prompt', class: 'system-prompt', value: c.gemini_system_prompt ?? '' });
      const localPrompt = h('textarea', { id: 'local-system-prompt', class: 'system-prompt', value: c.local_system_prompt ?? '' });
      for (const prompt of [sharedPrompt, claudePrompt, codexPrompt, geminiPrompt, localPrompt]) {
        prompt.rows = 6;
        prompt.maxLength = 32768;
      }
      const sharedFields = h('div', null,
        h('label', { for: sharedPrompt.id }, 'Shared system prompt'), sharedPrompt);
      const providerFields = h('div', null,
        h('label', { for: claudePrompt.id }, 'Claude Code'), claudePrompt,
        h('label', { for: codexPrompt.id }, 'Codex'), codexPrompt,
        h('label', { for: geminiPrompt.id }, 'Gemini'), geminiPrompt,
        h('label', { for: localPrompt.id }, 'Local Models'), localPrompt);
      const showPromptMode = () => {
        sharedFields.hidden = promptMode.value !== 'shared';
        providerFields.hidden = !sharedFields.hidden;
      };
      promptMode.addEventListener('change', showPromptMode);
      showPromptMode();
      const sessionNaming = h('input', { type: 'checkbox', id: 'session-naming' }) as HTMLInputElement;
      sessionNaming.checked = c.session_naming ?? true;
      const namingPrompt = h('textarea', { id: 'session-naming-prompt', class: 'system-prompt', value: c.session_naming_prompt ?? '' }) as HTMLTextAreaElement;
      namingPrompt.rows = 4;
      namingPrompt.maxLength = 4096;
      namingPrompt.placeholder = 'e.g. Start with the repository name. Use English.';
      const showNaming = () => (namingPrompt.disabled = !sessionNaming.checked);
      sessionNaming.addEventListener('change', showNaming);
      showNaming();

      // --- Models tab: Local Models & Google Gemini ---
      const localBackend = h('select', { id: 'local-backend', 'aria-label': 'Local backend' },
        h('option', { value: 'ollama' }, 'Ollama (direct)'),
        h('option', { value: 'open-webui' }, 'Open WebUI')) as HTMLSelectElement;
      localBackend.value = c.local_backend === 'open-webui' ? 'open-webui' : 'ollama';

      const ollamaUrl = h('input', { type: 'text', id: 'ollama-url', value: c.ollama_url ?? '' }) as HTMLInputElement;
      ollamaUrl.placeholder = 'http://127.0.0.1:11434';

      const openWebUiUrl = h('input', { type: 'text', id: 'open-webui-url', value: c.open_webui_url ?? '' }) as HTMLInputElement;
      openWebUiUrl.placeholder = 'http://127.0.0.1:3000';

      let clearOpenWebUiKey = false;
      const openWebUiKey = h('input', { type: 'password', id: 'open-webui-api-key' }) as HTMLInputElement;
      openWebUiKey.autocomplete = 'off';
      openWebUiKey.placeholder = c.open_webui_api_key_set ? 'Saved' : 'Optional API key';
      const clearOpenWebUiKeyBtn = h('button', {
        type: 'button',
        class: 'small',
        disabled: !c.open_webui_api_key_set,
        onclick: () => {
          openWebUiKey.value = '';
          clearOpenWebUiKey = true;
          openWebUiKey.placeholder = 'Cleared (save to apply)';
          clearOpenWebUiKeyBtn.disabled = true;
        },
      }, 'Clear') as HTMLButtonElement;
      openWebUiKey.addEventListener('input', () => {
        if (openWebUiKey.value) {
          clearOpenWebUiKey = false;
          clearOpenWebUiKeyBtn.disabled = false;
        }
      });

      const ollamaFields = h('div', { class: 'model-field-group' },
        h('label', { for: 'ollama-url' }, 'Ollama URL'),
        h('div', { class: 'row' }, ollamaUrl));
      const openWebUiFields = h('div', { class: 'model-field-group' },
        h('label', { for: 'open-webui-url' }, 'Open WebUI URL'),
        h('div', { class: 'row' }, openWebUiUrl),
        h('label', { for: 'open-webui-api-key' }, 'Open WebUI API key (optional)'),
        h('div', { class: 'row' }, openWebUiKey, clearOpenWebUiKeyBtn));
      const syncLocalBackendFields = () => {
        ollamaFields.hidden = localBackend.value !== 'ollama';
        openWebUiFields.hidden = localBackend.value !== 'open-webui';
      };
      localBackend.addEventListener('change', syncLocalBackendFields);
      syncLocalBackendFields();

      const openTerminalStatus = h('div', { class: 'muted small' }, 'Checking Open Terminal…');
      const openTerminalPath = h('input', { type: 'text', id: 'open-terminal-path', value: c.open_terminal_path ?? '' }) as HTMLInputElement;
      openTerminalPath.placeholder = 'Auto-detect open-terminal on PATH';
      const openTerminalUrl = h('input', { type: 'text', id: 'open-terminal-url', value: c.open_terminal_url ?? '' }) as HTMLInputElement;
      openTerminalUrl.placeholder = 'Optional remote URL (e.g. http://127.0.0.1:8000)';
      let clearOpenTerminalKey = false;
      const openTerminalKey = h('input', { type: 'password', id: 'open-terminal-api-key' }) as HTMLInputElement;
      openTerminalKey.autocomplete = 'off';
      openTerminalKey.placeholder = c.open_terminal_api_key_set ? 'Saved' : 'Optional API key';
      const clearOpenTerminalKeyBtn = h('button', {
        type: 'button',
        class: 'small',
        disabled: !c.open_terminal_api_key_set,
        onclick: () => {
          openTerminalKey.value = '';
          clearOpenTerminalKey = true;
          openTerminalKey.placeholder = 'Cleared (save to apply)';
          clearOpenTerminalKeyBtn.disabled = true;
        },
      }, 'Clear') as HTMLButtonElement;
      openTerminalKey.addEventListener('input', () => {
        if (openTerminalKey.value) {
          clearOpenTerminalKey = false;
          clearOpenTerminalKeyBtn.disabled = false;
        }
      });

      const localStatus = h('div', { class: 'runtime-status', 'aria-live': 'polite' });
      const installedBox = h('div', { class: 'local-models-list' });

      // Advanced params: "*" applies to every local model, a model's own entry wins.
      const modelParams: Record<string, LocalModelParams> = {};
      for (const [k, v] of Object.entries(c.local_model_params ?? {})) modelParams[k] = cleanedParams(v);
      const paramsStatus = h('p', { class: 'muted small', 'aria-live': 'polite' });
      let paramsSaveTimer: ReturnType<typeof setTimeout> | undefined;
      let openParamsModel: string | null = null;
      const saveModelParams = () => {
        clearTimeout(paramsSaveTimer);
        paramsSaveTimer = setTimeout(async () => {
          const payload: Record<string, LocalModelParams> = {};
          for (const [k, v] of Object.entries(modelParams)) if (countModified(v)) payload[k] = v;
          const r = await call<UserConfig>('config/write', { local_model_params: payload });
          paramsStatus.textContent = r.ok ? 'Saved. Applies to new local sessions.' : errorText(r.error);
        }, 400);
      };
      const paramsEditorFor = (model: string) => modelParamsEditor(modelParams[model] ?? {}, localBackend.value, (p) => {
        modelParams[model] = p;
        saveModelParams();
      });
      const defaultParamsBox = h('details', { class: 'open-terminal-details' },
        h('summary', null, 'Advanced params for all local models'),
        h('p', { class: 'muted small' }, 'Sent with every local model request unless a model sets its own value. "Default" leaves it to the backend (and to the model’s own settings in Open WebUI).'),
        paramsEditorFor('*'));
      const pullsBox = h('div', { class: 'local-pulls-list', 'aria-live': 'polite' });
      const catalogBox = h('div', { class: 'local-models-list' });
      const customModelInput = h('input', { type: 'text', id: 'custom-local-model' }) as HTMLInputElement;
      customModelInput.placeholder = 'e.g. qwen2.5-coder:7b or gemma3:4b';
      const customPullMsg = h('div', { 'aria-live': 'polite' });

      let confirmingDelete: string | null = null;
      let lastLocalList: LocalModelsListResult | null = localModelsData;

      const isPullingModel = (name: string): boolean => {
        for (const p of activePulls.values()) {
          if (!p.done && p.model === name) return true;
        }
        return false;
      };

      const startPull = async (modelName: string) => {
        const trimmed = modelName.trim();
        if (!trimmed) return;
        clear(customPullMsg);
        const r = await call<LocalModelPullResult>('localModels/pull', { model: trimmed });
        if (!r.ok) {
          customPullMsg.appendChild(h('p', { class: 'notice error' }, errorText(r.error)));
          return;
        }
        activePulls.set(r.result.pull_id, {
          pull_id: r.result.pull_id,
          model: r.result.model,
          status: 'Starting download…',
          completed: 0,
          total: 0,
          percent: 0,
          done: false,
          ok: false,
          error: '',
        });
        renderPulls();
        if (lastLocalList) renderCatalog(lastLocalList);
      };

      const renderPulls = () => {
        clear(pullsBox);
        if (!activePulls.size) return;
        pullsBox.appendChild(h('h4', { class: 'models-subheading' }, 'Active downloads'));
        for (const p of activePulls.values()) {
          const pct = Math.max(0, Math.min(100, Math.round(p.percent || 0)));
          const detail = p.done
            ? (p.ok ? 'Installed' : (p.error || 'Download failed'))
            : [
                p.status || 'Pulling…',
                p.total > 0 ? `${pct}% · ${formatBytes(p.completed)} / ${formatBytes(p.total)}` : (pct > 0 ? `${pct}%` : ''),
              ].filter(Boolean).join(' · ');
          const barFill = h('div', { class: 'meter-fill' });
          barFill.style.width = `${p.done && p.ok ? 100 : pct}%`;
          const actions: Child[] = [];
          if (!p.done) {
            actions.push(h('button', {
              type: 'button',
              class: 'small',
              onclick: async () => {
                await call('localModels/cancelPull', { pull_id: p.pull_id });
              },
            }, 'Cancel'));
          } else {
            actions.push(h('button', {
              type: 'button',
              class: 'small',
              onclick: () => {
                activePulls.delete(p.pull_id);
                renderPulls();
              },
            }, 'Dismiss'));
          }
          pullsBox.appendChild(
            h('div', { class: `local-pull-card${p.done && !p.ok ? ' error' : ''}` },
              h('div', { class: 'local-model-head' },
                modelIcon(`${p.model} local`, 'model-icon'),
                h('div', { class: 'local-model-info' },
                  h('div', { class: 'local-model-name' }, visibleText(p.model)),
                  h('div', { class: `muted small${p.done && !p.ok ? ' danger-text' : ''}` }, visibleText(detail))),
                h('div', { class: 'local-model-actions' }, ...actions)),
              !p.done ? h('div', { class: 'meter' }, barFill) : null),
          );
        }
      };

      const renderInstalled = (data: LocalModelsListResult) => {
        clear(installedBox);
        if (!data.reachable) {
          installedBox.appendChild(h('p', { class: 'muted small' }, visibleText(data.error || 'Local model backend is not reachable.')));
          return;
        }
        if (!data.installed.length) {
          installedBox.appendChild(h('p', { class: 'muted small' }, 'No local models installed yet. Choose one from the catalog below or enter a model name.'));
          return;
        }
        for (const m of data.installed) {
          const meta = [
            m.size_bytes ? formatBytes(m.size_bytes) : '',
            m.parameter_size,
            m.quantization,
          ].filter(Boolean).join(' · ');
          const badges: Child[] = [];
          if (m.supports_tools) badges.push(h('span', { class: 'badge ok' }, 'tools'));
          if (m.supports_vision) badges.push(h('span', { class: 'badge' }, 'vision'));
          const actions: Child[] = [];
          if (confirmingDelete === m.name) {
            actions.push(
              h('button', {
                type: 'button',
                class: 'small danger',
                onclick: async () => {
                  confirmingDelete = null;
                  const delRes = await call<{ deleted: boolean; model: string }>('localModels/delete', { model: m.name });
                  if (!delRes.ok) {
                    customPullMsg.appendChild(h('p', { class: 'notice error' }, errorText(delRes.error)));
                  }
                  await refreshModelsTab();
                  void refreshLocalModels();
                },
              }, 'Confirm delete'),
              h('button', {
                type: 'button',
                class: 'small',
                onclick: () => {
                  confirmingDelete = null;
                  renderInstalled(data);
                },
              }, 'Cancel'),
            );
          } else {
            const modified = countModified(modelParams[m.name] ?? {});
            actions.push(h('button', {
              type: 'button',
              class: 'small',
              'aria-expanded': String(openParamsModel === m.name),
              onclick: () => {
                openParamsModel = openParamsModel === m.name ? null : m.name;
                renderInstalled(data);
              },
            }, modified ? `Params (${modified})` : 'Params'));
            actions.push(h('button', {
              type: 'button',
              class: 'small danger-outline',
              onclick: () => {
                confirmingDelete = m.name;
                renderInstalled(data);
              },
            }, 'Delete'));
          }
          installedBox.appendChild(
            h('div', { class: 'local-model-row' },
              modelIcon(`${m.name} ${m.family} local`, 'model-icon'),
              h('div', { class: 'local-model-info' },
                h('div', { class: 'local-model-name' }, visibleText(m.name), ...badges),
                meta ? h('div', { class: 'muted small' }, visibleText(meta)) : null),
              h('div', { class: 'local-model-actions' }, ...actions)),
          );
          if (openParamsModel === m.name) installedBox.appendChild(paramsEditorFor(m.name));
        }
      };

      const renderCatalog = (data: LocalModelsListResult) => {
        clear(catalogBox);
        const installedNames = new Set(data.installed.map((i) => i.name));
        const isInstalled = (name: string) => installedNames.has(name) || installedNames.has(`${name}:latest`);
        if (!data.catalog.length) {
          catalogBox.appendChild(h('p', { class: 'muted small' }, 'No catalog models available.'));
          return;
        }
        for (const m of data.catalog) {
          const already = isInstalled(m.name);
          const pulling = isPullingModel(m.name);
          const meta = [m.download_size, m.parameter_size, m.category].filter(Boolean).join(' · ');
          const badges: Child[] = [];
          if (m.supports_tools) badges.push(h('span', { class: 'badge ok' }, 'tools'));
          if (m.supports_vision) badges.push(h('span', { class: 'badge' }, 'vision'));
          let action: Child;
          if (already) {
            action = h('span', { class: 'badge ok' }, 'Installed');
          } else if (pulling) {
            action = h('button', { type: 'button', class: 'small', disabled: true }, 'Pulling…');
          } else {
            action = h('button', {
              type: 'button',
              class: 'small',
              disabled: !data.reachable,
              onclick: () => void startPull(m.name),
            }, 'Install');
          }
          catalogBox.appendChild(
            h('div', { class: 'local-model-row' },
              modelIcon(`${m.name} ${m.family} local`, 'model-icon'),
              h('div', { class: 'local-model-info' },
                h('div', { class: 'local-model-name' },
                  visibleText(m.display_name || m.name),
                  ' ',
                  h('code', { class: 'muted small' }, visibleText(m.name)),
                  ...badges),
                meta ? h('div', { class: 'muted small' }, visibleText(meta)) : null,
                m.description ? h('div', { class: 'muted small' }, visibleText(m.description)) : null),
              h('div', { class: 'local-model-actions' }, action)),
          );
        }
      };

      const renderOpenTerminalInfo = (avail?: boolean, otPath?: string) => {
        clear(openTerminalStatus);
        if (avail) {
          openTerminalStatus.appendChild(h('span', { class: 'badge ok' }, 'available'));
          openTerminalStatus.appendChild(document.createTextNode(otPath ? ` ${otPath}` : ' Open Terminal ready for tool execution'));
        } else {
          openTerminalStatus.appendChild(h('span', { class: 'badge warn' }, 'not detected'));
          openTerminalStatus.appendChild(document.createTextNode(' Optional: install open-terminal for enhanced terminal tools'));
        }
      };

      const refreshModelsTab = async () => {
        const r = await call<LocalModelsListResult>('localModels/list');
        if (!r.ok) {
          clear(installedBox);
          installedBox.appendChild(h('p', { class: 'notice error' }, errorText(r.error)));
          return;
        }
        lastLocalList = r.result;
        localModelsData = r.result;
        renderOpenTerminalInfo(r.result.open_terminal_available, r.result.open_terminal_path);
        renderInstalled(r.result);
        renderCatalog(r.result);
        renderPulls();
      };

      const checkLocal = async () => {
        clear(localStatus);
        localStatus.appendChild(h('span', { class: 'muted' }, 'Checking local backend…'));
        const params: Record<string, unknown> = {
          runtime: 'local',
          local_backend: localBackend.value,
          ollama_url: ollamaUrl.value.trim(),
          open_webui_url: openWebUiUrl.value.trim(),
        };
        if (openWebUiKey.value.trim()) params.open_webui_api_key = openWebUiKey.value.trim();
        const r = await call<RuntimeCheck>('runtime/check', params);
        clear(localStatus);
        if (!r.ok) {
          localStatus.appendChild(h('span', { class: 'notice error' }, errorText(r.error)));
          return;
        }
        const res = r.result;
        if (!res.found) {
          localStatus.appendChild(h('p', { class: 'notice warn' }, visibleText(res.auth?.error || `Could not reach ${res.backend || localBackend.value}${res.endpoint ? ` at ${res.endpoint}` : ''}.`)));
        } else {
          const count = res.models?.length ?? 0;
          localStatus.appendChild(h('div', null,
            h('span', { class: 'badge ok' }, 'connected'),
            ' ',
            visibleText(`${res.backend || localBackend.value}${res.endpoint ? ` (${res.endpoint})` : ''} · ${plural(count, 'model')} available`)));
        }
        renderOpenTerminalInfo(res.open_terminal_available, res.open_terminal_path);
        void refreshModelsTab();
      };

      // Google Gemini settings controls
      let clearGeminiKey = false;
      const imageProvider = h('select', { id: 'image-provider' },
        h('option', { value: 'gpt' }, 'GPT Image'),
        h('option', { value: 'gemini' }, 'Gemini (Nano Banana)'),
      );
      imageProvider.value = c.image_provider ?? 'gpt';
      const imageFallback = h('input', { id: 'image-provider-fallback', type: 'checkbox' });
      imageFallback.checked = c.image_provider_fallback ?? false;
      const geminiKey = h('input', { type: 'password', id: 'gemini-api-key' }) as HTMLInputElement;
      geminiKey.autocomplete = 'off';
      geminiKey.placeholder = c.gemini_api_key_set
        ? (c.gemini_api_key_in_config ? 'Saved' : 'Using GEMINI_API_KEY environment variable')
        : 'Enter Gemini API key';
      const clearGeminiKeyBtn = h('button', {
        type: 'button',
        class: 'small',
        disabled: !c.gemini_api_key_in_config,
        onclick: () => {
          geminiKey.value = '';
          clearGeminiKey = true;
          geminiKey.placeholder = 'Cleared (save to apply)';
          clearGeminiKeyBtn.disabled = true;
        },
      }, 'Clear') as HTMLButtonElement;
      geminiKey.addEventListener('input', () => {
        if (geminiKey.value) {
          clearGeminiKey = false;
          clearGeminiKeyBtn.disabled = false;
        }
      });

      const geminiModelDatalist = h('datalist', { id: 'gemini-model-options' },
        h('option', { value: 'gemini-2.5-flash' }),
        h('option', { value: 'gemini-2.5-pro' }),
        h('option', { value: 'gemini-2.0-flash' }));
      const geminiDefaultModel = h('input', {
        type: 'text',
        id: 'gemini-default-model',
        value: c.gemini_default_model ?? 'gemini-2.5-flash',
      }) as HTMLInputElement;
      geminiDefaultModel.setAttribute('list', 'gemini-model-options');
      geminiDefaultModel.placeholder = 'gemini-2.5-flash';

      const geminiBaseUrl = h('input', { type: 'text', id: 'gemini-base-url', value: c.gemini_base_url ?? '' }) as HTMLInputElement;
      geminiBaseUrl.placeholder = 'https://generativelanguage.googleapis.com/v1beta';

      const geminiStatus = h('div', { class: 'runtime-status', 'aria-live': 'polite' });
      const testGemini = async () => {
        clear(geminiStatus);
        geminiStatus.appendChild(h('span', { class: 'muted' }, 'Testing Gemini connection…'));
        const params: Record<string, unknown> = {
          runtime: 'gemini',
          gemini_base_url: geminiBaseUrl.value.trim(),
        };
        if (geminiKey.value.trim()) params.gemini_api_key = geminiKey.value.trim();
        const r = await call<RuntimeCheck>('runtime/check', params);
        clear(geminiStatus);
        if (!r.ok) {
          geminiStatus.appendChild(h('span', { class: 'notice error' }, errorText(r.error)));
          return;
        }
        const res = r.result;
        if (!res.found || !res.auth?.logged_in) {
          geminiStatus.appendChild(h('p', { class: 'notice warn' }, visibleText(res.auth?.error || 'Gemini API key is missing or could not authenticate.')));
        } else {
          const count = res.models?.length ?? 0;
          geminiStatus.appendChild(h('div', null,
            h('span', { class: 'badge ok' }, 'connected'),
            ' ',
            visibleText(`Authenticated (${res.auth.auth_method || 'api_key'}) · ${plural(count, 'model')} available`)));
        }
      };

      pullProgressListener = (prog) => {
        renderPulls();
        if (prog.done && prog.ok) {
          void refreshModelsTab();
        }
      };

      const check = async () => {
        clear(status);
        status.appendChild(h('span', { class: 'muted' }, 'Checking…'));
        const r = await call<RuntimeCheck>('runtime/check', { claude_path: path.value.trim() });
        clear(status);
        if (!r.ok) status.appendChild(h('span', { class: 'notice error' }, errorText(r.error)));
        else renderRuntimeCheck(status, r.result);
      };
      const save = async () => {
        clear(message);
        const payload: Record<string, unknown> = {
          user_name: profileName.value.trim(),
          claude_path: path.value.trim(),
          allow_bypass_permissions: bypass.checked,
          diff_max_file_bytes: Math.max(1, Number(maxFile.value) || 1) * 1024 * 1024,
          diff_max_total_bytes: Math.max(1, Number(maxTotal.value) || 1) * 1024 * 1024,
          share_system_prompt: promptMode.value === 'shared',
          shared_system_prompt: sharedPrompt.value,
          claude_system_prompt: claudePrompt.value,
          codex_system_prompt: codexPrompt.value,
          gemini_system_prompt: geminiPrompt.value,
          local_system_prompt: localPrompt.value,
          session_naming: sessionNaming.checked,
          session_naming_prompt: namingPrompt.value,
          gemini_base_url: geminiBaseUrl.value.trim(),
          gemini_default_model: geminiDefaultModel.value.trim(),
          image_provider: imageProvider.value,
          image_provider_fallback: imageFallback.checked,
          local_backend: localBackend.value,
          ollama_url: ollamaUrl.value.trim(),
          open_webui_url: openWebUiUrl.value.trim(),
          open_terminal_path: openTerminalPath.value.trim(),
          open_terminal_url: openTerminalUrl.value.trim(),
        };
        if (geminiKey.value.trim()) payload.gemini_api_key = geminiKey.value.trim();
        else if (clearGeminiKey) payload.gemini_api_key = '';
        if (openWebUiKey.value.trim()) payload.open_webui_api_key = openWebUiKey.value.trim();
        else if (clearOpenWebUiKey) payload.open_webui_api_key = '';
        if (openTerminalKey.value.trim()) payload.open_terminal_api_key = openTerminalKey.value.trim();
        else if (clearOpenTerminalKey) payload.open_terminal_api_key = '';

        const r = await call<UserConfig>('config/write', payload);
        if (!r.ok) message.appendChild(h('p', { class: 'notice error' }, errorText(r.error)));
        else {
          setGreetingName(r.result.user_name ?? profileName.value);
          close(undefined);
          void refreshWelcome();
        }
      };
      void check();
      // Applies at once; the other settings wait for Save.
      const appearance = h('div', { class: 'segmented', role: 'radiogroup', 'aria-label': 'Appearance' });
      const setAppearance = (value: string) => {
        for (const b of appearance.querySelectorAll('button')) b.setAttribute('aria-checked', String(b.dataset.value === value));
      };
      for (const [value, label] of [['system', 'System'], ['light', 'Light'], ['dark', 'Dark']] as const) {
        const b = h('button', { role: 'radio', 'data-value': value, 'aria-checked': String(c.appearance === value) }, label);
        b.addEventListener('click', async () => {
          const r = await call<UserConfig>('config/write', { appearance: value });
          if (r.ok) setAppearance(value);
          else message.appendChild(h('p', { class: 'notice error' }, errorText(r.error)));
        });
        appearance.appendChild(b);
      }
      // Developer mode, like Appearance, applies at once.
      const dev = h('input', { type: 'checkbox', class: 'switch', id: 'developer-mode', 'aria-label': 'Developer mode' }) as HTMLInputElement;
      dev.checked = developerMode;
      dev.addEventListener('change', async () => {
        dev.checked = await setDeveloperMode(dev.checked);
      });
      const usageSettings = h('div', { id: 'usage-settings' });
      renderUsageSettings(usageSettings);

      // --- Skills & Commands tab ---
      const skillsNotice = h('div', { 'aria-live': 'polite' });
      const commandsListBox = h('div', { class: 'local-models-list' });
      const skillsListBox = h('div', { class: 'local-models-list' });
      const importStatus = h('div', { 'aria-live': 'polite' });
      const importPreviewBox = h('div', { class: 'skills-import-preview', hidden: true });

      let savedSkillsList: NativeSkill[] = [];
      let savedCommandsList: NativeCommand[] = [];
      let editingCommandName: string | null = null;
      let editingSkillSlug: string | null = null;

      // Inline Command form
      const cmdForm = h('div', { class: 'skills-inline-form', hidden: true });
      const cmdFormTitle = h('h4', { class: 'models-subheading' }, 'New slash command');
      const cmdNameInput = h('input', { type: 'text', id: 'cmd-name' }) as HTMLInputElement;
      cmdNameInput.placeholder = 'e.g. review (used as /review)';
      const cmdDescInput = h('input', { type: 'text', id: 'cmd-desc' }) as HTMLInputElement;
      cmdDescInput.placeholder = 'Short description shown in autocomplete';
      const cmdHintInput = h('input', { type: 'text', id: 'cmd-hint' }) as HTMLInputElement;
      cmdHintInput.placeholder = 'Optional argument hint, e.g. <file>';
      const cmdContentInput = h('textarea', {
        id: 'cmd-content',
        class: 'system-prompt',
      }) as HTMLTextAreaElement;
      cmdContentInput.placeholder = 'Prompt template. Use {{input}} where arguments should be inserted, or leave it out to append arguments.';
      cmdContentInput.rows = 5;
      cmdContentInput.maxLength = 32768;

      const openCommandForm = (cmd?: NativeCommand) => {
        editingCommandName = cmd ? cmd.name : null;
        cmdFormTitle.textContent = cmd ? `Edit /${cmd.name}` : 'New slash command';
        cmdNameInput.value = cmd ? cmd.name : '';
        cmdNameInput.disabled = !!cmd;
        cmdDescInput.value = cmd ? cmd.description : '';
        cmdHintInput.value = cmd ? cmd.argument_hint : '';
        cmdContentInput.value = cmd ? cmd.content : '';
        cmdForm.hidden = false;
        (cmd ? cmdDescInput : cmdNameInput).focus();
      };

      const saveCommandForm = async () => {
        clear(skillsNotice);
        const name = cmdNameInput.value.trim().replace(/^\/+/, '');
        const content = cmdContentInput.value;
        if (!name || !content.trim()) {
          skillsNotice.appendChild(h('p', { class: 'notice error' }, 'Command name and prompt template are required.'));
          return;
        }
        const r = await call<{ command: NativeCommand }>('commands/save', {
          name,
          title: editingCommandName ? (savedCommandsList.find((x) => x.name === editingCommandName)?.title ?? '') : '',
          description: cmdDescInput.value.trim(),
          argument_hint: cmdHintInput.value.trim(),
          content,
        });
        if (!r.ok) {
          skillsNotice.appendChild(h('p', { class: 'notice error' }, errorText(r.error)));
          return;
        }
        cmdForm.hidden = true;
        await refreshSkillsTab();
        await refreshNativeCommands();
      };

      cmdForm.append(
        cmdFormTitle,
        h('label', { for: 'cmd-name' }, 'Command name'),
        cmdNameInput,
        h('label', { for: 'cmd-desc' }, 'Description'),
        cmdDescInput,
        h('label', { for: 'cmd-hint' }, 'Argument hint (optional)'),
        cmdHintInput,
        h('label', { for: 'cmd-content' }, 'Prompt template'),
        cmdContentInput,
        h('div', { class: 'row skills-form-actions' },
          h('button', { type: 'button', class: 'small', onclick: () => void saveCommandForm() }, 'Save command'),
          h('button', { type: 'button', class: 'small', onclick: () => { cmdForm.hidden = true; } }, 'Cancel')),
      );

      // Inline Skill form
      const skillForm = h('div', { class: 'skills-inline-form', hidden: true });
      const skillFormTitle = h('h4', { class: 'models-subheading' }, 'New skill');
      const skillNameInput = h('input', { type: 'text', id: 'skill-name' }) as HTMLInputElement;
      skillNameInput.placeholder = 'e.g. Code Review Guidelines';
      const skillDescInput = h('input', { type: 'text', id: 'skill-desc' }) as HTMLInputElement;
      skillDescInput.placeholder = 'Short description of when to use this skill';
      const skillContentInput = h('textarea', {
        id: 'skill-content',
        class: 'system-prompt',
      }) as HTMLTextAreaElement;
      skillContentInput.placeholder = 'Markdown instructions injected into model context when enabled…';
      skillContentInput.rows = 6;
      skillContentInput.maxLength = 65536;
      const skillEnabledInput = h('input', { type: 'checkbox', id: 'skill-enabled' }) as HTMLInputElement;
      skillEnabledInput.checked = true;

      const openSkillForm = (skill?: NativeSkill) => {
        editingSkillSlug = skill ? skill.slug : null;
        skillFormTitle.textContent = skill ? `Edit skill: ${skill.name}` : 'New skill';
        skillNameInput.value = skill ? skill.name : '';
        skillDescInput.value = skill ? skill.description : '';
        skillContentInput.value = skill ? skill.content : '';
        skillEnabledInput.checked = skill ? skill.enabled : true;
        skillForm.hidden = false;
        skillNameInput.focus();
      };

      const saveSkillForm = async () => {
        clear(skillsNotice);
        const name = skillNameInput.value.trim();
        const content = skillContentInput.value;
        if (!name || !content.trim()) {
          skillsNotice.appendChild(h('p', { class: 'notice error' }, 'Skill name and instructions are required.'));
          return;
        }
        const payload: Record<string, unknown> = {
          name,
          description: skillDescInput.value.trim(),
          content,
          enabled: skillEnabledInput.checked,
        };
        if (editingSkillSlug) payload.slug = editingSkillSlug;
        const r = await call<{ skill: NativeSkill }>('skills/save', payload);
        if (!r.ok) {
          skillsNotice.appendChild(h('p', { class: 'notice error' }, errorText(r.error)));
          return;
        }
        skillForm.hidden = true;
        await refreshSkillsTab();
      };

      skillForm.append(
        skillFormTitle,
        h('label', { for: 'skill-name' }, 'Name'),
        skillNameInput,
        h('label', { for: 'skill-desc' }, 'Description'),
        skillDescInput,
        h('label', { for: 'skill-content' }, 'Instructions (Markdown)'),
        skillContentInput,
        h('label', { class: 'toggle' }, skillEnabledInput, ' Enabled for new prompts'),
        h('div', { class: 'row skills-form-actions' },
          h('button', { type: 'button', class: 'small', onclick: () => void saveSkillForm() }, 'Save skill'),
          h('button', { type: 'button', class: 'small', onclick: () => { skillForm.hidden = true; } }, 'Cancel')),
      );

      const renderCommandsList = () => {
        clear(commandsListBox);
        if (!savedCommandsList.length) {
          commandsListBox.appendChild(h('p', { class: 'muted small' }, 'No custom slash commands yet. Create one or import from Open WebUI below.'));
          return;
        }
        for (const cmd of savedCommandsList) {
          const row = h('div', { class: 'local-model-row' },
            h('div', { class: 'local-model-info' },
              h('div', { class: 'local-model-name' },
                h('code', null, `/${cmd.name}`),
                cmd.argument_hint ? h('span', { class: 'muted small' }, visibleText(` ${cmd.argument_hint}`)) : null,
                cmd.source === 'open-webui' ? h('span', { class: 'badge' }, 'Open WebUI') : null),
              cmd.description ? h('div', { class: 'muted small' }, visibleText(cmd.description)) : null),
            h('div', { class: 'local-model-actions' },
              h('button', { type: 'button', class: 'small', onclick: () => openCommandForm(cmd) }, 'Edit'),
              h('button', {
                type: 'button',
                class: 'small danger',
                onclick: async () => {
                  clear(skillsNotice);
                  const r = await call('commands/delete', { name: cmd.name });
                  if (!r.ok) {
                    skillsNotice.appendChild(h('p', { class: 'notice error' }, errorText(r.error)));
                    return;
                  }
                  await refreshSkillsTab();
                  await refreshNativeCommands();
                },
              }, 'Delete')));
          commandsListBox.appendChild(row);
        }
      };

      const renderSkillsList = () => {
        clear(skillsListBox);
        if (!savedSkillsList.length) {
          skillsListBox.appendChild(h('p', { class: 'muted small' }, 'No native skills saved yet. Skills are stored as SKILL.md files in ~/.config/licode/skills/.'));
          return;
        }
        for (const skill of savedSkillsList) {
          const toggle = h('input', {
            type: 'checkbox',
            class: 'switch',
            'aria-label': `Enable ${skill.name}`,
          }) as HTMLInputElement;
          toggle.checked = skill.enabled;
          toggle.addEventListener('change', async () => {
            clear(skillsNotice);
            const r = await call<{ skill: NativeSkill }>('skills/save', {
              slug: skill.slug,
              name: skill.name,
              description: skill.description,
              content: skill.content,
              enabled: toggle.checked,
              source: skill.source,
            });
            if (!r.ok) {
              toggle.checked = !toggle.checked;
              skillsNotice.appendChild(h('p', { class: 'notice error' }, errorText(r.error)));
              return;
            }
            skill.enabled = toggle.checked;
          });
          const row = h('div', { class: 'local-model-row' },
            h('div', { class: 'local-model-info' },
              h('div', { class: 'local-model-name' },
                visibleText(skill.name),
                ' ',
                h('span', { class: 'muted small' }, visibleText(`(${skill.slug})`)),
                skill.source === 'open-webui' ? h('span', { class: 'badge' }, 'Open WebUI') : null),
              skill.description ? h('div', { class: 'muted small' }, visibleText(skill.description)) : null),
            h('div', { class: 'local-model-actions' },
              toggle,
              h('button', { type: 'button', class: 'small', onclick: () => openSkillForm(skill) }, 'Edit'),
              h('button', {
                type: 'button',
                class: 'small danger',
                onclick: async () => {
                  clear(skillsNotice);
                  const r = await call('skills/delete', { slug: skill.slug });
                  if (!r.ok) {
                    skillsNotice.appendChild(h('p', { class: 'notice error' }, errorText(r.error)));
                    return;
                  }
                  await refreshSkillsTab();
                },
              }, 'Delete')));
          skillsListBox.appendChild(row);
        }
      };

      const refreshSkillsTab = async () => {
        const [skRes, cmdRes] = await Promise.all([
          call<{ skills: NativeSkill[] }>('skills/list'),
          call<{ commands: NativeCommand[] }>('commands/list'),
        ]);
        if (skRes.ok) savedSkillsList = skRes.result.skills ?? [];
        if (cmdRes.ok) savedCommandsList = cmdRes.result.commands ?? [];
        renderCommandsList();
        renderSkillsList();
      };

      // Open WebUI Import preview & apply
      const renderImportPreview = (preview: OpenWebUiImportPreview) => {
        clear(importPreviewBox);
        if (preview.warnings?.length) {
          for (const w of preview.warnings) {
            importPreviewBox.appendChild(h('p', { class: 'notice warn' }, visibleText(w)));
          }
        }
        if (!preview.commands.length && !preview.skills.length) {
          importPreviewBox.appendChild(h('p', { class: 'muted small' }, 'No commands or skills were found in the import source.'));
          importPreviewBox.hidden = false;
          return;
        }
        const overwriteCb = h('input', { type: 'checkbox', id: 'import-overwrite' }) as HTMLInputElement;
        const selectedCmds = new Set<number>(preview.commands.map((_, i) => i));
        const selectedSkills = new Set<number>(preview.skills.map((_, i) => i));

        importPreviewBox.appendChild(h('div', { class: 'skills-section-head' },
          h('strong', null, `Found ${plural(preview.commands.length, 'command')} and ${plural(preview.skills.length, 'skill')}`),
          h('label', { class: 'toggle small' }, overwriteCb, ' Overwrite existing')));

        if (preview.commands.length) {
          importPreviewBox.appendChild(h('div', { class: 'models-subheading' }, 'Commands'));
          const list = h('div', { class: 'local-models-list' });
          preview.commands.forEach((cmd, idx) => {
            const cb = h('input', { type: 'checkbox' }) as HTMLInputElement;
            cb.checked = true;
            cb.addEventListener('change', () => {
              if (cb.checked) selectedCmds.add(idx);
              else selectedCmds.delete(idx);
            });
            list.appendChild(h('label', { class: 'local-model-row skills-check-row' },
              cb,
              h('div', { class: 'local-model-info' },
                h('div', { class: 'local-model-name' },
                  h('code', null, `/${cmd.name}`),
                  cmd.conflict ? h('span', { class: 'badge warn' }, 'exists') : null),
                cmd.description ? h('div', { class: 'muted small' }, visibleText(cmd.description)) : null)));
          });
          importPreviewBox.appendChild(list);
        }

        if (preview.skills.length) {
          importPreviewBox.appendChild(h('div', { class: 'models-subheading' }, 'Skills'));
          const list = h('div', { class: 'local-models-list' });
          preview.skills.forEach((skill, idx) => {
            const cb = h('input', { type: 'checkbox' }) as HTMLInputElement;
            cb.checked = true;
            cb.addEventListener('change', () => {
              if (cb.checked) selectedSkills.add(idx);
              else selectedSkills.delete(idx);
            });
            list.appendChild(h('label', { class: 'local-model-row skills-check-row' },
              cb,
              h('div', { class: 'local-model-info' },
                h('div', { class: 'local-model-name' },
                  visibleText(skill.name),
                  ' ',
                  h('span', { class: 'muted small' }, visibleText(`(${skill.slug})`)),
                  skill.conflict ? h('span', { class: 'badge warn' }, 'exists') : null),
                skill.description ? h('div', { class: 'muted small' }, visibleText(skill.description)) : null)));
          });
          importPreviewBox.appendChild(list);
        }

        const applyBtn = h('button', {
          type: 'button',
          class: 'small',
          onclick: async () => {
            clear(importStatus);
            const skills = preview.skills
              .filter((_, i) => selectedSkills.has(i))
              .map(({ slug, name, description, content, enabled, source }) => ({ slug, name, description, content, enabled, source }));
            const commands = preview.commands
              .filter((_, i) => selectedCmds.has(i))
              .map(({ name, title, description, content, argument_hint, source }) => ({ name, title, description, content, argument_hint, source }));
            if (!skills.length && !commands.length) {
              importStatus.appendChild(h('p', { class: 'notice warn' }, 'Select at least one item to import.'));
              return;
            }
            const res = await call<OpenWebUiImportApplyResult>('openWebUi/applyImport', {
              skills,
              commands,
              overwrite: overwriteCb.checked,
            });
            if (!res.ok) {
              importStatus.appendChild(h('p', { class: 'notice error' }, errorText(res.error)));
              return;
            }
            const { imported_skills, imported_commands, skipped } = res.result;
            const summary = `Imported ${plural(imported_skills, 'skill')} and ${plural(imported_commands, 'command')}${skipped ? ` (${skipped} skipped)` : ''}.`;
            importStatus.appendChild(h('p', { class: 'notice ok' }, summary));
            importPreviewBox.hidden = true;
            clear(importPreviewBox);
            await refreshSkillsTab();
            await refreshNativeCommands();
          },
        }, 'Import selected');

        importPreviewBox.appendChild(h('div', { class: 'row skills-form-actions' },
          applyBtn,
          h('button', {
            type: 'button',
            class: 'small',
            onclick: () => {
              importPreviewBox.hidden = true;
              clear(importPreviewBox);
            },
          }, 'Cancel')));
        importPreviewBox.hidden = false;
      };

      const fetchFromOpenWebUi = async () => {
        clear(importStatus);
        importStatus.appendChild(h('p', { class: 'muted small' }, 'Fetching prompts and skills from Open WebUI…'));
        const params: Record<string, unknown> = { source: 'server' };
        if (openWebUiUrl.value.trim()) params.url = openWebUiUrl.value.trim();
        if (openWebUiKey.value.trim()) params.api_key = openWebUiKey.value.trim();
        const r = await call<OpenWebUiImportPreview>('openWebUi/previewImport', params);
        clear(importStatus);
        if (!r.ok) {
          importStatus.appendChild(h('p', { class: 'notice error' }, errorText(r.error)));
          return;
        }
        renderImportPreview(r.result);
      };

      const importFileInput = h('input', { type: 'file', hidden: true }) as HTMLInputElement;
      importFileInput.accept = '.json,application/json';
      importFileInput.addEventListener('change', async () => {
        const file = importFileInput.files?.[0];
        importFileInput.value = '';
        if (!file) return;
        clear(importStatus);
        if (file.size > 2 * 1024 * 1024) {
          importStatus.appendChild(h('p', { class: 'notice error' }, 'JSON file is larger than 2 MiB.'));
          return;
        }
        const text = await file.text();
        const r = await call<OpenWebUiImportPreview>('openWebUi/previewImport', { source: 'json', json: text });
        if (!r.ok) {
          importStatus.appendChild(h('p', { class: 'notice error' }, errorText(r.error)));
          return;
        }
        renderImportPreview(r.result);
      });
      const archive = archivedSessionsPanel();
      const sections: [string, string, string, Child[]][] = [
        [
          'general',
          'General',
          'gear',
          [
            h('h3', null, 'Profile'),
            h('label', { for: 'profile-name' }, 'Name'),
            profileName,
            h('p', { class: 'muted small' }, 'Shown in the welcome greeting.'),
            h('h3', null, 'Appearance'),
            appearance,
            h('p', { class: 'muted small' }, 'System follows the desktop’s light or dark colours. Colours, fonts and the title bar come from your KDE colour scheme and window decoration.'),
            h('h3', null, 'Developer'),
            h(
              'label',
              { class: 'setting-row', for: 'developer-mode' },
              h('span', null, 'Developer mode', h('span', { class: 'setting-detail' }, 'Show sanitized runtime events, including unknown ones, in memory')),
              dev,
            ),
          ],
        ],
        [
          'models',
          'Models',
          'layers',
          [
            h('h3', null, 'Image generation'),
            h('label', { for: 'image-provider' }, 'Preferred provider'),
            imageProvider,
            h('label', { class: 'setting-row', for: 'image-provider-fallback' },
              h('span', null, 'Try the other provider if the preferred provider is unavailable before sending'),
              imageFallback,
            ),
            h('p', { class: 'muted small' }, 'GPT Image uses OPENAI_API_KEY when set, or a Codex session. Nano Banana uses your Gemini API key.'),
            h('h3', null, 'Local Models'),
            h('label', { for: 'local-backend' }, 'Backend'),
            h('div', { class: 'row' }, localBackend, h('button', { type: 'button', onclick: () => void checkLocal() }, 'Check')),
            ollamaFields,
            openWebUiFields,
            localStatus,
            h('details', { class: 'open-terminal-details' },
              h('summary', null, 'Open Terminal (optional tool runner)'),
              openTerminalStatus,
              h('label', { for: 'open-terminal-path' }, 'Open Terminal path (optional)'),
              h('div', { class: 'row' }, openTerminalPath),
              h('label', { for: 'open-terminal-url' }, 'Open Terminal URL (optional)'),
              h('div', { class: 'row' }, openTerminalUrl),
              h('label', { for: 'open-terminal-api-key' }, 'Open Terminal API key (optional)'),
              h('div', { class: 'row' }, openTerminalKey, clearOpenTerminalKeyBtn)),
            defaultParamsBox,
            h('h4', { class: 'models-subheading' }, 'Installed Models'),
            installedBox,
            paramsStatus,
            h('h4', { class: 'models-subheading' }, 'Install Local Models'),
            pullsBox,
            customPullMsg,
            h('div', { class: 'row' },
              customModelInput,
              h('button', {
                type: 'button',
                onclick: () => {
                  const val = customModelInput.value.trim();
                  if (!val) return;
                  customModelInput.value = '';
                  void startPull(val);
                },
              }, 'Install')),
            catalogBox,
            h('hr', { class: 'settings-divider' }),
            h('h3', null, 'Google Gemini'),
            h('label', { for: 'gemini-api-key' }, 'API key'),
            h('div', { class: 'row' }, geminiKey, clearGeminiKeyBtn),
            h('label', { for: 'gemini-default-model' }, 'Default model'),
            h('div', { class: 'row' }, geminiDefaultModel, geminiModelDatalist),
            h('label', { for: 'gemini-base-url' }, 'Base URL (optional)'),
            h('div', { class: 'row' }, geminiBaseUrl, h('button', { type: 'button', onclick: () => void testGemini() }, 'Test connection')),
            geminiStatus,
          ],
        ],
        [
          'skills',
          'Skills & Commands',
          'sparkle',
          [
            skillsNotice,
            h('div', { class: 'skills-section-head' },
              h('h3', null, 'Slash Commands'),
              h('button', { type: 'button', class: 'small', onclick: () => openCommandForm() }, 'New command')),
            h('p', { class: 'muted small' }, 'Available in /command autocomplete across all runtimes. Use {{input}} for arguments.'),
            cmdForm,
            commandsListBox,
            h('hr', { class: 'settings-divider' }),
            h('div', { class: 'skills-section-head' },
              h('h3', null, 'Skills'),
              h('button', { type: 'button', class: 'small', onclick: () => openSkillForm() }, 'New skill')),
            h('p', { class: 'muted small' }, 'Stored as SKILL.md files in ~/.config/licode/skills/ and automatically provided to models.'),
            skillForm,
            skillsListBox,
            h('hr', { class: 'settings-divider' }),
            h('h3', null, 'Import from Open WebUI'),
            h('p', { class: 'muted small' }, 'Pull prompts and skills directly from your Open WebUI server (configured in Models) or import an exported JSON file.'),
            h('div', { class: 'row' },
              h('button', { type: 'button', class: 'small', onclick: () => void fetchFromOpenWebUi() }, 'Fetch from Open WebUI server'),
              h('button', { type: 'button', class: 'small', onclick: () => importFileInput.click() }, 'Import from JSON file…'),
              importFileInput),
            importStatus,
            importPreviewBox,
          ],
        ],
        [
          'claude',
          'Claude Code',
          'runtime',
          [
            h('h3', null, 'Executable'),
            h('label', { for: 'claude-path' }, 'Path (optional)'),
            h('div', { class: 'row' }, path, h('button', { onclick: () => void check() }, 'Check')),
            status,
          ],
        ],
        [
          'usage',
          'Usage',
          'gauge',
          [usageSettings],
        ],
        [
          'system-prompts',
          'System prompts',
          'compose',
          [
            h('h3', null, 'System prompt scope'),
            promptMode,
            h('p', { class: 'muted small' }, 'Custom instructions are added to the provider’s built-in instructions for new sessions. Leave a prompt blank to use the provider’s defaults.'),
            sharedFields,
            providerFields,
            h('h3', null, 'Session names'),
            h('label', { class: 'toggle' }, sessionNaming, ' Generate session names'),
            h('p', { class: 'muted small' }, 'After the first turn, the session’s provider names it with a short request (Claude Code uses Haiku). Off: the first line of the first prompt.'),
            h('label', { for: namingPrompt.id }, 'Naming rules (optional)'),
            namingPrompt,
          ],
        ],
        [
          'permissions',
          'Permissions',
          'shield',
          [
            h('h3', null, 'Permission modes'),
            h('label', { class: 'toggle' }, bypass, ' Allow Bypass permissions'),
            h('p', { class: 'muted small' }, 'Bypass permissions also needs a runtime that supports it; Claude Code 2.1.346 has not been verified with it.'),
          ],
        ],
        [
          'diffs',
          'Diffs',
          'diff',
          [
            h('h3', null, 'Limits'),
            h('div', { class: 'row' }, h('label', { for: 'diff-file' }, 'Largest file compared (MiB)'), maxFile),
            h('div', { class: 'row' }, h('label', { for: 'diff-total' }, 'Snapshot memory budget (MiB)'), maxTotal),
          ],
        ],
        ['archive', 'Archived sessions', 'archive', [archive.content]],
      ];
      const tabs = h('div', { class: 'settings-tabs', role: 'tablist', 'aria-orientation': 'vertical' });
      const panes = h('div', { class: 'settings-pane-box' });
      const show = (id: string) => {
        tabs.querySelectorAll<HTMLElement>('[role="tab"]').forEach((t) => t.setAttribute('aria-selected', String(t.dataset.tab === id)));
        panes.querySelectorAll<HTMLElement>('[role="tabpanel"]').forEach((p) => (p.hidden = p.dataset.tab !== id));
        if (id === 'models') {
          void refreshModelsTab();
        }
        if (id === 'skills') {
          void refreshSkillsTab();
        }
        if (id === 'archive') {
          void archive.refresh();
        }
        if (id === 'usage') {
          void refreshUsage('claude');
          void refreshUsage('codex');
          void refreshUsage('gemini');
          const ui = current ? sessions.get(current) : undefined;
          if ((ui?.snap.runtime.name === 'claude' || ui?.snap.runtime.name === 'gemini') && ui.snap.state === 'idle') {
            void call('session/requestUsage', { session_id: ui.snap.session_id });
          }
        }
      };
      for (const [id, label, iconName, content] of sections) {
        tabs.appendChild(h('button', { class: 'settings-tab', role: 'tab', 'data-tab': id, onclick: () => show(id) }, icon(iconName), label));
        panes.appendChild(h('div', { class: 'settings-pane', role: 'tabpanel', 'data-tab': id, 'aria-label': label }, ...content));
      }
      show(initialTab);
      panes.classList.add('settings-pane');
      return [
        h('div', { class: 'settings-layout' }, tabs, panes),
        c.problems.length ? h('div', { class: 'notice error' }, ...c.problems.map((p) => h('div', null, visibleText(`${p.file}: ${p.message}`)))) : null,
        c.warnings.length ? h('div', { class: 'notice warn' }, ...c.warnings.map((w) => h('div', null, visibleText(w)))) : null,
        message,
        h(
          'div',
          { class: 'button-row' },
          h('span', { class: 'muted small settings-where' }, visibleText(`Stored privately in ${c.directory}`)),
          h('button', { onclick: () => close(undefined) }, 'Cancel'),
          h('button', { class: 'primary', onclick: () => void save() }, 'Save'),
        ),
      ];
    },
    undefined,
    'settings',
  );
  pullProgressListener = null;
}

function renderRuntimeCheck(box: HTMLElement, r: RuntimeCheck): void {
  if (!r.found) {
    box.appendChild(h('p', { class: 'notice warn' }, visibleText(r.override_error ? `Path: ${r.override_error}` : 'Claude Code was not found on PATH or in the usual folders.')));
    return;
  }
  box.appendChild(h('div', null, visibleText(`Found${r.source ? ` (${r.source})` : ''}: ${r.path ?? r.endpoint ?? ''}`)));
  if (r.version_error) box.appendChild(h('div', { class: 'notice error' }, visibleText(`Version: ${r.version_error}`)));
  if (r.version)
    box.appendChild(
      h('div', null, `Version ${r.version} `, r.tested ? h('span', { class: 'badge ok' }, 'verified') : h('span', { class: 'badge warn' }, `${r.version_status === 'refused' ? 'refused' : 'not verified'} (verified: ${r.tested_versions.join(', ')})`)),
    );
  if (r.auth) {
    const a = r.auth;
    const text = a.logged_in === null ? `Sign-in status unknown${a.error ? ` (${a.error})` : ''}` : a.logged_in ? ['Signed in', a.auth_method, a.api_provider].filter(Boolean).join(' · ') : 'Not signed in: run "claude auth login" in a terminal';
    box.appendChild(h('div', null, visibleText(text)));
  }
}

// Codex: whether it can start, and the models it offers, for the pickers.
async function refreshCodex(): Promise<void> {
  const r = await call<RuntimeCheck>('runtime/check', { runtime: 'codex' });
  if (!r.ok) return;
  codexUsable = !!(r.result.found && (r.result.version_status === 'verified' || r.result.version_status === 'unverified') && r.result.auth?.logged_in);
  codexModels = r.result.models ?? [];
  if (!current) renderWelcome();
}

// Gemini: whether an API key is configured and what models are available.
async function refreshGemini(): Promise<void> {
  const r = await call<RuntimeCheck>('runtime/check', { runtime: 'gemini' });
  if (!r.ok) return;
  geminiUsable = !!(r.result.found && r.result.auth?.logged_in);
  geminiModels = r.result.models ?? [];
  if (geminiUsable) void refreshUsage('gemini');
  if (!current) renderWelcome();
}

// Local Models: Ollama / Open WebUI reachability and installed models.
async function refreshLocalModels(): Promise<void> {
  const [checkRes, listRes] = await Promise.all([
    call<RuntimeCheck>('runtime/check', { runtime: 'local' }),
    call<LocalModelsListResult>('localModels/list'),
  ]);
  if (listRes.ok) {
    localModelsData = listRes.result;
  }
  if (checkRes.ok) {
    localUsable = !!(checkRes.result.found && (checkRes.result.models?.length ?? 0) > 0);
    localModels = checkRes.result.models ?? [];
  } else if (listRes.ok && listRes.result.reachable) {
    localUsable = listRes.result.installed.length > 0;
    localModels = listRes.result.installed.map((m) => ({
      value: m.name,
      resolved_model: m.name,
      display_name: m.name,
      description: [m.parameter_size, m.quantization, m.size_bytes ? formatBytes(m.size_bytes) : ''].filter(Boolean).join(' · '),
      supports_effort: false,
      supported_efforts: [],
    }));
  }
  if (!current) renderWelcome();
}

async function refreshNativeCommands(): Promise<void> {
  const r = await call<{ commands: NativeCommand[] }>('commands/list');
  if (!r.ok) return;
  nativeCommands = r.result.commands ?? [];
  if (!current) renderWelcome();
}

async function refreshWelcome(): Promise<void> {
  void refreshGemini();
  void refreshLocalModels();
  void refreshNativeCommands();
  const el = $('#welcome-runtime');
  el.textContent = 'Checking Claude Code…';
  const r = await call<RuntimeCheck>('runtime/check');
  clear(el);
  if (!r.ok) {
    el.textContent = errorText(r.error);
    return;
  }
  const c = r.result;
  if (!c.found) el.textContent = 'Claude Code was not found. Install it, or set its path in Provider settings.';
  else if (!c.version) el.textContent = `Claude Code at ${c.path ?? ''}: ${c.version_error ?? 'version unknown'}`;
  else
    el.textContent = `Claude Code ${c.version}${c.tested ? '' : c.version_status === 'refused' ? ' (not verified; sessions are refused)' : ' (not verified with this Licode)'}${c.auth?.logged_in === false ? ' · not signed in' : c.auth?.logged_in ? ' · signed in' : ''}`;
}

// ------------------------------------------------------------------ notifications

function onNotification(n: Notification): void {
  if (titleBar.onNotification(n)) return;
  const p = n.params ?? {};
  if (n.method === 'server/exited') {
    serverDown = true;
    for (const ui of sessions.values()) finishActivity(ui);
    showBanner(`licode app-server stopped unexpectedly${p.code !== null && p.code !== undefined ? ` (exit ${p.code})` : p.signal ? ` (${p.signal})` : ''}. Active sessions stopped.`, 'Restart', async () => {
      const r = await bridge.reconnect();
      if (r.ok) {
        serverDown = false;
        sessions.clear();
        current = null;
        void refreshSaved();
  void refreshRecent();
        hideBanner();
        if (developerMode) await call('developer/setEnabled', { enabled: true });
        renderSidebar();
        renderMain();
      }
    });
    return;
  }
  if (n.method === 'app/openPending') {
    void openPending();
    return;
  }
  if (n.method === 'session/closed') {
    forgetClosedSession(p.session_id);
    return;
  }
  if (n.method === 'saved/changed') {
    void refreshSaved();
    void refreshImported();
    return;
  }
  if (n.method === 'localModels/pullProgress') {
    const prog = p as LocalModelPullProgress;
    if (prog.pull_id) {
      activePulls.set(prog.pull_id, prog);
      pullProgressListener?.(prog);
      if (prog.done && prog.ok) {
        void refreshLocalModels().then(() => {
          activePulls.delete(prog.pull_id);
          pullProgressListener?.(prog);
        });
      }
    }
    return;
  }
  if (n.method === 'session/updated' && p.session?.creator_session_id && !sessions.has(p.session.session_id)) {
    registerSession(p.session as SessionSnapshot);
  }
  const ui = typeof p.session_id === 'string' ? sessions.get(p.session_id) : p.session ? sessions.get(p.session.session_id) : undefined;
  if (!ui) return;
  switch (n.method) {
    case 'session/event':
      onEvent(ui, p as SessionEvent);
      break;
    case 'session/updated':
      ui.snap = p.session as SessionSnapshot;
      ui.side.setUnavailable(sideUnavailable(ui.snap));
      if (ui.snap.state !== 'idle' && !ui.editor?.sending) ui.editor?.cancel();
      updateEditButtons(ui);
      if (ui.snap.runtime.name === 'claude' && ui.snap.models_reported && ui.snap.models.length) {
        claudeModels = ui.snap.models;
      }
      ui.approvals = ui.snap.open_approvals.slice();
      if (ui.snap.state === 'idle' || ui.snap.state === 'ended') finishActivity(ui);
      else updateActivity(ui);
      void drainPromptQueue(ui);
      renderSidebar();
      if (ui.snap.session_id === current) renderUsageIndicator();
      if (ui.snap.session_id === current) {
        document.title = `${visibleText(sessionTitle(ui))} — Licode`;
        renderTitlebar(ui);
        renderApproval(ui);
        renderComposer(ui);
        renderDetails(ui);
      }
      break;
    case 'approval/requested':
      if (!ui.approvals.some((a) => a.request_id === p.approval.request_id)) ui.approvals.push(p.approval as Approval);
      updateActivity(ui);
      renderApproval(ui);
      renderSidebar();
      if (ui.snap.session_id === current) {
        renderComposer(ui);
        renderDetails(ui);
      }
      break;
    case 'approval/closed':
      ui.approvals = ui.approvals.filter((a) => a.request_id !== p.request_id);
      updateActivity(ui);
      renderApproval(ui);
      renderSidebar();
      if (ui.snap.session_id === current) {
        renderComposer(ui);
        renderDetails(ui);
      }
      break;
    case 'turn/finished':
      finishStream(ui);
      finishActivity(ui);
      ui.response?.classList.add('done');
      if (p.status === 'success' && ui.snap.runtime.name === 'codex' && ui.response?.querySelector('.msg-body')) {
        const input = ui.snap.session_id === current ? document.querySelector<HTMLTextAreaElement>('#composer-input') : null;
        if (!(input?.value ?? ui.draft)) ui.promptSuggestion = 'What would you do next?';
      }
      void refreshChanges(ui);
      void refreshUsage(ui.snap.runtime.name, true);

      void refreshContext(ui);
      if (p.status === 'interrupted') notice(ui, 'warn', 'Interrupted.');
      else if (p.status !== 'success') noticeTurnError(ui, p.error_message || 'The turn ended with an error.');
      break;
    case 'session/ended': {
      finishActivity(ui);
      ui.side.failPending(`${rt(ui)} stopped before answering`);
      ui.approvals = [];
      ui.response?.classList.add('done');
      const tail: string[] = Array.isArray(p.stderr_tail) ? p.stderr_tail : [];
      const restart = h('button', { class: 'small', onclick: () => void clearConversation(ui) }, 'Start a new conversation');
      notice(
        ui,
        p.exit_code === 0 ? 'info' : 'error',
        `${rt(ui)} stopped${p.during_startup ? ' during start-up' : ''} (exit ${p.exit_code})${p.message ? `: ${p.message}` : ''}`,
        tail.length ? h('pre', { class: 'stderr' }, visibleText(tail.join('\n'))) : null,
        h('div', null, restart),
      );
      break;
    }
    case 'session/rewound': {
      if (p.conversation !== ui.snap.conversation || !Number.isInteger(p.turn)) break;
      const bubble = ui.transcript.querySelector<HTMLElement>(`.msg.user[data-turn="${p.turn}"]`);
      if (bubble) {
        while (bubble.nextSibling) bubble.nextSibling.remove();
        bubble.remove();
      }
      const at = ui.events.findIndex((e) => e.type === 'turn_started' && e.turn === p.turn);
      ui.events.splice(at < 0 ? 0 : at);
      if (p.turn === 1) {
        ui.title = '';
        ui.snap.title = '';
      }
      ui.editor = undefined;
      ui.response = ui.stream = null;
      ui.responseText = [];
      ui.promptSuggestion = '';
      ui.side.reset();
      finishActivity(ui);
      break;
    }
    case 'session/cleared':
      ui.side.reset();
      ui.editor = undefined;
      ui.outgoing = [];
      ui.title = '';
      ui.snap.title = '';
      ui.promptSuggestion = '';
      renderSidebar();
      if (ui.snap.session_id === current) renderMain();
      finishActivity(ui);
      clear(ui.transcript);
      ui.stream = null;
      ui.response = null;
      ui.responseText = [];
      ui.approvals = [];
      ui.events = [];
      ui.turnErrors.clear();
      ui.usage = null;
      notice(ui, 'info', 'New conversation. The Session diff still compares with the start of this session.');
      break;
    case 'session/contextChanged':
      // The branch or the memory folder changed.
      void refreshContext(ui);
      break;
    case 'session/sideAnswer':
      ui.side.answer(String(p.request_id ?? ''), typeof p.text === 'string' ? p.text : undefined,
        typeof p.error === 'string' ? p.error : undefined);
      break;
    case 'session/controlFailed':
      notice(ui, 'error', `${rt(ui)} refused: ${String(p.message ?? '')}`);
      break;
    case 'session/usage': {
      const state = providerUsage[ui.snap.runtime.name];
      ui.usage = p.report as UsageReport;
      state.report = ui.usage;
      if (ui.snap.models.length) state.models = ui.snap.models;
      state.checkedAt = Date.now();
      state.error = undefined;
      updateUsageViews();
      break;
    }
  }
}

function showBanner(text: string, action?: string, onAction?: () => void): void {
  const b = $('#banner');
  clear(b);
  append(b, h('span', null, text), action && onAction ? h('button', { onclick: onAction }, action) : null);
  b.hidden = false;
}

function hideBanner(): void {
  $('#banner').hidden = true;
}

async function openPending(): Promise<void> {
  for (;;) {
    const dir = await bridge.initialDirectory();
    if (!dir) return;
    await openProject(dir);
  }
}

// ------------------------------------------------------------------ start

const titleBar = new TitleBar($('#titlebar'), bridge);

// The sidebar starts shown and the Session panel hidden on a fresh profile.
function panelShown(which: 'sidebar' | 'details'): boolean {
  return which === 'sidebar' ? !document.body.classList.contains('hide-sidebar') : document.body.classList.contains('show-details');
}

function togglePanel(which: 'sidebar' | 'details'): void {
  if (which === 'sidebar') {
    document.body.classList.toggle('hide-sidebar');
    closeUsagePopup();
    hideTooltip();
  }
  else document.body.classList.toggle('show-details');
  store(`licode.${which}Shown`, panelShown(which) ? '1' : '0');
  updatePanelButtons();
  // Files may have changed outside Licode while the panel was closed.
  const ui = current ? sessions.get(current) : undefined;
  if (which === 'details' && panelShown('details') && ui) {
    void refreshContext(ui);
    void refreshChanges(ui);
  }
}

function updatePanelButtons(): void {
  for (const which of ['sidebar', 'details'] as const) $(`#toggle-${which}`).setAttribute('aria-pressed', String(panelShown(which)));
}

async function setDeveloperMode(enabled: boolean): Promise<boolean> {
  const r = await call('developer/setEnabled', { enabled });
  if (r.ok) developerMode = enabled;
  const ui = current ? sessions.get(current) : undefined;
  if (ui) renderDetails(ui);
  return developerMode;
}

// Search: the open sessions, by title and folder.
function openSearch(): void {
  void showDialog<string | null>(
    'Search',
    (_body, close) => {
      const field = h('input', { type: 'search', class: 'search-field', 'aria-label': 'Search sessions' }) as HTMLInputElement;
      field.placeholder = 'Search sessions';
      const results = h('div', { class: 'search-results', role: 'listbox' });
      let matches: string[] = [];
      const fill = () => {
        clear(results);
        const q = field.value.trim().toLowerCase();
        matches = [];
        for (const [id, ui] of sessions) {
          const where = ui.snap.scratch ? 'Private chat' : ui.snap.project.launch_dir;
          if (q && !`${sessionTitle(ui)} ${where}`.toLowerCase().includes(q)) continue;
          matches.push(id);
          results.appendChild(
            h(
              'button',
              { class: `search-result${matches.length === 1 ? ' current' : ''}`, role: 'option', onclick: () => close(id) },
              h('span', null, visibleText(sessionTitle(ui))),
              h('span', { class: 'muted' }, visibleText(where)),
            ),
          );
        }
        if (!matches.length) results.appendChild(h('p', { class: 'muted small' }, sessions.size ? 'No session matches.' : 'No sessions yet.'));
      };
      field.addEventListener('input', fill);
      field.addEventListener('keydown', (e) => {
        if (e.key === 'Enter' && matches[0]) {
          e.preventDefault();
          close(matches[0]);
        }
      });
      fill();
      queueMicrotask(() => field.focus());
      return [field, results];
    },
    null,
    'search',
  ).then((id) => {
    if (id && sessions.has(id)) selectSession(id);
  });
}

function userMenu(anchor: HTMLElement): void {
  showMenu(anchor, [
    { label: 'Settings…', icon: 'gear', run: () => void openSettings() },
    { label: 'Usage limits…', icon: 'gauge', run: () => void openSettings('usage') },
    { separator: true, label: '' },
    { label: 'Developer mode', checked: developerMode, run: () => void setDeveloperMode(!developerMode) },
  ]);
}

// The panels' widths: dragged from their edges, kept between runs.
const PANEL_LIMITS = { sidebar: [220, 480], details: [260, 640] } as const;

function store(key: string, value?: string): string | null {
  try {
    if (value !== undefined) localStorage.setItem(key, value);
    return localStorage.getItem(key);
  } catch {
    return null; // Storage may be unavailable; the setting still applies for this run.
  }
}

function setPanelWidth(which: 'sidebar' | 'details', px: number, save = true): void {
  const [min, max] = PANEL_LIMITS[which];
  const w = Math.round(Math.max(min, Math.min(max, px)));
  document.documentElement.style.setProperty(`--${which}-width`, `${w}px`);
  if (save) store(`licode.${which}Width`, String(w));
}

function initPanelResize(which: 'sidebar' | 'details'): void {
  const saved = Number(store(`licode.${which}Width`));
  if (saved) setPanelWidth(which, saved, false);
  const handle = $(`#${which}-resizer`);
  // The sidebar grows to the right of its left edge; the Session panel to the left of its right edge.
  const widthAt = (x: number): number => {
    const r = $('#app').getBoundingClientRect();
    return which === 'sidebar' ? x - r.left : r.right - x;
  };
  handle.addEventListener('pointerdown', (e) => {
    if (e.button !== 0) return;
    e.preventDefault();
    handle.setPointerCapture(e.pointerId);
    document.body.classList.add('resizing');
    const move = (ev: PointerEvent) => setPanelWidth(which, widthAt(ev.clientX));
    const up = () => {
      document.body.classList.remove('resizing');
      handle.removeEventListener('pointermove', move);
      handle.removeEventListener('pointerup', up);
      handle.removeEventListener('pointercancel', up);
    };
    handle.addEventListener('pointermove', move);
    handle.addEventListener('pointerup', up);
    handle.addEventListener('pointercancel', up);
  });
  handle.addEventListener('keydown', (e) => {
    if (e.key !== 'ArrowLeft' && e.key !== 'ArrowRight') return;
    e.preventDefault();
    const now = $(`#${which}`).getBoundingClientRect().width;
    const grow = (e.key === 'ArrowRight') === (which === 'sidebar');
    setPanelWidth(which, now + (grow ? 16 : -16));
  });
}

function init(): void {
  bridge.onNotification(onNotification);
  initTooltips();
  void titleBar.start();
  $('#toggle-sidebar').append(icon('sidebar'));
  $('#toggle-details').append(icon('sliders'));
  $('#titlebar-new-chat').append(icon('compose'));
  $('#toggle-sidebar').addEventListener('click', () => togglePanel('sidebar'));
  $('#toggle-details').addEventListener('click', () => togglePanel('details'));
  $('#titlebar-new-chat').addEventListener('click', () => void newChat());
  $('#new-chat').append(icon('compose'), h('span', null, 'New chat'));
  $('#open-project').append(icon('folder'), h('span', null, 'Open project…'));
  $('#search-sessions').append(icon('search'), h('span', null, 'Search'));
  $('#user-menu').append(h('span', { class: 'avatar' }, icon('user')), h('span', { id: 'user-menu-label' }, greetingName || 'Settings'));
  $('#welcome-avatar').append(appIcon());
  $('#welcome-place').append(icon('folder'), h('span', null, 'Open project…'));
  $('#welcome-settings').append(icon('gear'), h('span', null, 'Settings…'));
  if (store('licode.sidebarShown') === '0') document.body.classList.add('hide-sidebar');
  if (store('licode.detailsShown') === '1') document.body.classList.add('show-details');
  updatePanelButtons();
  initPanelResize('sidebar');
  initPanelResize('details');
  initUsageIndicator();
  $('#open-project').addEventListener('click', () => void openProject());
  $('#welcome-place').addEventListener('click', () => void openProject(undefined, welcomeDraft(), {}, takeWelcomeAttachments()));
  $('#new-chat').addEventListener('click', () => void newChat());
  $('#search-sessions').addEventListener('click', () => openSearch());
  $('#user-menu').addEventListener('click', (e) => userMenu(e.currentTarget as HTMLElement));
  $('#welcome-settings').addEventListener('click', () => void openSettings());
  document.addEventListener('keydown', (e) => {
    if (e.key === 'Escape' && !e.ctrlKey && !e.altKey && !e.shiftKey && !e.metaKey && !dialogEl.open && menuEl.hidden && current) {
      const ui = sessions.get(current);
      if (ui && ui.snap.state === 'busy') {
        e.preventDefault();
        void interruptTurn(ui);
        return;
      }
    }
    if (e.ctrlKey && !e.altKey && e.key.toLowerCase() === 'b') {
      e.preventDefault();
      togglePanel(e.shiftKey ? 'details' : 'sidebar');
      return;
    }
    if (!e.ctrlKey || e.altKey || e.shiftKey) return;
    if (e.key === 'o') {
      e.preventDefault();
      void openProject();
    } else if (e.key === 'n') {
      e.preventDefault();
      void newChat();
    } else if (e.key === 'k') {
      e.preventDefault();
      openSearch();
    }
  });
  renderSidebar();
  renderMain();
  void refreshUserName();
  void refreshSaved();
  void refreshRecent();
  void refreshWelcome();
  void refreshCodex();
  void refreshImported();
  void openPending();
}

init();
