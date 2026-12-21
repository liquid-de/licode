// SPDX-License-Identifier: GPL-3.0-or-later
// SPDX-FileCopyrightText: 2026 Licode contributors

// Types for `licode app-server` protocol version 1 (docs/app-server.md),
// shared by the main process and the renderer. The server is the authority:
// these types only describe what it sends.

export const APP_SERVER_PROTOCOL_VERSION = 1;

export interface RpcError {
  code: number;
  message: string;
  data?: {
    exit_code?: number;
    kind?: string;
    message?: string;
    sources?: ProjectSource[];
    trust?: TrustInfo;
    [key: string]: unknown;
  };
}

// What the bridge returns for every request: never a thrown error, so the
// renderer always sees the server's code, kind and message.
export type BridgeResult<T = any> = { ok: true; result: T } | { ok: false; error: RpcError };

export interface ProjectSource {
  path: string;
  kind: string;
  executable: boolean;
}

export interface TrustInfo {
  required: boolean;
  options: string[];
  trust_project_available: boolean;
  trust_project_unavailable_reason: string;
}

export interface ModeInfo {
  mode: string;
  title: string;
  available: boolean;
  reason: string;
}

export interface ModelInfo {
  value: string;
  resolved_model: string;
  display_name: string;
  description: string;
  is_default?: boolean;
  supports_effort: boolean;
  supported_efforts: string[];
  legacy?: boolean;
}

export interface ApprovalOption {
  key: string;
  label: string;
  decision: 'allow' | 'deny' | 'allow_and_switch_mode';
  mode?: string;
}

export interface Approval {
  request_id: string;
  tool_use_id: string;
  tool: string;
  description: string;
  decision_reason: string;
  input: Record<string, unknown>;
  requires_user_interaction: boolean;
  options: ApprovalOption[];
  other_suggestions: string[];
}

export type SessionState = 'starting' | 'idle' | 'busy' | 'interrupting' | 'ended';

export interface PromptCommand {
  name: string;
  description: string;
  argument_hint?: string;
}

export interface SessionSnapshot {
  session_id: string;
  parent_session_id?: string | null;
  creator_session_id?: string | null;
  label: string;
  scratch: boolean;
  trusted: boolean;
  project: { launch_dir: string; git_root: string };
  sources: ProjectSource[];
  runtime: { name: RuntimeName; version: string; version_status: VersionStatus; session_id?: string };
  // "RUNTIME:ID" of an imported session this one continues.
  resumed_from?: string | null;
  saved_id?: string | null;
  // The saved session's title: a generated name, or the first prompt line.
  title?: string;
  conversation: number;
  state: SessionState;
  mode: string;
  modes: ModeInfo[];
  model: string;
  models: ModelInfo[];
  models_reported: boolean;
  commands?: PromptCommand[];
  effort: string | null;
  supported_efforts: string[];
  open_approvals: Approval[];
  turn_count: number;
  can_rewind: boolean;
  rewind_turns: number[];
  working_tree_available: boolean;
  working_tree_unavailable_reason: string;
  capture_notes: string[];
  ended: { exit_code: number; message: string } | null;
}

// A canonical event (the `licode -p --output-format stream-json` schema)
// plus the session it belongs to.
export interface SessionEvent {
  schema: number;
  seq: number;
  type: string;
  session_id: string;
  trigger?: 'manual' | 'auto'; // compaction
  tokens_before?: number;
  tokens_after?: number;
  [key: string]: unknown;
}

export type EditPromptParams = {
  session_id: string;
  conversation: number;
  turn: number;
  text: string;
  attachments?: PromptAttachment[];
};

// Events include only summaries. Edits must resend the original contents.
export interface PromptAttachment {
  type: 'image' | 'text';
  name: string;
  media_type?: string;
  data?: string;
  text?: string;
}

export interface AttachmentSummary {
  type: 'image' | 'text';
  name: string;
  media_type?: string;
  bytes: number;
}

// The server's limits (docs/app-server.md, turn/start), checked again by the
// main process before a request leaves the app.
export const ATTACHMENT_LIMITS = {
  count: 10,
  imageBase64Chars: 5 * 1024 * 1024,
  textChars: 512 * 1024,
  totalChars: 8 * 1024 * 1024,
  imageTypes: ['image/png', 'image/jpeg', 'image/gif', 'image/webp'],
} as const;

// The server's limits for `session/sideQuestion` (`/btw`).
export const SIDE_QUESTION_LIMITS = {
  questionChars: 32 * 1024,
  responseChars: 256 * 1024,
  history: 50,
} as const;

// `session/sideAnswer`: the answer to a side question, or why there is none.
export interface SideAnswer {
  session_id: string;
  request_id: string;
  text?: string;
  error?: string;
}

// A file copied in a file manager, read by the main process for a paste.
export interface ClipboardFile {
  name: string;
  data: Uint8Array;
}
export const MAX_CLIPBOARD_FILE_BYTES = 32 * 1024 * 1024;

export interface DiffHunk {
  old_start: number;
  old_count: number;
  new_start: number;
  new_count: number;
  lines: [string, string][];
}

export interface DiffFile {
  path: string;
  status: string;
  section: string;
  old_size: number;
  new_size: number;
  binary: boolean;
  note: string;
  complete: boolean;
  added: number | null;
  removed: number | null;
  old_missing_newline: boolean;
  new_missing_newline: boolean;
  hunks: DiffHunk[];
}

export interface DiffView {
  name: string;
  available: boolean;
  unavailable_reason: string;
  incomplete: boolean;
  notes: string[];
  added: number | null;
  removed: number | null;
  files: DiffFile[];
}

// The session panel (`context/get` and friends, docs/app-server.md).
export type ContextStatus = 'active' | 'inactive' | 'unverified' | 'missing';

export interface ContextFile {
  id: string;
  section: 'instructions' | 'memory';
  scope: 'user' | 'project';
  runtime: string;
  kind: 'instructions' | 'rules' | 'memory';
  display: string;
  exists: boolean;
  status: ContextStatus;
  reason: string;
  size: number;
  title: string;
  description: string;
  deletable: boolean;
}

export interface ConnectorInfo {
  name: string;
  transport: string;
  scope: 'user' | 'local' | 'project';
  source: string;
  status: 'inactive' | 'active';
  reason: string;
}

export interface SessionContextInfo {
  session_id: string;
  environment: {
    runtime: { name: string; title: string; version: string };
    profile: string | null;
    launch: string;
    scratch: boolean;
    folder: string;
    folder_display: string;
    git: { root_display: string; state: 'branch' | 'detached' | 'unknown'; branch: string; detached_at: string } | null;
  };
  instructions: ContextFile[];
  can_add_user_instructions: boolean;
  memory: { folder_display: string; exists: boolean; status: string; reason: string; entries: ContextFile[] };
  connectors: { servers: ConnectorInfo[]; notes: string[] };
}

export interface ContextFileContent {
  file: ContextFile;
  content: string;
  sha256: string;
  redacted: boolean;
  editable: boolean;
  not_editable_reason: string;
}

export interface ContextPreview {
  file: ContextFile;
  creates: boolean;
  unchanged: boolean;
  complete: boolean;
  added: number | null;
  removed: number | null;
  hunks: DiffHunk[];
  trust_unchanged: boolean;
}

export type Appearance = 'system' | 'light' | 'dark';

export interface UserConfig {
  directory: string;
  allow_bypass_permissions: boolean;
  diff_max_file_bytes: number;
  diff_max_total_bytes: number;
  claude_path: string;
  appearance: Appearance;
  user_name?: string;
  share_system_prompt: boolean;
  shared_system_prompt: string;
  claude_system_prompt: string;
  codex_system_prompt: string;
  gemini_system_prompt: string;
  local_system_prompt: string;
  session_naming?: boolean;
  session_naming_prompt?: string;
  gemini_api_key_set: boolean;
  gemini_api_key_in_config: boolean;
  gemini_base_url: string;
  gemini_default_model: string;
  image_provider: 'gpt' | 'gemini';
  image_provider_fallback: boolean;
  local_backend: 'ollama' | 'open-webui';
  ollama_url: string;
  open_webui_url: string;
  open_webui_api_key_set: boolean;
  open_terminal_path: string;
  open_terminal_url: string;
  open_terminal_api_key_set: boolean;
  // Model id ("*" = every local model) -> params; unset keys use the provider default.
  local_model_params: Record<string, LocalModelParams>;
  problems: { file: string; message: string }[];
  warnings: string[];
}

// Advanced params for local models (see licode-core/local/modelparams.h).
export interface LocalModelParams {
  think?: boolean;
  reasoning_effort?: 'low' | 'medium' | 'high';
  temperature?: number;    // 0..2
  top_p?: number;          // 0..1
  top_k?: number;          // integer 0..1000
  min_p?: number;          // 0..1
  repeat_penalty?: number; // 0..2
  num_ctx?: number;        // integer 256..1048576
  max_tokens?: number;     // integer 1..1048576
  seed?: number;           // integer
  stop?: string[];         // 1..8 strings, each 1..64 chars
}

export interface RuntimeCheck {
  runtime: string;
  tested_versions: string[];
  found: boolean;
  path?: string;
  endpoint?: string;
  source?: string;
  override_error?: string;
  version?: string;
  version_error?: string;
  tested?: boolean;
  version_status?: VersionStatus;
  auth?: { logged_in: boolean | null; auth_method: string; api_provider?: string; error: string };
  // Models offered by the runtime (Codex, Gemini, Local).
  models?: ModelInfo[];
  models_reported?: boolean;
  backend?: string;
  open_terminal_available?: boolean;
  open_terminal_path?: string;
}

export interface LocalInstalledModel {
  name: string;
  size_bytes: number;
  parameter_size: string;
  quantization: string;
  family: string;
  modified_at: string;
  supports_tools: boolean;
  supports_vision: boolean;
}

export interface LocalCatalogModel {
  name: string;
  display_name: string;
  family: string;
  parameter_size: string;
  download_size: string;
  category: string;
  description: string;
  supports_tools: boolean;
  supports_vision: boolean;
}

export interface LocalModelsListResult {
  backend: string;
  reachable: boolean;
  error: string;
  open_terminal_available: boolean;
  open_terminal_path: string;
  installed: LocalInstalledModel[];
  catalog: LocalCatalogModel[];
}

export interface LocalModelPullResult {
  pull_id: string;
  model: string;
}

export interface LocalModelPullProgress {
  pull_id: string;
  model: string;
  status: string;
  completed: number;
  total: number;
  percent: number;
  done: boolean;
  ok: boolean;
  error: string;
}

export interface NativeSkill {
  slug: string;
  name: string;
  description: string;
  content: string;
  enabled: boolean;
  source: string;
}

export interface NativeCommand {
  name: string;
  title: string;
  description: string;
  content: string;
  argument_hint: string;
  source: string;
}

export interface OpenWebUiSkillCandidate extends NativeSkill {
  conflict: boolean;
}

export interface OpenWebUiCommandCandidate extends NativeCommand {
  conflict: boolean;
}

export interface OpenWebUiImportPreview {
  skills: OpenWebUiSkillCandidate[];
  commands: OpenWebUiCommandCandidate[];
  warnings: string[];
}

export interface OpenWebUiImportApplyResult {
  imported_skills: number;
  imported_commands: number;
  skipped: number;
}

export type RuntimeName = 'claude' | 'codex' | 'gemini' | 'local';
export type VersionStatus = 'verified' | 'unverified' | 'refused';

// A session from the user's own Claude Code or Codex history (import/list),
// read only and redacted by the server.
export interface ImportedSession {
  runtime: RuntimeName;
  id: string;
  ref: string;
  project: string;
  project_exists: boolean;
  title: string;
  started_at: string;
  updated_at: string;
  messages: number;
  runtime_version: string;
  model: string;
}

export interface ImportedTranscript {
  session: ImportedSession;
  entries: { role: 'user' | 'assistant' | 'tool'; text: string; tool?: string; timestamp: string }[];
  truncated: boolean;
}

export interface UsageReport {
  subscription_type: string;
  rate_limits_available: boolean;
  rate_limits_unavailable_reason: string;
  limits: {
    kind: string;
    group: string;
    scope: string;
    used_percent: number;
    precise: boolean;
    severity: string;
    resets_at: string;
    active: boolean;
    bucket_id?: string;
    bucket_name?: string;
    model?: string;
    window_minutes?: number;
  }[];
  credits?: { balance: string; unlimited: boolean; has_credits: boolean };
  session_cost_usd: number | null;
  session_duration_ms: number;
  session_api_duration_ms: number;
  extra_usage?: {
    enabled: boolean;
    spend_limit_reached: boolean;
    used_amount: number | null;
    limit_amount: number | null;
    used_percent: number | null;
    currency: string;
    disabled_reason: string;
  };
}

export interface Notification {
  method: string;
  params: any;
}

// The calls the preload bridge exposes to the renderer: a fixed list.
export interface AssistantImage {
  id: string;
  caption: string;
  media_type: string;
  data: string;
}

export interface LicodeBridge {
  saveImage(sessionId: string, imageId: string): Promise<BridgeResult>;
  request<T = any>(method: string, params?: Record<string, unknown>): Promise<BridgeResult<T>>;
  onNotification(callback: (n: Notification) => void): () => void;
  chooseDirectory(startAt?: string): Promise<string | null>;
  initialDirectory(): Promise<string | null>;
  openExternal(url: string): Promise<boolean>;
  reconnect(): Promise<BridgeResult<{ developer_mode: boolean }>>;
  decoration(): Promise<DecorationInfo>;
  windowState(): Promise<WindowState>;
  windowControl(action: WindowAction): Promise<boolean>;
  // Puts text on the clipboard (at most MAX_COPY_CHARS characters).
  copyText(text: string): Promise<boolean>;
  // Files copied in a file manager (the clipboard's file URLs), for a paste.
  clipboardFiles(): Promise<ClipboardFile[]>;
  prepareDictation(): Promise<void>;
  transcribeAudio(audio: Uint8Array): Promise<string>;
  // Sanitized display name for the current OS user, for welcome greetings.
  userName(): Promise<string | null>;
}

export const MAX_COPY_CHARS = 1024 * 1024;

// The KDE title bar the window copies (src/main/decoration.ts).
export interface DecorationVariant {
  theme: string;
  // close, minimize, maximize, restore and decoration: the theme's SVG text.
  svgs: Record<string, string>;
  metrics: AuroraeMetrics;
}

// An Aurorae theme's [Layout] and [General] values, in pixels, with Aurorae's
// defaults for what the theme leaves out.
export interface AuroraeMetrics {
  title_edge: { top: number; bottom: number; left: number; right: number };
  title_edge_maximized: { top: number; bottom: number; left: number; right: number };
  title_border_left: number;
  title_border_right: number;
  title_height: number;
  button_height: number;
  button_widths: { close: number; minimize: number; maximize: number };
  button_spacing: number;
  button_margin_top: number;
  button_margin_top_maximized: number;
  // The shadow around the window that the decoration's SVG includes.
  padding_top: number;
  active_text_color: string;
  inactive_text_color: string;
  title_alignment: 'left' | 'center' | 'right';
}

// A KDE colour scheme's colours the app uses, as CSS colours.
export interface Palette {
  scheme: string;
  bg: string; // View background: the conversation
  sidebar: string; // Window background: the side panels
  panel: string; // Button background: controls, cards, the composer
  code_bg: string; // View alternate background
  text: string;
  muted: string;
  accent: string; // Selection background
  accent_text: string;
  link: string;
  danger: string;
  warn: string;
  ok: string;
}

// KDE's window title font (kdeglobals [WM] activeFont).
export interface TitleFont {
  family: string;
  size_pt: number;
  weight: number;
  italic: boolean;
}

export interface DecorationInfo {
  library: string;
  configured_theme: string;
  // X close, I minimize, A maximize, in kwinrc's order.
  buttons_left: string;
  buttons_right: string;
  size_factor: number;
  title_font: TitleFont | null;
  // KDE's general font (kdeglobals [General] font), for the whole app.
  ui_font: TitleFont | null;
  // KDE's fixed-width font (kdeglobals [General] fixed), for code.
  mono_font: TitleFont | null;
  // The KDE colour scheme for each mode, as the app's colours.
  colors: { dark: Palette | null; light: Palette | null };
  dark: DecorationVariant | null;
  light: DecorationVariant | null;
}

export interface WindowState {
  focused: boolean;
  maximized: boolean;
  fullscreen: boolean;
}

export const WINDOW_ACTIONS = ['close', 'minimize', 'toggleMaximize'] as const;
export type WindowAction = (typeof WINDOW_ACTIONS)[number];

// Notifications the main process forwards to the renderer.
export const FORWARDED_NOTIFICATIONS: readonly string[] = [
  'session/event',
  'session/updated',
  'session/ended',
  'session/closed',
  'session/cleared',
  'session/rewound',
  'session/controlFailed',
  'session/usage',
  'session/sideAnswer',
  'session/contextChanged',
  'approval/requested',
  'approval/closed',
  'turn/finished',
  'saved/changed',
  'localModels/pullProgress',
  // Sent by the main process itself: the server stopped unexpectedly, or a
  // second `licode-desktop DIR` asked to open folders.
  'server/exited',
  'app/openPending',
  // The window's focus or maximized state changed, or the KDE decoration did.
  'window/state',
  'window/decoration',
];
