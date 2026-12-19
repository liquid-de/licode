// SPDX-License-Identifier: GPL-3.0-or-later
// SPDX-FileCopyrightText: 2026 Licode contributors

// E18: checks the Electron hardening of licode-desktop in a real Electron,
// against a real `licode app-server` and the fake claude:
//  - sandboxed renderer: context isolation, sandbox, no Node, no webview;
//  - Content Security Policy: no eval, no inline script, no network;
//  - only the app's own files (no traversal out of the renderer folder);
//  - navigation and new windows blocked, http(s) links handed to the
//    browser (a stub here), permissions denied;
//  - the preload bridge: a fixed list of calls, unknown methods and
//    parameters refused, project folders only when chosen;
//  - the session panel: Environment with the branch, Instructions with
//    their status and Add, Memory edit and delete behind a confirmation,
//    Connectors shown inactive and view-only, Outputs with Show more, and
//    saves that show a diff first;
//  - the app-server and its runtime stop with the app.
//
// Run by tests/run-e18.sh with E18_APP_DIR (the built app), E18_PROJECT
// (a project folder with the fake claude configured) and LICODE_APP_SERVER.
// Prints one JSON line per check; exits 0 when all pass.

import { app, BrowserWindow, clipboard, webContents } from 'electron';
import * as fs from 'node:fs';
import * as path from 'node:path';

import { Desktop, prepareApp } from '../src/main/desktop';

const appDir = process.env.E18_APP_DIR ?? '';
const project = process.env.E18_PROJECT ?? '';
const serverPath = process.env.LICODE_APP_SERVER ?? '';

app.setPath('userData', path.join(process.env.E18_SCRATCH ?? '/tmp', 'electron-user-data'));
prepareApp();

const results: { check: string; ok: boolean; detail?: unknown }[] = [];
function check(name: string, ok: boolean, detail?: unknown): void {
  results.push({ check: name, ok, detail });
  process.stdout.write(JSON.stringify({ check: name, ok, detail }) + '\n');
}

const sleep = (ms: number) => new Promise((r) => setTimeout(r, ms));

async function waitFor(pred: () => boolean | Promise<boolean>, ms: number): Promise<boolean> {
  const end = Date.now() + ms;
  while (Date.now() < end) {
    if (await pred()) return true;
    await sleep(100);
  }
  return pred();
}

function processesIn(dir: string): number[] {
  const out: number[] = [];
  const real = fs.realpathSync(dir);
  for (const e of fs.readdirSync('/proc')) {
    if (!/^\d+$/.test(e) || Number(e) === process.pid) continue;
    try {
      if (fs.readlinkSync(`/proc/${e}/cwd`) !== real) continue;
      const stat = fs.readFileSync(`/proc/${e}/stat`, 'utf8');
      if (stat.slice(stat.lastIndexOf(')') + 2, stat.lastIndexOf(')') + 3) === 'Z') continue;
      out.push(Number(e));
    } catch {
      // gone or not ours
    }
  }
  return out;
}

function alive(pid: number | undefined): boolean {
  if (!pid) return false;
  try {
    process.kill(pid, 0);
    const stat = fs.readFileSync(`/proc/${pid}/stat`, 'utf8');
    return stat.slice(stat.lastIndexOf(')') + 2, stat.lastIndexOf(')') + 3) !== 'Z';
  } catch {
    return false;
  }
}

// Built before the app is ready, as src/main/index.ts does.
const opened: string[] = [];
const desktop = new Desktop({
  rendererDir: path.join(appDir, 'renderer'),
  preloadPath: path.join(appDir, 'preload.js'),
  serverPath,
  initialDirectories: [fs.realpathSync(project)],
  openExternal: (url) => opened.push(url),
  showWindow: false,
});

async function main(): Promise<void> {
  await desktop.start();
  const win = desktop.window!;
  const wc = win.webContents;
  const js = <T = unknown>(code: string): Promise<T> => wc.executeJavaScript(code, true) as Promise<T>;

  // --- renderer isolation
  const prefs = desktop.webPreferences ?? {};
  check('web-preferences', prefs.contextIsolation === true && prefs.sandbox === true && prefs.nodeIntegration === false &&
    prefs.nodeIntegrationInSubFrames === false && prefs.webviewTag === false && prefs.webSecurity !== false, prefs);
  // The renderer process runs under Chromium's seccomp-bpf sandbox.
  const rpid = wc.getOSProcessId();
  let status = '';
  let cmdline = '';
  try {
    status = fs.readFileSync(`/proc/${rpid}/status`, 'utf8');
    cmdline = fs.readFileSync(`/proc/${rpid}/cmdline`, 'utf8').split('\0').join(' ');
  } catch {
    // reported below
  }
  const seccomp = /^Seccomp:\s*(\d)/m.exec(status)?.[1];
  check('renderer-os-sandbox', seccomp === '2' && !cmdline.includes('--no-sandbox'), { seccomp, noSandbox: cmdline.includes('--no-sandbox') });
  const globals = await js<string[]>(
    `[typeof require, typeof process, typeof module, typeof Buffer, typeof window.licode, Object.keys(window.licode).sort().join(',')]`,
  );
  check('renderer-has-no-node', globals[0] === 'undefined' && globals[1] === 'undefined' && globals[2] === 'undefined' && globals[3] === 'undefined', globals);
  check('bridge-is-fixed-list', globals[4] === 'object' && globals[5] === 'chooseDirectory,copyText,decoration,initialDirectory,onNotification,openExternal,reconnect,request,windowControl,windowState', globals[5]);
  const frozen = await js<boolean>(`(() => { try { window.licode.request = () => 1; } catch {} return Object.isFrozen(window.licode); })()`);
  check('bridge-is-frozen', frozen);

  // --- Content Security Policy
  const index = desktop.serveAppFile('licode://app/index.html');
  const csp = index.headers.get('content-security-policy') ?? '';
  check('csp-header', csp.includes("default-src 'none'") && csp.includes("script-src 'self'") && !csp.includes('unsafe'), csp);
  const evalResult = await js<string>(`(() => { try { return String(eval('1+1')); } catch (e) { return 'blocked'; } })()`);
  check('csp-blocks-eval', evalResult === 'blocked', evalResult);
  const inline = await js<string>(`new Promise((resolve) => {
    window.__e18 = 'blocked';
    const s = document.createElement('script');
    s.textContent = "window.__e18 = 'ran'";
    document.head.appendChild(s);
    setTimeout(() => resolve(window.__e18), 200);
  })`);
  check('csp-blocks-inline-script', inline === 'blocked', inline);
  const fetched = await js<string>(`fetch('https://example.com/').then(() => 'fetched', () => 'blocked')`);
  check('no-network', fetched === 'blocked', fetched);
  const img = await js<string>(`new Promise((resolve) => {
    const i = new Image();
    i.onload = () => resolve('loaded');
    i.onerror = () => resolve('blocked');
    i.src = 'https://example.com/x.png';
    setTimeout(() => resolve('blocked'), 3000);
  })`);
  check('no-remote-images', img === 'blocked', img);

  // --- only the app's own files
  const traversal = [
    'licode://app/../../../../etc/passwd',
    'licode://app/%2e%2e/%2e%2e/%2e%2e/etc/passwd',
    'licode://app/..%2f..%2f..%2fetc%2fpasswd',
    'licode://app/../main.js',
    'licode://other/index.html',
  ].map((u) => desktop.serveAppFile(u).status);
  check('no-files-outside-renderer', traversal.every((s) => s === 404), traversal);

  // --- navigation, new windows, webviews, permissions
  const before = webContents.getAllWebContents().length;
  await js(`location.href = 'https://example.com/'`);
  await sleep(500);
  check('navigation-blocked', wc.getURL() === 'licode://app/index.html', wc.getURL());
  await js(`location.href = 'licode://app/index.html#x'`).catch(() => undefined);
  const opened1 = await js<boolean>(`window.open('https://example.com/docs') === null`);
  const opened2 = await js<boolean>(`window.open('file:///etc/passwd') === null`);
  await sleep(300);
  check('new-windows-blocked', opened1 && opened2 && BrowserWindow.getAllWindows().length === 1, BrowserWindow.getAllWindows().length);
  check('links-open-in-browser', opened.length === 1 && opened[0] === 'https://example.com/docs', opened);
  await js(`document.body.appendChild(document.createElement('webview'))`);
  await sleep(300);
  check('no-webview', webContents.getAllWebContents().length === before, webContents.getAllWebContents().length);
  const notif = await js<string>(`Notification.requestPermission()`);
  check('permissions-denied', notif === 'denied', notif);
  const media = await js<string>(
    `navigator.mediaDevices ? navigator.mediaDevices.getUserMedia({audio: true}).then(() => 'granted', () => 'denied') : Promise.resolve('denied')`,
  );
  check('media-denied', media === 'denied', media);

  // --- the bridge: only listed methods and parameters
  const req = (method: string, params: unknown) =>
    js<{ ok: boolean; error?: { code: number; message: string }; result?: any }>(
      `window.licode.request(${JSON.stringify(method)}, ${JSON.stringify(params)})`,
    );
  const refused = await Promise.all([
    req('initialize', { protocol_version: 1 }),
    req('shutdown', {}),
    req('session/list', { extra: 1 }),
    req('session/start', { directory: '/' }),
    req('session/start', {}),
    req('turn/start', { session_id: 's1', text: 5 }),
    req('approval/answer', { session_id: 's1', request_id: 'x', decision: 'always' }),
    req('config/write', { claude_path: { toString: 1 } }),
  ]);
  check('bridge-refuses-unlisted', refused.every((r) => r.ok === false && r.error?.code === -32602), refused.map((r) => r.error?.message));
  const cfg = await req('config/read', {});
  check('bridge-passes-listed', cfg.ok === true, cfg.error);

  // --- title bar: no system frame; the KDE decoration's buttons, from its
  // Aurorae theme, in kwinrc's order (XM left, IA right; M is not offered).
  check('window-frameless', desktop.windowOptions?.frame === false, desktop.windowOptions?.frame);
  type Buttons = { left: string[]; right: string[]; sources: string[]; srcs: string[] };
  let buttons: Buttons | null = null;
  await waitFor(async () => {
    const b = await js<{ left: string[]; right: string[]; sources: string[]; srcs: string[] }>(`(() => {
      const list = (sel) => [...document.querySelectorAll(sel + ' .window-button')];
      const all = list('#titlebar');
      return { left: list('.titlebar-buttons.left').map((b) => b.getAttribute('aria-label')),
               right: list('.titlebar-buttons.right').map((b) => b.getAttribute('aria-label')),
               sources: all.map((b) => b.dataset.source),
               srcs: all.map((b) => b.querySelector('img').getAttribute('src').slice(0, 26)) };
    })()`);
    buttons = b;
    return b.sources.length === 3 && b.sources.every((s) => s === 'theme');
  }, 5000);
  const tb = buttons as Buttons | null;
  check('titlebar-kde-buttons', !!tb && tb.left.join() === 'Close' && tb.right.join() === 'Minimize,Maximize' &&
    tb.sources.every((s) => s === 'theme') && tb.srcs.every((s) => s.startsWith('data:image/svg+xml')), tb);
  const themeIsolated = await js<{ ran: boolean; svgs: number; region: string }>(`({ ran: window.licodeThemeScriptRan === true,
    svgs: document.querySelectorAll('svg:not(.icon)').length,
    region: getComputedStyle(document.getElementById('titlebar')).getPropertyValue('-webkit-app-region') || getComputedStyle(document.getElementById('titlebar')).getPropertyValue('app-region') })`);
  // The layout from the theme's rc (tests/fixtures/aurorae/LicodeTest):
  // buttons 18 × 17, 4 px apart, centred in a bar 8 px taller than Aurorae's
  // 6 + max(14, 17) + 7, with the space above them also beside them at both
  // ends: round((30 + 8 - 17) / 2) = 11, at least TitleEdgeLeft/Right (11, 9);
  // the caption after the left group plus TitleBorderLeft.
  const geometry = await js<Record<string, number[] | string | number>>(`(() => {
    const r = (el) => { const b = el.getBoundingClientRect(); return [Math.round(b.left), Math.round(b.top), Math.round(b.width), Math.round(b.height)]; };
    const bar = document.getElementById('titlebar');
    const b = [...bar.querySelectorAll('.window-button')];
    return { bar: r(bar), close: r(b[0]), minimize: r(b[1]), maximize: r(b[2]), barWidth: bar.clientWidth,
             start: getComputedStyle(bar).getPropertyValue('--tb-start').trim(), end: getComputedStyle(bar).getPropertyValue('--tb-end').trim(),
             tools: r(bar.querySelector('.titlebar-tools.start')),
             colour: getComputedStyle(bar.querySelector('.titlebar-title')).color };
  })()`);
  const W = geometry.barWidth as number;
  check('titlebar-aurorae-geometry',
    String(geometry.bar) === `0,0,${W},39` && String(geometry.close) === '11,11,18,17' &&
    String(geometry.minimize) === `${W - 11 - 18 - 4 - 18},11,18,17` && String(geometry.maximize) === `${W - 11 - 18},11,18,17` &&
    // The app's own title bar content starts after the left group plus
    // TitleBorderLeft and ends before the right group plus TitleBorderRight.
    geometry.start === `${11 + 18 + 4}px` && geometry.end === `${11 + 18 + 4 + 18 + 4}px` && (geometry.tools as number[])[0] >= 11 + 18 + 4 &&
    // ActiveTextColor or InactiveTextColor: a headless window may have no focus.
    geometry.colour === (win.isFocused() ? 'rgb(10, 20, 30)' : 'rgb(90, 90, 90)'), geometry);
  // The bar's colours come from the theme's frame: decoration-top below its
  // shadow, then decoration-center (which lies outside the SVG's own size).
  const near = (a: number[], b: number[]) => a.every((v, i) => Math.abs(v - b[i]!) <= 3);
  let top: number[] = [];
  let centre: number[] = [];
  await waitFor(async () => {
    const shot = await wc.capturePage({ x: 0, y: 0, width: 200, height: 30 });
    const bmp = shot.toBitmap();
    const sw = shot.getSize().width;
    const sh = shot.getSize().height;
    const px = (x: number, y: number) => {
      const i = (Math.round((y * sh) / 30) * sw + Math.round((x * sw) / 200)) * 4;
      return [bmp[i + 2]!, bmp[i + 1]!, bmp[i]!];
    };
    top = px(150, 4);
    centre = px(150, 24);
    return near(top, [0x65, 0x43, 0x21]) && near(centre, [0x12, 0x34, 0x56]);
  }, 3000);
  check('titlebar-theme-colours', near(top, [0x65, 0x43, 0x21]) && near(centre, [0x12, 0x34, 0x56]), { top, centre });
  check('titlebar-theme-svg-inert', !themeIsolated.ran && themeIsolated.svgs === 0, themeIsolated);
  check('titlebar-drags-window', themeIsolated.region === 'drag', themeIsolated.region);
  // The app's colours: the KDE colour scheme for the mode in use, which the
  // appearance setting picks (system by default).
  const appearance = async (value: string) => {
    const r = await req('config/write', { appearance: value });
    let colours: { scheme?: string; bg?: string; link?: string; theme?: string } = {};
    await waitFor(async () => {
      colours = await js(`({ scheme: document.documentElement.dataset.colorScheme, bg: getComputedStyle(document.body).backgroundColor,
        link: getComputedStyle(document.documentElement).getPropertyValue('--link').trim(), theme: document.getElementById('titlebar').dataset.theme })`);
      return colours.scheme === `LicodeTest${value === 'dark' ? 'Dark' : 'Light'}` && colours.theme === `LicodeTest-${value === 'dark' ? 'Dark' : 'Light'}`;
    }, 3000);
    return { ok: r.ok, appearance: r.result?.appearance, ...colours };
  };
  const dark = await appearance('dark');
  check('appearance-dark', dark.ok && dark.appearance === 'dark' && dark.bg === 'rgb(30, 20, 10)' && dark.link === 'rgb(1, 2, 3)' &&
    dark.scheme === 'LicodeTestDark' && dark.theme === 'LicodeTest-Dark', dark);
  const light = await appearance('light');
  check('appearance-light', light.ok && light.bg === 'rgb(250, 240, 230)' && light.scheme === 'LicodeTestLight' && light.theme === 'LicodeTest-Light', light);
  // Fonts: SF Pro and SF Mono first, then the system's (no KDE fonts here).
  const fonts = await js<string[]>(`[getComputedStyle(document.body).fontFamily, getComputedStyle(document.querySelector('code, pre') ?? document.body.appendChild(document.createElement('code'))).fontFamily]`);
  check('fonts-sf-first', fonts[0]!.startsWith('"SF Pro Text", "SF Pro", "SF Pro Display", system-ui') && fonts[1]!.startsWith('"SF Mono", ui-monospace'), fonts);
  const bad = await req('config/write', { appearance: 'sepia' });
  check('appearance-validated', !bad.ok && bad.error?.code === -32602, bad.error);
  await req('config/write', { appearance: 'system' });
  const controls = await js<unknown[]>(`Promise.all([window.licode.windowControl('bogus'), window.licode.windowControl({}), window.licode.windowControl('toggleMaximize')])`);
  check('window-controls-validated', controls[0] === false && controls[1] === false && controls[2] === true, controls);
  const maximized = await waitFor(() => win.isMaximized(), 3000);
  const restoreLabel = await waitFor(async () => (await js<string>(`document.querySelector('.window-button.maximize')?.getAttribute('aria-label') ?? ''`)) === 'Restore', 3000);
  check('window-maximize-follows', maximized && restoreLabel, { maximized: win.isMaximized(), restoreLabel });
  await js(`window.licode.windowControl('toggleMaximize')`);
  // The folder given on the command line: the UI opens it by itself
  // (no project configuration, so no trust prompt) and starts a session.
  const real = fs.realpathSync(project);
  const opened2nd = await waitFor(async () => {
    const r = await req('session/list', {});
    return r.ok && r.result.sessions.some((s: any) => s.project.launch_dir === real);
  }, 15000);
  check('opens-command-line-folder', opened2nd, opened2nd ? undefined : await js(`[document.querySelector('#dialog').open, document.querySelector('#dialog').textContent, document.body.innerText.slice(0, 400)]`));
  const pending = await js<string | null>(`window.licode.initialDirectory()`);
  check('folder-handed-out-once', pending === null, pending);
  const runtimeUp = await waitFor(() => processesIn(project).length > 0, 10000);
  const serverPid = desktop.server?.pid;
  check('runtime-running', runtimeUp && alive(serverPid), { server: serverPid, runtime: processesIn(project) });
  // The layout: an empty chat puts the composer in the middle of the
  // conversation area, and the Controls panel starts hidden.
  await waitFor(async () => js<boolean>(`document.querySelector('.composer-status')?.textContent.includes('Ready') ?? false`), 10000);
  const empty = await js<{ empty: boolean; transcript: string; offset: number; composer: boolean }>(`(() => {
    const main = document.getElementById('main').getBoundingClientRect();
    const box = document.querySelector('#composer .composer-box')?.getBoundingClientRect();
    return { empty: document.body.classList.contains('empty-chat'), composer: !!box,
             transcript: getComputedStyle(document.querySelector('.transcript')).display,
             offset: box ? Math.round((box.top + box.height / 2 - (main.top + main.height / 2)) / main.height * 100) : 999 };
  })()`);
  check('empty-chat-centred', empty.empty && empty.composer && empty.transcript === 'none' && Math.abs(empty.offset) < 20, empty);
  const panel = async () => js<{ shown: boolean; visibility: string; pressed: string | null }>(`({ shown: document.body.classList.contains('show-details'),
    visibility: getComputedStyle(document.getElementById('details')).visibility, pressed: document.getElementById('toggle-details').getAttribute('aria-pressed') })`);
  const panelBefore = await panel();
  await js(`document.getElementById('toggle-details').click()`);
  const panelOpen = await panel();
  await js(`document.getElementById('toggle-details').click()`);
  check('controls-hidden-by-default', !panelBefore.shown && panelBefore.visibility === 'hidden' && panelBefore.pressed === 'false' &&
    panelOpen.shown && panelOpen.visibility === 'visible' && panelOpen.pressed === 'true', { panelBefore, panelOpen });
  // The model picker in the title bar: a menu of the models Claude Code
  // offers, the one in use checked; model icons are images, never markup.
  const picker = await js<{ open: boolean; heading: string; items: number; checked: number; icon: string; svgs: number }>(`(() => {
    document.querySelector('#titlebar .model-button').click();
    const menu = document.getElementById('menu');
    return { open: !menu.hidden, heading: menu.querySelector('.menu-heading')?.textContent ?? '',
             items: menu.querySelectorAll('[role="menuitemcheckbox"]').length, checked: menu.querySelectorAll('[aria-checked="true"]').length,
             icon: (document.querySelector('#titlebar .model-button img.model-icon')?.getAttribute('src') ?? '').slice(0, 18),
             svgs: document.querySelectorAll('svg:not(.icon)').length };
  })()`);
  await js(`document.dispatchEvent(new KeyboardEvent('keydown', { key: 'Escape' }))`);
  check('model-picker-menu', picker.open && picker.heading === 'Model' && picker.items >= 2 && picker.checked >= 1 &&
    picker.icon === 'data:image/svg+xml' && picker.svgs === 0, picker);

  // --- the session panel
  const home = process.env.E18_HOME ?? '';
  const memoryDir = process.env.E18_MEMORY ?? '';
  const q = (code: string) => js<any>(code);
  await js(`document.getElementById('toggle-details').click()`);
  const sectionsOk = await waitFor(async () => q(`(() => {
    const t = (s) => document.querySelector('#details [data-section="' + s + '"]')?.textContent ?? '';
    return t('environment').includes('main') && t('instructions').includes('commits.md') && t('memory').includes('tabs');
  })()`), 10000);
  const panelText = await q(`(() => {
    const t = (s) => document.querySelector('#details [data-section="' + s + '"]')?.textContent ?? '';
    return { sections: [...document.querySelectorAll('#details [data-section]')].map((e) => e.dataset.section),
             environment: t('environment'), instructions: t('instructions'), memory: t('memory'),
             title: document.querySelector('#details h2')?.textContent,
             add: !!document.querySelector('#details [data-section="instructions"] .heading-action') };
  })()`);
  check('panel-sections', sectionsOk && panelText.title === 'Session' &&
    panelText.sections.join() === 'environment,instructions,memory,connectors,outputs' &&
    panelText.environment.includes('Claude Code') && panelText.environment.includes('Restricted launch'), panelText);
  check('panel-instruction-status', panelText.instructions.includes('~/.claude/rules/commits.md') && panelText.instructions.includes('Unverified') && panelText.add, panelText.instructions);

  // Branch: a checkout elsewhere shows up without a reload.
  fs.writeFileSync(path.join(project, '.git', 'HEAD.new'), 'ref: refs/heads/topic/e18\n');
  fs.renameSync(path.join(project, '.git', 'HEAD.new'), path.join(project, '.git', 'HEAD'));
  const branchFollows = await waitFor(async () => q(`document.querySelector('#details [data-section="environment"]').textContent.includes('topic/e18')`), 8000);
  check('panel-branch-follows', branchFollows, await q(`document.querySelector('#details [data-section="environment"]').textContent`));

  // Screenshots of the panel in both modes, when asked for.
  const shots = process.env.E18_SCREENSHOTS ?? '';
  if (shots) win.setContentSize(1180, 1400);
  const screenshot = async (name: string) => {
    if (!shots) return;
    await sleep(300);
    const img = await wc.capturePage();
    fs.mkdirSync(shots, { recursive: true });
    fs.writeFileSync(path.join(shots, name), img.toPNG());
  };

  // Add: a new ~/.claude/CLAUDE.md, saved only after the diff was shown.
  const userFile = path.join(home, '.claude', 'CLAUDE.md');
  await js(`document.querySelector('#details [data-section="instructions"] .heading-action').click()`);
  await waitFor(async () => q(`document.getElementById('dialog').open && !!document.querySelector('#dialog .ctx-editor')`), 5000);
  await js(`(() => { const t = document.querySelector('#dialog .ctx-editor'); t.value = 'Answer briefly.\\n'; t.dispatchEvent(new Event('input')); })()`);
  await js(`[...document.querySelectorAll('#dialog .ctx-footer button')].find((b) => b.textContent.startsWith('Review')).click()`);
  const reviewed = await waitFor(async () => q(`!!document.querySelector('#dialog .diff-file .add')`), 5000);
  const notYet = !fs.existsSync(userFile);
  await screenshot('session-panel-review-light.png');
  await js(`document.querySelector('#dialog .ctx-save').click()`);
  const created = await waitFor(() => fs.existsSync(userFile) && fs.readFileSync(userFile, 'utf8') === 'Answer briefly.\n', 5000);
  const addGone = await waitFor(async () => q(`!document.querySelector('#details [data-section="instructions"] .heading-action') && !document.getElementById('dialog').open`), 5000);
  check('panel-add-user-instructions', reviewed && notYet && created && addGone, { reviewed, notYet, created, addGone, mode: created ? (fs.statSync(userFile).mode & 0o777).toString(8) : '' });

  // Memory: delete only after a confirmation.
  const oldNote = path.join(memoryDir, 'old.md');
  await js(`[...document.querySelectorAll('#details [data-section="memory"] .detail-button')].find((b) => b.textContent.includes('old-note')).click()`);
  await waitFor(async () => q(`!!document.querySelector('#dialog .ctx-delete')`), 5000);
  const editorText = await q(`document.querySelector('#dialog .ctx-editor').value`);
  await js(`document.querySelector('#dialog .ctx-delete').click()`);
  const askedFirst = fs.existsSync(oldNote) && (await q(`!!document.querySelector('#dialog .ctx-confirm-delete')`));
  await js(`document.querySelector('#dialog .ctx-confirm-delete').click()`);
  const deleted = await waitFor(() => !fs.existsSync(oldNote), 5000);
  const listGone = await waitFor(async () => q(`!document.querySelector('#details [data-section="memory"]').textContent.includes('old-note')`), 5000);
  check('panel-memory-delete-confirmed', editorText.includes('Old.') && askedFirst && deleted && listGone && fs.existsSync(path.join(memoryDir, 'tabs.md')), { editorText, askedFirst, deleted, listGone });

  // Connectors: shown inactive with the reason, nothing to switch on.
  await js(`document.querySelector('#details [data-section="connectors"] .detail-button').click()`);
  const connectors = await q(`(() => { const s = document.querySelector('#details [data-section="connectors"]');
    return { text: s.textContent, buttons: s.querySelectorAll('button').length, inputs: s.querySelectorAll('input').length }; })()`);
  check('panel-connectors-view-only', connectors.text.includes('tracker') && connectors.text.includes('Inactive') &&
    connectors.text.includes('strict-mcp-config') && connectors.buttons === 1 && connectors.inputs === 0 &&
    !connectors.text.includes('e18secret') && !connectors.text.includes('example.invalid'), connectors);

  // Outputs: files this session changed, five at first, each opening its diff.
  for (let i = 1; i <= 7; i++) fs.writeFileSync(path.join(project, `out-${i}.txt`), `line ${i}\n`);
  await js(`document.getElementById('toggle-details').click(); document.getElementById('toggle-details').click()`);
  await waitFor(async () => q(`document.querySelectorAll('#details [data-section="outputs"] .detail-button[title^="Open the diff"]').length === 5`), 8000);
  const before5 = await q(`[document.querySelectorAll('#details [data-section="outputs"] .detail-button[title^="Open the diff"]').length, document.querySelector('#details .show-more')?.textContent ?? '']`);
  await screenshot('session-panel-light.png');
  await js(`document.querySelector('#details .show-more').click()`);
  const after = await q(`document.querySelectorAll('#details [data-section="outputs"] .detail-button[title^="Open the diff"]').length`);
  await js(`document.querySelector('#details [data-section="outputs"] .detail-button[title="Open the diff of out-3.txt"]').click()`);
  const diffOpen = await waitFor(async () => q(`document.querySelector('#dialog details.diff-file[data-path="out-3.txt"]')?.open === true`), 5000);
  await js(`document.getElementById('dialog').close()`);
  check('panel-outputs-show-more', before5[0] === 5 && before5[1] === 'Show more (2)' && after === 7 && diffOpen, { before5, after, diffOpen });

  if (shots) {
    await req('config/write', { appearance: 'dark' });
    await sleep(500);
    await screenshot('session-panel-dark.png');
    await js(`[...document.querySelectorAll('#details [data-section="memory"] .detail-button')].find((b) => b.textContent.includes('tabs')).click()`);
    await waitFor(async () => q(`!!document.querySelector('#dialog .ctx-editor')`), 5000);
    await screenshot('session-panel-editor-dark.png');
    await js(`document.getElementById('dialog').close()`);
    await req('config/write', { appearance: 'system' });
  }

  // The bridge: files by id only, a save needs the hash it was read with.
  const sid = (await req('session/list', {})).result.sessions[0].session_id;
  const panelRefused = await Promise.all([
    req('context/write', { session_id: sid, id: 'memory/tabs.md', content: 'x' }),
    req('context/write', { session_id: sid, id: 'memory/tabs.md', content: 'x', base_sha256: '', path: '/etc/passwd' }),
    req('context/read', { session_id: sid, path: path.join(home, '.claude.json') }),
    req('context/delete', { session_id: sid, id: 'memory/tabs.md', base_sha256: 'x'.repeat(65) }),
  ]);
  const unlisted = await req('context/read', { session_id: sid, id: 'user/.credentials.json' });
  check('panel-bridge-validated', panelRefused.every((r) => !r.ok && r.error?.code === -32602) && !unlisted.ok && unlisted.error?.code === -32003,
    [...panelRefused, unlisted].map((r) => r.error?.message));

  // Copy goes through the bridge, with a size limit.
  const tooLong = await js<boolean>(`window.licode.copyText('x'.repeat(1024 * 1024 + 1))`);
  const copied = await js<boolean>(`window.licode.copyText('licode-e18-copy')`);
  const clip = await clipboard.readText();
  check('copy-to-clipboard', copied && !tooLong && clip === 'licode-e18-copy', { copied, tooLong, clip: clip.slice(0, 40) });
  const t0 = Date.now();
  await desktop.stopServer();
  const stopped = await waitFor(() => !alive(serverPid) && processesIn(project).length === 0, 8000);
  check('stops-with-app', stopped, { ms: Date.now() - t0, server: alive(serverPid), runtime: processesIn(project) });

  const failed = results.filter((r) => !r.ok).length;
  process.stdout.write(JSON.stringify({ summary: { passed: results.length - failed, failed } }) + '\n');
  app.exit(failed ? 1 : 0);
}

app.whenReady().then(() =>
  main().catch((e) => {
    process.stdout.write(JSON.stringify({ check: 'exception', ok: false, detail: String(e?.stack ?? e) }) + '\n');
    app.exit(1);
  }),
);
