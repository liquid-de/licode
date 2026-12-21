// SPDX-License-Identifier: GPL-3.0-or-later
// SPDX-FileCopyrightText: 2026 Licode contributors

// The Electron main process. It holds no agent logic: it starts one
// `licode app-server`, shows the bundled web UI in a sandboxed renderer and
// passes the renderer's requests through after checking them.
//
// Hardening (docs/design.md, "Desktop app: Electron"):
//  - renderer: contextIsolation, sandbox, no Node integration, no webview,
//    no spellchecker downloads, an in-memory session;
//  - content: only the app's own files, served from licode://app/ with a
//    strict Content Security Policy; every other request is cancelled;
//  - navigation, redirects and new windows are blocked; http(s) links open
//    in the person's browser;
//  - only microphone permission is granted to the main app frame;
//  - one preload bridge with a fixed list of calls, each checked here.

import {
  app,
  BrowserWindow,
  clipboard,
  dialog,
  ipcMain,
  IpcMainInvokeEvent,
  Menu,
  nativeTheme,
  protocol,
  session as electronSession,
  Session,
  shell,
  WebContents,
} from 'electron';
import * as fs from 'node:fs';
import * as path from 'node:path';

import {
  AssistantImage,
  BridgeResult,
  DecorationInfo,
  FORWARDED_NOTIFICATIONS,
  MAX_COPY_CHARS,
  Notification,
  WINDOW_ACTIONS,
  WindowState,
} from '../shared/protocol';
import { AppServerClient } from './appserver';
import { readClipboardFiles } from './clipboardfiles';
import { prepareDictation, transcribeAudio } from './dictation';
import { readDecoration } from './decoration';
import { loadWindowState, trackWindowState } from './windowstate';
import { readUserDisplayName } from './user';
import { BridgeRejection, validateRequest } from './validate';

export const APP_ORIGIN = 'licode://app';
export const CONTENT_SECURITY_POLICY = [
  "default-src 'none'",
  "script-src 'self'",
  "style-src 'self'",
  "img-src 'self' data:",
  "font-src 'self'",
  "connect-src 'none'",
  "media-src 'none'",
  "object-src 'none'",
  "frame-src 'none'",
  "worker-src 'none'",
  "base-uri 'none'",
  "form-action 'none'",
  "frame-ancestors 'none'",
].join('; ');

const CONTENT_TYPES: Record<string, string> = {
  '.html': 'text/html; charset=utf-8',
  '.js': 'text/javascript; charset=utf-8',
  '.css': 'text/css; charset=utf-8',
  '.svg': 'image/svg+xml',
  '.png': 'image/png',
};

export interface DesktopOptions {
  rendererDir: string;
  preloadPath: string;
  serverPath: string;
  // Folders given on the command line, already absolute.
  initialDirectories: string[];
  // Overridable so tests never open a real browser.
  openExternal?: (url: string) => void;
  showWindow?: boolean;
  devTools?: boolean;
}

export function isSafeExternalUrl(url: string): boolean {
  try {
    const u = new URL(url);
    return (u.protocol === 'https:' || u.protocol === 'http:') && u.username === '' && u.password === '';
  } catch {
    return false;
  }
}

function isAppUrl(url: string): boolean {
  return url === APP_ORIGIN || url.startsWith(APP_ORIGIN + '/');
}

// Must run before the app is ready: every renderer sandboxed, and the
// app's own scheme registered.
export function prepareApp(): void {
  app.enableSandbox();
  protocol.registerSchemesAsPrivileged([
    { scheme: 'licode', privileges: { standard: true, secure: true, supportFetchAPI: false, corsEnabled: false } },
  ]);
}

export function directoryArgument(arg: string, cwd: string): string | null {
  if (!arg || arg.startsWith('-')) return null;
  const abs = path.resolve(cwd, arg);
  try {
    return fs.statSync(abs).isDirectory() ? fs.realpathSync(abs) : null;
  } catch {
    return null;
  }
}

export class Desktop {
  readonly options: DesktopOptions;
  window: BrowserWindow | null = null;
  server: AppServerClient | null = null;
  // Created in start(): Electron hands out sessions only once the app is ready.
  private uiSessionValue: Session | null = null;
  // What the window was created with, for the E18 check.
  webPreferences: Electron.WebPreferences | null = null;
  windowOptions: Electron.BrowserWindowConstructorOptions | null = null;
  readonly grantedDirectories = new Set<string>();
  private pendingDirectories: string[] = [];
  private developerMode = false;
  private quitting = false;
  private serverStopped: Promise<void> | null = null;
  private sessionConfirmation: { server: AppServerClient; id: string; abort: AbortController } | null = null;
  private decoration: DecorationInfo | null = null;
  private decorationKey = '';

  constructor(options: DesktopOptions) {
    // Electron needs absolute paths for the preload script.
    this.options = {
      ...options,
      rendererDir: path.resolve(options.rendererDir),
      preloadPath: path.resolve(options.preloadPath),
      serverPath: options.serverPath ? path.resolve(options.serverPath) : '',
    };
    for (const d of options.initialDirectories) this.grantDirectory(d);
    this.pendingDirectories = [...options.initialDirectories];
  }

  get uiSession(): Session {
    if (!this.uiSessionValue) {
      if (!app.isReady()) throw new Error('the UI session is available once the app is ready');
      // In memory only: no cache, cookies or storage on disk.
      this.uiSessionValue = electronSession.fromPartition('licode-ui', { cache: false });
    }
    return this.uiSessionValue;
  }

  grantDirectory(dir: string): void {
    this.grantedDirectories.add(dir);
  }

  // ------------------------------------------------------------ hardening

  private hardenSession(): void {
    const s = this.uiSession;
    s.setPermissionRequestHandler((wc, permission, callback, details) => {
      const media = details as Electron.MediaAccessPermissionRequest;
      callback(wc === this.window?.webContents && permission === 'media' && details.isMainFrame
        && isAppUrl(details.requestingUrl) && media.mediaTypes?.length === 1 && media.mediaTypes[0] === 'audio');
    });
    s.setPermissionCheckHandler((wc, permission, origin, details) =>
      wc === this.window?.webContents && permission === 'media' && details.isMainFrame
      && isAppUrl(origin) && details.mediaType === 'audio');
    s.setDevicePermissionHandler(() => false);
    s.setSpellCheckerEnabled(false);
    s.setSpellCheckerDictionaryDownloadURL('https://invalid.invalid/');
    // Only the app's own files; with DevTools on, their own pages too.
    s.webRequest.onBeforeRequest((details, callback) => {
      const ok = isAppUrl(details.url) || (this.options.devTools === true && details.url.startsWith('devtools://'));
      callback({ cancel: !ok });
    });
    s.protocol.handle('licode', (request) => this.serveAppFile(request.url));
  }

  // Serves a file from the renderer folder; nothing outside it.
  serveAppFile(url: string): Response {
    const notFound = () => new Response('not found', { status: 404, headers: { 'content-type': 'text/plain' } });
    let u: URL;
    try {
      u = new URL(url);
    } catch {
      return notFound();
    }
    if (u.protocol !== 'licode:' || u.host !== 'app') return notFound();
    let rel: string;
    try {
      rel = decodeURIComponent(u.pathname);
    } catch {
      return notFound();
    }
    if (rel === '/' || rel === '') rel = '/index.html';
    const root = path.resolve(this.options.rendererDir);
    const file = path.resolve(root, '.' + path.posix.normalize(rel));
    if (!file.startsWith(root + path.sep)) return notFound();
    const type = CONTENT_TYPES[path.extname(file)];
    if (!type) return notFound();
    let body: Buffer;
    try {
      const real = fs.realpathSync(file);
      if (!real.startsWith(fs.realpathSync(root) + path.sep)) return notFound();
      body = fs.readFileSync(real);
    } catch {
      return notFound();
    }
    return new Response(new Uint8Array(body), {
      status: 200,
      headers: {
        'content-type': type,
        'content-security-policy': CONTENT_SECURITY_POLICY,
        'x-content-type-options': 'nosniff',
        'cross-origin-opener-policy': 'same-origin',
        'cross-origin-resource-policy': 'same-origin',
        'referrer-policy': 'no-referrer',
      },
    });
  }

  private hardenContents(contents: WebContents): void {
    contents.on('will-navigate', (event) => event.preventDefault());
    contents.on('will-redirect', (event) => event.preventDefault());
    contents.on('will-attach-webview', (event) => event.preventDefault());
    contents.setWindowOpenHandler(({ url }) => {
      if (isSafeExternalUrl(url)) this.openExternal(url);
      return { action: 'deny' };
    });
  }

  private openExternal(url: string): void {
    if (!isSafeExternalUrl(url)) return;
    if (this.options.openExternal) this.options.openExternal(url);
    else void shell.openExternal(url);
  }

  // --------------------------------------------------------------- bridge

  private senderAllowed(event: IpcMainInvokeEvent): boolean {
    const w = this.window;
    if (!w || w.isDestroyed() || event.sender !== w.webContents) return false;
    const frame = event.senderFrame;
    return frame !== null && frame === w.webContents.mainFrame && isAppUrl(frame.url);
  }

  private registerBridge(): void {
    ipcMain.handle('licode:request', async (event, method: unknown, params: unknown): Promise<BridgeResult> => {
      if (!this.senderAllowed(event)) return { ok: false, error: { code: -32097, message: 'request refused' } };
      let checked;
      try {
        checked = validateRequest(method, params, this.grantedDirectories);
      } catch (e) {
        const message = e instanceof BridgeRejection ? e.message : 'invalid request';
        return { ok: false, error: { code: -32602, message } };
      }
      if (!this.server || !this.server.running)
        return { ok: false, error: { code: -32099, message: 'licode app-server is not running' } };
      const result = await this.server.request(checked.method, checked.params);
      if (result.ok && checked.method === 'saved/list' && checked.params.archived !== true) {
        // These folders were chosen in a previous app run and recorded by the server.
        for (const saved of result.result.sessions) {
          if (saved.directory_exists && typeof saved.directory === 'string') this.grantDirectory(saved.directory);
        }
      }
      if (result.ok && (checked.method === 'recent/list' || checked.method === 'recent/remove')) {
        for (const folder of result.result.folders) {
          if (folder.exists && typeof folder.path === 'string') this.grantDirectory(folder.path);
        }
      }
      if (result.ok && checked.method === 'developer/setEnabled') this.developerMode = checked.params.enabled === true;
      if (result.ok && (checked.method === 'config/read' || checked.method === 'config/write')) this.applyAppearance(result.result);
      return result;
    });
    // `startAt`: where the dialog opens (a resumed session's folder). The
    // folder still counts as chosen only once the person confirms it.
    ipcMain.handle('licode:chooseDirectory', async (event, startAt: unknown) => {
      if (!this.senderAllowed(event) || !this.window) return null;
      const defaultPath = typeof startAt === 'string' && startAt.startsWith('/') && startAt.length <= 4096 && !startAt.includes('\0') ? startAt : undefined;
      const r = await dialog.showOpenDialog(this.window, {
        title: 'Open Project Folder',
        properties: ['openDirectory'],
        ...(defaultPath ? { defaultPath } : {}),
      });
      if (r.canceled || r.filePaths.length === 0) return null;
      const dir = directoryArgument(r.filePaths[0]!, '/');
      if (dir) this.grantDirectory(dir);
      return dir;
    });
    ipcMain.handle('licode:saveImage', async (event, sessionId: unknown, imageId: unknown): Promise<BridgeResult> => {
      const window = this.window;
      if (!this.senderAllowed(event) || !window || !window.isFocused() || !this.server?.running)
        return { ok: false, error: { code: -32097, message: 'Save image request refused' } };
      try {
        const { method, params } = validateRequest('session/readImage', { session_id: sessionId, id: imageId }, this.grantedDirectories);
        const result = await this.server.request(method, params) as BridgeResult<AssistantImage>;
        if (!result.ok) return result;
        const extensions = new Map([
          ['image/png', 'png'], ['image/jpeg', 'jpg'], ['image/gif', 'gif'], ['image/webp', 'webp'], ['image/svg+xml', 'svg'],
        ]);
        const extension = extensions.get(result.result.media_type);
        if (!extension || window.isDestroyed()) throw new Error();
        const choice = await dialog.showSaveDialog(window, {
          title: 'Save Image',
          defaultPath: `image.${extension}`,
          filters: [{ name: 'Image', extensions: [extension] }],
        });
        if (!choice.canceled && choice.filePath)
          await fs.promises.writeFile(choice.filePath, Buffer.from(result.result.data, 'base64'));
        return { ok: true, result: {} };
      } catch {
        return { ok: false, error: { code: -32097, message: 'Could not save the image' } };
      }
    });
    ipcMain.handle('licode:initialDirectory', (event) => {
      if (!this.senderAllowed(event)) return null;
      return this.pendingDirectories.shift() ?? null;
    });
    ipcMain.handle('licode:openExternal', (event, url: unknown) => {
      if (!this.senderAllowed(event) || typeof url !== 'string' || !isSafeExternalUrl(url)) return false;
      this.openExternal(url);
      return true;
    });
    ipcMain.handle('licode:prepareDictation', (event) => {
      if (!this.senderAllowed(event)) throw new Error('Dictation request refused.');
      return prepareDictation();
    });
    ipcMain.handle('licode:transcribeAudio', (event, audio: unknown) => {
      if (!this.senderAllowed(event)) throw new Error('Dictation request refused.');
      return transcribeAudio(audio);
    });
    ipcMain.handle('licode:userName', (event) => {
      if (!this.senderAllowed(event)) return null;
      return readUserDisplayName();
    });
    ipcMain.handle('licode:copyText', async (event, text: unknown) => {
      if (!this.senderAllowed(event) || typeof text !== 'string' || text.length > MAX_COPY_CHARS) return false;
      await clipboard.writeText(text);
      return true;
    });
    // Only while the window has focus: a paste is the person's own action.
    ipcMain.handle('licode:clipboardFiles', async (event) => {
      if (!this.senderAllowed(event) || !this.window?.isFocused()) return [];
      const files = await readClipboardFiles();
      return this.senderAllowed(event) && this.window?.isFocused() ? files : [];
    });
    ipcMain.handle('licode:decoration', (event) => {
      if (!this.senderAllowed(event)) return null;
      return this.currentDecoration();
    });
    ipcMain.handle('licode:windowState', (event) => {
      if (!this.senderAllowed(event)) return null;
      return this.windowState();
    });
    ipcMain.handle('licode:windowControl', (event, action: unknown) => {
      const w = this.window;
      if (!this.senderAllowed(event) || !w || typeof action !== 'string') return false;
      if (!(WINDOW_ACTIONS as readonly string[]).includes(action)) return false;
      if (action === 'close') w.close();
      else if (action === 'minimize') w.minimize();
      else if (w.isMaximized()) w.unmaximize();
      else w.maximize();
      return true;
    });
    ipcMain.handle('licode:reconnect', async (event): Promise<BridgeResult> => {
      if (!this.senderAllowed(event)) return { ok: false, error: { code: -32097, message: 'request refused' } };
      if (this.server?.running) return { ok: true, result: { developer_mode: this.developerMode } };
      return this.startServer();
    });
  }

  // Light, dark or the desktop's choice (settings.json desktopAppearance):
  // the page's prefers-color-scheme, and so its colours and the decoration's
  // variant, follow Electron's theme source.
  private applyAppearance(config: unknown): void {
    const a = (config as { appearance?: unknown } | null)?.appearance;
    nativeTheme.themeSource = a === 'light' || a === 'dark' ? a : 'system';
  }

  private currentDecoration(): DecorationInfo {
    this.decoration = readDecoration();
    this.decorationKey = JSON.stringify(this.decoration);
    return this.decoration;
  }

  windowState(): WindowState {
    const w = this.window;
    return {
      focused: !!w && !w.isDestroyed() && w.isFocused(),
      maximized: !!w && !w.isDestroyed() && w.isMaximized(),
      fullscreen: !!w && !w.isDestroyed() && w.isFullScreen(),
    };
  }

  private sendWindowState(): void {
    this.forward({ method: 'window/state', params: this.windowState() as unknown as Record<string, unknown> });
  }

  // The decoration settings may change while the app runs: look again when
  // the window gets focus, which follows a visit to System Settings.
  private recheckDecoration(): void {
    if (!this.decoration) return;
    const before = this.decorationKey;
    const now = this.currentDecoration();
    if (this.decorationKey !== before) this.forward({ method: 'window/decoration', params: now as unknown as Record<string, unknown> });
  }

  private forward(n: Notification): void {
    if (!FORWARDED_NOTIFICATIONS.includes(n.method)) return;
    const w = this.window;
    if (w && !w.isDestroyed()) w.webContents.send('licode:notification', n);
  }

  private async confirmSessionChange(server: AppServerClient, n: Notification): Promise<void> {
    const p = n.params;
    if (!p || typeof p.request_id !== 'string' || (p.action !== 'close' && p.action !== 'delete')) return;
    const id = p.request_id;
    const w = this.window;
    if (this.server !== server || this.quitting || !w || w.isDestroyed()) {
      await server.request('session/answerConfirmation', { request_id: id, approved: false });
      return;
    }

    const confirmation = { server, id, abort: new AbortController() };
    this.sessionConfirmation = confirmation;
    const deleting = p.action === 'delete';
    const safeText = (value: unknown) => typeof value === 'string' ? value.replace(/[\x00-\x1f\x7f\u202a-\u202e\u2066-\u2069]/g, ' ') : '';
    const detail = [
      `Requested by session ${safeText(p.source_id)}`,
      `Target ${safeText(p.target_id)}`,
      safeText(p.title),
      safeText(p.directory),
      deleting
        ? 'This removes the saved history and runtime transcript and closes any linked session.'
        : 'This stops any running turn in the target session and keeps its saved history.',
    ].filter(Boolean).join('\n');
    let approved = false;
    try {
      const { response } = await dialog.showMessageBox(w, {
        type: 'warning',
        message: deleting ? 'Delete saved session?' : 'Close session?',
        detail,
        buttons: ['Cancel', deleting ? 'Delete session' : 'Close session'],
        defaultId: 0,
        cancelId: 0,
        signal: confirmation.abort.signal,
      });
      approved = response === 1;
    } catch (e) {
      console.error('Could not show session confirmation', e);
    }
    if (this.sessionConfirmation !== confirmation) return;
    this.sessionConfirmation = null;
    const result = await server.request('session/answerConfirmation', { request_id: id, approved });
    if (!approved || this.server !== server || this.quitting || w.isDestroyed()) return;
    const error = result.ok
      ? result.result.runtime_copy_removed === false && result.result.error
      : result.error.message;
    if (typeof error === 'string' && error) {
      await dialog.showMessageBox(w, { type: 'error', message: 'Session change could not be completed', detail: safeText(error) });
    }
  }

  private dismissSessionConfirmation(server: AppServerClient, id?: unknown): void {
    const confirmation = this.sessionConfirmation;
    if (confirmation?.server !== server || (id !== undefined && confirmation.id !== id)) return;
    this.sessionConfirmation = null;
    confirmation.abort.abort();
  }

  // --------------------------------------------------------------- server

  async startServer(): Promise<BridgeResult> {
    const server = new AppServerClient(this.options.serverPath);
    this.server = server;
    server.on('notification', (n: Notification) => {
      if (n.method === 'session/confirmationRequested') {
        void this.confirmSessionChange(server, n).catch((e) => console.error('Session confirmation failed', e));
      } else if (n.method === 'session/confirmationCancelled') {
        this.dismissSessionConfirmation(server, n.params?.request_id);
      } else {
        this.forward(n);
      }
    });
    server.on('exit', (info: { code: number | null; signal: string | null; expected: boolean; stderr: string[] }) => {
      this.dismissSessionConfirmation(server);
      if (this.server === server && !info.expected && !this.quitting)
        this.forward({ method: 'server/exited', params: { code: info.code, signal: info.signal, stderr: info.stderr } });
    });
    server.start();
    const init = await server.initialize(this.developerMode);
    if (!init.ok) return init;
    const config = await server.request('config/read', {});
    if (config.ok) this.applyAppearance(config.result);
    return { ok: true, result: { developer_mode: this.developerMode } };
  }

  // Stops the server and, through it, every runtime. Safe to call twice.
  stopServer(): Promise<void> {
    if (!this.serverStopped) this.serverStopped = this.server ? this.server.stop() : Promise.resolve();
    return this.serverStopped;
  }

  // --------------------------------------------------------------- window

  async start(): Promise<void> {
    Menu.setApplicationMenu(null);
    this.hardenSession();
    app.on('web-contents-created', (_e, contents) => this.hardenContents(contents));
    this.registerBridge();
    await this.startServer();

    const webPreferences: Electron.WebPreferences = {
      session: this.uiSession,
      preload: this.options.preloadPath,
      contextIsolation: true,
      sandbox: true,
      nodeIntegration: false,
      nodeIntegrationInWorker: false,
      nodeIntegrationInSubFrames: false,
      webviewTag: false,
      webSecurity: true,
      allowRunningInsecureContent: false,
      experimentalFeatures: false,
      navigateOnDragDrop: false,
      spellcheck: false,
      safeDialogs: true,
      devTools: this.options.devTools === true,
    };
    this.webPreferences = webPreferences;
    const saved = loadWindowState();
    const iconPath = path.join(__dirname, 'icon.png');
    const windowOptions: Electron.BrowserWindowConstructorOptions = {
      width: saved.width,
      height: saved.height,
      ...(saved.x !== undefined && saved.y !== undefined ? { x: saved.x, y: saved.y } : {}),
      minWidth: 720,
      minHeight: 480,
      show: false,
      title: 'Licode',
      ...(fs.existsSync(iconPath) ? { icon: iconPath } : {}),
      backgroundColor: '#00000000',
      autoHideMenuBar: true,
      // The title bar is the app's own (renderer/titlebar.ts), with the KDE
      // decoration's buttons.
      frame: false,
      webPreferences,
    };
    this.windowOptions = windowOptions;
    const win = new BrowserWindow(windowOptions);
    this.window = win;
    trackWindowState(win, saved);
    for (const e of ['focus', 'blur', 'maximize', 'unmaximize', 'enter-full-screen', 'leave-full-screen'] as const)
      win.on(e as 'focus', () => this.sendWindowState());
    win.on('focus', () => this.recheckDecoration());
    if (this.options.showWindow !== false) win.once('ready-to-show', () => win.show());
    win.on('closed', () => {
      this.window = null;
    });
    await win.loadURL(APP_ORIGIN + '/index.html');
  }

  // A second `licode-desktop DIR` while this one runs.
  openFromSecondInstance(argv: string[], cwd: string): void {
    for (const arg of argv) {
      const dir = directoryArgument(arg, cwd);
      if (dir) {
        this.grantDirectory(dir);
        this.pendingDirectories.push(dir);
      }
    }
    if (this.window) {
      if (this.window.isMinimized()) this.window.restore();
      this.window.focus();
    }
    // The renderer collects the folders with initialDirectory().
    this.forward({ method: 'app/openPending', params: {} });
  }

  // Wires the app's lifetime to the server's.
  installLifetime(): void {
    app.on('window-all-closed', () => app.quit());
    app.on('will-quit', (event) => {
      if (this.quitting && this.server && !this.server.running) return;
      event.preventDefault();
      if (this.quitting) return;
      this.quitting = true;
      void this.stopServer().finally(() => app.exit(0));
    });
    process.on('exit', () => this.server?.killNow());
    for (const sig of ['SIGTERM', 'SIGINT', 'SIGHUP'] as const) process.on(sig, () => app.quit());
  }
}
