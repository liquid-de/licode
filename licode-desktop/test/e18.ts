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

import { app, BrowserWindow, clipboard, ClipboardItem, dialog, ipcMain, webContents } from 'electron';
import { execFile } from 'node:child_process';
import * as fs from 'node:fs';
import { createHash } from 'node:crypto';
import * as path from 'node:path';
import { pathToFileURL } from 'node:url';
import { promisify } from 'node:util';

import { Desktop, prepareApp } from '../src/main/desktop';
import { cacheWhisperModel } from '../src/main/whispermodel';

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
app.commandLine.appendSwitch('use-fake-device-for-media-stream');
// An optional real transcription check uses whisper.cpp's samples/jfk.wav.
const realDictationAudio = process.env.E18_DICTATION_AUDIO;
if (realDictationAudio) app.commandLine.appendSwitch('use-file-for-fake-audio-capture', realDictationAudio);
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
  // Test downloads without contacting the model host or requiring Whisper.
  const modelDir = fs.mkdtempSync(path.join(process.env.E18_SCRATCH!, 'model-test-'));
  const model = path.join(modelDir, 'ggml-base.bin');
  const modelBytes = 'test model';
  const modelHash = createHash('sha256').update(modelBytes).digest('hex');
  const badDownload = await cacheWhisperModel(model, async () => new Response('corrupt'), modelHash).then(() => false, () => true);
  check('dictation-model-rejects-corruption', badDownload && fs.readdirSync(modelDir).length === 0);
  const downloaded = await cacheWhisperModel(model, async () => new Response(modelBytes), modelHash);
  check('dictation-model-download', downloaded === model && fs.readFileSync(model, 'utf8') === modelBytes);
  const cached = await cacheWhisperModel(model, async () => { throw new Error('Unexpected network request'); }, modelHash);
  check('dictation-model-offline-cache', cached === model);
  fs.rmSync(modelDir, { recursive: true, force: true });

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
  check('bridge-is-fixed-list', globals[4] === 'object' && globals[5] === 'chooseDirectory,clipboardFiles,copyText,decoration,initialDirectory,onNotification,openExternal,prepareDictation,reconnect,request,saveImage,transcribeAudio,userName,windowControl,windowState', globals[5]);
  const frozen = await js<boolean>(`(() => { try { window.licode.request = () => 1; } catch {} return Object.isFrozen(window.licode); })()`);
  check('bridge-is-frozen', frozen);
  // Profile name prompt: when no name is saved in the profile, Licode asks
  // for one and uses it in the welcome greeting.
  const promptOpened = await waitFor(async () => js<boolean>(`!!document.querySelector('#dialog[open] #profile-name-prompt')`), 5000);
  if (promptOpened) {
    await js(`(() => {
      const input = document.querySelector('#profile-name-prompt');
      input.value = 'Mara';
      document.querySelector('#dialog button.primary').click();
    })()`);
  }
  const greetingReady = await waitFor(async () => {
    const title = await js<string>(`document.getElementById('welcome-title')?.textContent ?? ''`);
    return title.includes('Mara');
  }, 5000);
  const savedCfg = await js<any>(`window.licode.request('config/read', {})`);
  const welcomeTitle = await js<string>(`document.getElementById('welcome-title')?.textContent ?? ''`);
  check('welcome-greeting-personalized',
    promptOpened && greetingReady && savedCfg.ok && savedCfg.result?.user_name === 'Mara',
    { promptOpened, savedName: savedCfg.ok ? savedCfg.result?.user_name : null, welcomeTitle });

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
    `navigator.mediaDevices ? navigator.mediaDevices.getUserMedia({audio: true}).then((stream) => { stream.getTracks().forEach((track) => track.stop()); return 'granted'; }, () => 'denied') : Promise.resolve('denied')`,
  );
  check('microphone-allowed', media === 'granted', media);
  const camera = await js<string>(`navigator.mediaDevices.getUserMedia({video: true}).then((stream) => { stream.getTracks().forEach((track) => track.stop()); return 'granted'; }, () => 'denied')`);
  check('camera-denied', camera === 'denied', camera);
  const invalidAudio = await js<boolean>(`window.licode.transcribeAudio(new Uint8Array()).then(() => false, () => true)`);
  check('invalid-dictation-rejected', invalidAudio);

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
    req('session/answerConfirmation', { request_id: 'x', approved: true }),
    req('config/write', { claude_path: { toString: 1 } }),
    // Attachments: data only, never a path; known picture types; a limit.
    req('turn/start', { session_id: 's1', text: 'x', attachments: [{ type: 'text', name: 'a', text: 'x', path: '/etc/passwd' }] }),
    req('turn/start', { session_id: 's1', text: 'x', attachments: [{ type: 'file', path: '/etc/passwd' }] }),
    req('turn/start', { session_id: 's1', text: 'x', attachments: [{ type: 'image', media_type: 'image/svg+xml', data: 'AAAA' }] }),
    req('turn/start', { session_id: 's1', text: 'x', attachments: [{ type: 'image', media_type: 'image/png', data: 'not base64!' }] }),
    req('turn/start', { session_id: 's1', text: 'x', attachments: Array.from({ length: 11 }, () => ({ type: 'text', text: 'x' })) }),
    req('turn/start', { session_id: 's1', text: 'x', attachments: [{ type: 'text', text: 'x'.repeat(512 * 1024 + 1) }] }),
  ]);
  check('bridge-refuses-unlisted', refused.every((r) => r.ok === false && r.error?.code === -32602), refused.map((r) => r.error?.message));
  const cfg = await req('config/read', {});
  check('bridge-passes-listed', cfg.ok === true, cfg.error);
  await js(`document.getElementById('welcome-settings').click()`);
  const promptSettingsOpened = await waitFor(async () => await js<boolean>(`!!document.querySelector('dialog.settings[open] [data-tab="system-prompts"]')`), 5000);
  check('system-prompt-settings-open', promptSettingsOpened);
  if (promptSettingsOpened) {
    await js(`document.querySelector('[role="tab"][data-tab="usage"]').click()`);
    const usageLoaded = await waitFor(async () => await js<boolean>(`(() => {
      const pane = document.querySelector('[role="tabpanel"][data-tab="usage"]');
      return !pane.hidden && pane.textContent.includes('Codex') && pane.textContent.includes('73% left') &&
        pane.textContent.includes('96% left') && pane.textContent.includes('55% left') && pane.textContent.includes('0 credits');
    })()`), 10000);
    check('usage-settings-multi-bucket', usageLoaded);
    check('usage-settings-row-spacing', await js<boolean>(`(() => {
      const rows = [...document.querySelectorAll('#usage-settings .usage-limit-row')];
      return rows.some((row) => row.firstElementChild?.textContent === 'Credits') && rows.every((row) => {
        const [label, value] = row.children;
        return label?.matches('span') && value?.matches('span') &&
          value.getBoundingClientRect().left - label.getBoundingClientRect().right >= 9;
      });
    })()`));
    check('modal-reset-tooltip', await js<boolean>(`(() => {
      const row = document.querySelector('#usage-settings .usage-limit-row[data-tooltip]');
      row.dispatchEvent(new PointerEvent('pointerover', { bubbles: true }));
      const tooltip = document.getElementById('app-tooltip');
      const shown = tooltip.matches(':popover-open') && tooltip.closest('dialog[open]') && tooltip.textContent === row.dataset.tooltip;
      row.dispatchEvent(new PointerEvent('pointerout', { bubbles: true }));
      return !!shown && !tooltip.matches(':popover-open');
    })()`));
    const switched = await js<boolean>(`(() => {
      document.querySelector('[role="tab"][data-tab="system-prompts"]').click();
      const mode = document.getElementById('system-prompt-mode');
      const shared = document.getElementById('shared-system-prompt');
      const claude = document.getElementById('claude-system-prompt');
      const codex = document.getElementById('codex-system-prompt');
      shared.value = 'Shared instructions';
      mode.value = 'provider';
      mode.dispatchEvent(new Event('change'));
      const separate = shared.parentElement.hidden && !claude.parentElement.hidden;
      claude.value = 'Claude instructions';
      codex.value = 'Codex instructions';
      mode.value = 'shared';
      mode.dispatchEvent(new Event('change'));
      const retained = !shared.parentElement.hidden && claude.parentElement.hidden && shared.value === 'Shared instructions';
      mode.value = 'provider';
      mode.dispatchEvent(new Event('change'));
      document.querySelector('dialog.settings button.primary').click();
      return separate && retained && claude.value === 'Claude instructions' && codex.value === 'Codex instructions';
    })()`);
    check('system-prompt-mode-switch', switched);
    const saved = await waitFor(async () => {
      const r = await req('config/read', {});
      return r.ok && !r.result.share_system_prompt && r.result.shared_system_prompt === 'Shared instructions' &&
        r.result.claude_system_prompt === 'Claude instructions' && r.result.codex_system_prompt === 'Codex instructions';
    }, 5000);
    check('system-prompts-saved', saved);
  }
  await js(`document.getElementById('usage-indicator').dispatchEvent(new PointerEvent('pointerover', { bubbles: true }))`);
  check('usage-ring-tooltip', await js<boolean>(`document.getElementById('app-tooltip').matches(':popover-open')`));
  await js(`document.getElementById('usage-indicator').click()`);
  check('usage-ring-popup', await js<boolean>(`!document.getElementById('usage-popup').hidden && !document.getElementById('app-tooltip').matches(':popover-open')`));
  await js(`document.querySelector('.usage-manage').click()`);
  const manageOpened = await waitFor(async () => await js<boolean>(`document.querySelector('dialog.settings[open] [role="tab"][data-tab="usage"]')?.getAttribute('aria-selected') === 'true'`), 5000);
  check('usage-manage-opens-settings', manageOpened);
  await js(`document.querySelector('dialog.settings[open] .dialog-header button')?.click()`);
  check('tooltip-window-bounds', await js<boolean>(`(() => {
    const target = document.createElement('span');
    target.dataset.tooltip = 'A longer tooltip that needs room to wrap inside the viewport.';
    target.style.position = 'fixed';
    document.body.appendChild(target);
    const fits = (x, y, width, height) => {
      Object.assign(target.style, { left: x + 'px', top: y + 'px', width: width + 'px', height: height + 'px' });
      target.dispatchEvent(new PointerEvent('pointerover', { bubbles: true }));
      const tooltip = document.getElementById('app-tooltip');
      const r = tooltip.getBoundingClientRect();
      const a = target.getBoundingClientRect();
      const visible = tooltip.matches(':popover-open');
      target.dispatchEvent(new PointerEvent('pointerout', { bubbles: true }));
      return visible && r.left >= 0 && r.top >= 0 && r.right <= innerWidth && r.bottom <= innerHeight &&
        (r.right <= a.left || r.left >= a.right || r.bottom <= a.top || r.top >= a.bottom);
    };
    const ok = fits(0, 0, 24, 24) && fits(innerWidth - 24, 0, 24, 24) &&
      fits(0, innerHeight - 24, 24, 24) && fits(innerWidth - 24, innerHeight - 24, 24, 24) &&
      fits(0, 0, 24, innerHeight);
    target.remove();
    return ok;
  })()`));
  check('tooltip-dismissed-on-click', await js<boolean>(`(() => {
    const target = document.createElement('button');
    target.dataset.tooltip = 'Click me';
    document.body.appendChild(target);
    const hover = () => target.dispatchEvent(new PointerEvent('pointerover', { bubbles: true }));
    const leave = () => target.dispatchEvent(new PointerEvent('pointerout', { bubbles: true }));
    const shown = () => document.getElementById('app-tooltip')?.matches(':popover-open');
    hover();
    const initiallyVisible = shown();
    target.dispatchEvent(new PointerEvent('pointerdown', { bubbles: true }));
    target.focus();
    const hiddenOnPress = !shown();
    target.click();
    const hiddenOnClick = !shown();
    leave();
    hover();
    const visibleAgain = shown();
    target.click();
    const hiddenOnSyntheticClick = !shown();
    leave();
    target.remove();
    return !!initiallyVisible && hiddenOnPress && hiddenOnClick && !!visibleAgain && hiddenOnSyntheticClick;
  })()`));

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
  // The app's colours: the KDE colour scheme for surfaces/text in the mode in
  // use, with Licode's forest accent colours.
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
  check('appearance-dark', dark.ok && dark.appearance === 'dark' && dark.bg === 'rgb(30, 20, 10)' && dark.link === '#a3b18a' &&
    dark.scheme === 'LicodeTestDark' && dark.theme === 'LicodeTest-Dark', dark);
  const light = await appearance('light');
  check('appearance-light', light.ok && light.bg === 'rgb(250, 240, 230)' && light.link === '#3a5a40' &&
    light.scheme === 'LicodeTestLight' && light.theme === 'LicodeTest-Light', light);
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
  await waitFor(async () => js<boolean>(`!!document.querySelector('#composer button.send:not(:disabled)')`), 10000);
  const empty = await js<{ empty: boolean; transcript: string; offset: number; composer: boolean }>(`(() => {
    const main = document.getElementById('main').getBoundingClientRect();
    const box = document.querySelector('#composer .composer-box')?.getBoundingClientRect();
    return { empty: document.body.classList.contains('empty-chat'), composer: !!box,
             transcript: getComputedStyle(document.querySelector('.transcript')).display,
             offset: box ? Math.round((box.top + box.height / 2 - (main.top + main.height / 2)) / main.height * 100) : 999 };
  })()`);
  check('empty-chat-centred', empty.empty && empty.composer && empty.transcript === 'none' && Math.abs(empty.offset) < 20, empty);
  // Use a synthetic OscillatorNode audio stream in ordinary CI so the live
  // waveform, Stop button and mic release are verified without a real mic.
  let capturedAudio = false;
  let prepared = false;
  if (!realDictationAudio) {
    ipcMain.removeHandler('licode:prepareDictation');
    ipcMain.handle('licode:prepareDictation', () => { prepared = true; });
    ipcMain.removeHandler('licode:transcribeAudio');
    ipcMain.handle('licode:transcribeAudio', (_event, audio: unknown) => {
      capturedAudio = audio instanceof Uint8Array && audio.byteLength > 0;
      return 'dictated words';
    });
    await js(`(() => {
      window.__e18OrigGetUserMedia = navigator.mediaDevices.getUserMedia.bind(navigator.mediaDevices);
      navigator.mediaDevices.getUserMedia = async () => {
        const ctx = new AudioContext();
        const osc = ctx.createOscillator();
        const gain = ctx.createGain();
        const lfo = ctx.createOscillator();
        const lfoGain = ctx.createGain();
        osc.frequency.value = 440;
        gain.gain.value = 0.25;
        lfo.frequency.value = 2.5;
        lfoGain.gain.value = 0.22;
        lfo.connect(lfoGain);
        lfoGain.connect(gain.gain);
        osc.connect(gain);
        const dest = ctx.createMediaStreamDestination();
        gain.connect(dest);
        osc.start();
        lfo.start();
        window.__e18MicCtx = ctx;
        window.__e18MicStream = dest.stream;
        return dest.stream;
      };
    })()`);
  }
  await js(`document.getElementById('composer-input').value = 'Existing draft';
    document.getElementById('composer-input').setSelectionRange(14, 14);
    document.querySelector('#composer .dictation').click()`);
  const recording = await waitFor(() => js<boolean>(`document.querySelector('#composer .dictation')?.getAttribute('aria-pressed') === 'true'`), 5000);
  check('dictation-recording', recording && (!!realDictationAudio || prepared));
  if (recording) {
    await sleep(realDictationAudio ? 12_000 : 500);
    const wave = await js<{ dictating: boolean; stopBtn: boolean; sendBtn: boolean; w: number; h: number; lit: number; span: number }>(`(() => {
      const box = document.querySelector('#composer .composer-box');
      const canvas = document.querySelector('#composer .dictation-waveform');
      const stopBtn = !!document.querySelector('#composer .round-button.dictation.stop');
      const sendBtn = !!document.querySelector('#composer .round-button.send');
      if (!canvas) return { dictating: !!box?.classList.contains('dictating'), stopBtn, sendBtn, w: 0, h: 0, lit: 0, span: 0 };
      const ctx = canvas.getContext('2d');
      const data = ctx.getImageData(0, 0, canvas.width, canvas.height).data;
      let lit = 0, minY = canvas.height, maxY = -1;
      for (let y = 0; y < canvas.height; y++) {
        for (let x = 0; x < canvas.width; x++) {
          if (data[(y * canvas.width + x) * 4 + 3] > 20) {
            lit++;
            if (y < minY) minY = y;
            if (y > maxY) maxY = y;
          }
        }
      }
      return { dictating: !!box?.classList.contains('dictating'), stopBtn, sendBtn, w: canvas.width, h: canvas.height, lit, span: maxY >= minY ? maxY - minY + 1 : 0 };
    })()`);
    check('dictation-waveform-draws', wave.dictating && wave.stopBtn && wave.sendBtn && wave.w > 0 && wave.h > 0 && wave.lit > 20 && (!!realDictationAudio || wave.span > 4), wave);
    if (process.env.E18_SCREENSHOTS) {
      const shotsDir = process.env.E18_SCREENSHOTS;
      fs.mkdirSync(shotsDir, { recursive: true });
      await req('config/write', { appearance: 'light' });
      await sleep(400);
      fs.writeFileSync(path.join(shotsDir, 'dictation-waveform-light.png'), (await wc.capturePage()).toPNG());
      await req('config/write', { appearance: 'dark' });
      await sleep(400);
      fs.writeFileSync(path.join(shotsDir, 'dictation-waveform-dark.png'), (await wc.capturePage()).toPNG());
      await req('config/write', { appearance: 'system' });
      await sleep(250);
    }
    await js(`document.querySelector('#composer .dictation').click()`);
    const released = await waitFor(() => js<boolean>(`!document.querySelector('#composer .composer-box')?.classList.contains('dictating') && (!window.__e18MicStream || window.__e18MicStream.getTracks().every((t) => t.readyState === 'ended'))`), 5000);
    check('dictation-stop-releases-mic', released);
    const expected = realDictationAudio
      ? `document.getElementById('composer-input').value.startsWith('Existing draft') && /ask not/i.test(document.getElementById('composer-input').value)`
      : `document.getElementById('composer-input').value === 'Existing draft dictated words'`;
    const inserted = await waitFor(() => js<boolean>(expected), realDictationAudio ? 60_000 : 5000);
    check('dictation-inserts-editable-text', inserted && (!!realDictationAudio || capturedAudio), realDictationAudio ? await js(`({ draft: document.getElementById('composer-input').value, status: document.querySelector('#composer .dictation-status').textContent })`) : undefined);
    if (!realDictationAudio) {
      await js(`(() => { if (window.__e18OrigGetUserMedia) navigator.mediaDevices.getUserMedia = window.__e18OrigGetUserMedia; void window.__e18MicCtx?.close(); })()`);
    }
  }
  const completion = await js<{ offered: boolean; completed: boolean; highlighted: boolean; closed: boolean }>(`(() => {
    const input = document.getElementById('composer-input');
    input.focus();
    input.value = '/pla';
    input.dispatchEvent(new Event('input'));
    const menu = document.getElementById('composer-input-commands');
    const offered = !menu.hidden && menu.querySelector('[aria-selected="true"]')?.textContent.startsWith('/plan');
    input.dispatchEvent(new KeyboardEvent('keydown', { key: 'Tab', bubbles: true, cancelable: true }));
    const highlighted = document.querySelector('.command-accent')?.textContent === '/plan' && input.classList.contains('has-command');
    const result = { offered, completed: input.value === '/plan ', highlighted, closed: menu.hidden };
    input.value = '';
    input.dispatchEvent(new Event('input'));
    return result;
  })()`);
  check('prompt-command-completion', completion.offered && completion.completed && completion.highlighted && completion.closed, completion);

  const launchBeforeSend = await js<boolean>(`(() => {
    const launch = document.querySelector('#composer .launch-mode');
    if (!launch || document.querySelector('.composer-status')) return false;
    launch.click();
    return launch.nextElementSibling?.matches('.composer-right:has(button.send)') ?? false;
  })()`);
  const launchMenu = await waitFor(async () => js<boolean>(`(() => {
    const menu = document.getElementById('menu');
    const trust = [...menu.querySelectorAll('button:not(:disabled)')].find((b) => b.textContent.includes('Trust project'));
    if (menu.hidden || !menu.querySelector('[aria-checked="true"]') || !trust) return false;
    trust.click();
    return true;
  })()`), 5000);
  await js(`document.querySelector('#dialog button.primary')?.click()`);
  const trusted = await waitFor(async () => js<boolean>(`document.querySelector('.launch-mode')?.textContent === 'Trusted' && !!document.querySelector('#composer button.send:not(:disabled)')`), 10000);
  await js(`document.querySelector('.launch-mode').click(); [...document.querySelectorAll('#menu button')].find(b => b.textContent === 'Restricted')?.click(); document.querySelector('#dialog button.primary')?.click()`);
  const restricted = await waitFor(async () => js<boolean>(`document.querySelector('.launch-mode')?.textContent === 'Restricted' && !!document.querySelector('#composer button.send:not(:disabled)')`), 10000);
  check('composer-launch-mode', launchBeforeSend && launchMenu && trusted && restricted);
  const panel = async () => js<{ shown: boolean; visibility: string; pressed: string | null }>(`({ shown: document.body.classList.contains('show-details'),
    visibility: getComputedStyle(document.getElementById('details')).visibility, pressed: document.getElementById('toggle-details').getAttribute('aria-pressed') })`);
  const panelBefore = await panel();
  await js(`document.getElementById('toggle-details').click()`);
  const panelOpen = await panel();
  const savedDetailsOpen = await js<string>(`localStorage.getItem('licode.detailsShown')`);
  await js(`document.getElementById('toggle-details').click()`);
  check('controls-hidden-by-default', !panelBefore.shown && panelBefore.visibility === 'hidden' && panelBefore.pressed === 'false' &&
    panelOpen.shown && panelOpen.visibility === 'visible' && panelOpen.pressed === 'true', { panelBefore, panelOpen });
  const savedDetailsClosed = await js<string>(`localStorage.getItem('licode.detailsShown')`);
  const savedSidebar = await js<string[]>(`(() => {
    const toggle = document.getElementById('toggle-sidebar');
    toggle.click();
    const hidden = localStorage.getItem('licode.sidebarShown');
    toggle.click();
    return [hidden, localStorage.getItem('licode.sidebarShown')];
  })()`);
  check('panel-visibility-saved-on-toggle', savedDetailsOpen === '1' && savedDetailsClosed === '0' && savedSidebar.join() === '0,1',
    { savedDetailsOpen, savedDetailsClosed, savedSidebar });
  // The model picker in the composer: a menu of the models Claude Code
  // offers, the one in use checked; model icons are images, never markup.
  check('titlebar-session-name', await js<boolean>(`document.querySelector('.titlebar-session-name')?.textContent === document.querySelector('.session-item.active .session-name')?.textContent && !document.querySelector('.titlebar-title button')`));
  const picker = await js<{ open: boolean; heading: string; items: number; checked: number; icon: string; svgs: number }>(`(() => {
    const button = document.querySelector('#composer .composer-model');
    button.dispatchEvent(new PointerEvent('pointerover', { bubbles: true }));
    button.click();
    const menu = document.getElementById('menu');
    return { open: !menu.hidden, heading: menu.querySelector('.menu-heading')?.textContent ?? '',
             items: menu.querySelectorAll('[role="menuitemcheckbox"]').length, checked: menu.querySelectorAll('[aria-checked="true"]').length,
             icon: (document.querySelector('#composer .composer-model img.model-icon')?.getAttribute('src') ?? '').slice(0, 18),
             svgs: document.querySelectorAll('svg:not(.icon)').length };
  })()`);
  check('tooltip-dismissed-on-menu-open', await js<boolean>(`!document.getElementById('app-tooltip').matches(':popover-open')`));
  await js(`document.dispatchEvent(new KeyboardEvent('keydown', { key: 'Escape' }))`);
  check('model-picker-menu', picker.open && picker.heading === 'Model' && picker.items >= 2 && picker.checked >= 1 &&
    picker.icon === 'data:image/svg+xml' && picker.svgs === 0, picker);
  // A click outside a popup closes it, also on the title bar's drag region
  // (which swallows clicks unless a popup is open) and on a dialog's backdrop.
  const click = async (x: number, y: number) => {
    wc.sendInputEvent({ type: 'mouseDown', x, y, button: 'left', clickCount: 1 });
    wc.sendInputEvent({ type: 'mouseUp', x, y, button: 'left', clickCount: 1 });
    await sleep(100);
  };
  const regionOf = () => js<string>(`getComputedStyle(document.getElementById('titlebar')).getPropertyValue('-webkit-app-region')`);
  const dragIdle = await regionOf();
  await js(`document.querySelector('#composer .composer-model').click()`);
  const dragWithMenu = await regionOf();
  const spot = await js<{ x: number; y: number }>(`(() => { const r = document.querySelector('#titlebar .titlebar-tools.end').getBoundingClientRect(); return { x: Math.round(r.left - 40), y: Math.round(r.top + r.height / 2) }; })()`);
  await click(spot.x, spot.y);
  const menuClosed = await js<boolean>(`document.getElementById('menu').hidden`);
  await js(`document.getElementById('search-sessions').click()`);
  const dialogOpened = await waitFor(() => js<boolean>(`document.getElementById('dialog').open`), 3000);
  await click(3, 200);
  const dialogClosed = await waitFor(() => js<boolean>(`!document.getElementById('dialog').open`), 2000);
  check('popups-close-on-outside-click', dragIdle === 'drag' && dragWithMenu === 'no-drag' && menuClosed && dialogOpened && dialogClosed,
    { dragIdle, dragWithMenu, spot, menuClosed, dialogOpened, dialogClosed });
  // Compact through the actual session menu; the boundary reaches the transcript.
  const compactClicked = await js<boolean>(`(() => {
    const row = document.querySelector('.session-item.active');
    const menu = document.getElementById('menu');
    row.querySelector('.session-menu').click();
    if (menu.hidden) return false;
    document.dispatchEvent(new KeyboardEvent('keydown', { key: 'Escape' }));
    if (!menu.hidden) return false;
    const rect = row.getBoundingClientRect();
    const event = new MouseEvent('contextmenu', { bubbles: true, cancelable: true, clientX: rect.left + 10, clientY: rect.top + 10 });
    row.dispatchEvent(event);
    if (menu.hidden || !event.defaultPrevented) return false;
    const action = [...document.querySelectorAll('#menu button')].find((b) => b.textContent.includes('Compact context'));
    if (!action || action.disabled) return false;
    action.click();
    return true;
  })()`);
  const compactVisible = await waitFor(async () =>
    js<boolean>(`document.querySelector('.transcript')?.textContent.includes('Context compacted (manual)') ?? false`), 10000);
  check('compact-context', compactClicked && compactVisible);

  // Pasted and dropped files become removable chips in the composer; a
  // binary file that is neither text nor a picture is refused.
  const PIXEL = 'iVBORw0KGgoAAAANSUhEUgAAAAEAAAABCAYAAAAfFcSJAAAADUlEQVR42mP8z8BQDwAEhQGAhKmMIQAAAABJRU5ErkJggg==';
  await js(`(() => {
    const input = document.getElementById('composer-input');
    input.focus();
    const paste = new DataTransfer();
    paste.items.add(new File([Uint8Array.from(atob('${PIXEL}'), (c) => c.charCodeAt(0))], 'pixel.png', { type: 'image/png' }));
    input.dispatchEvent(new ClipboardEvent('paste', { clipboardData: paste, bubbles: true, cancelable: true }));
    const box = document.querySelector('#composer .composer-box');
    const drop = new DataTransfer();
    drop.items.add(new File(['line one\\n'], 'notes.txt', { type: 'text/plain' }));
    drop.items.add(new File([new Uint8Array([0, 1, 2, 255])], 'blob.bin'));
    box.dispatchEvent(new DragEvent('dragover', { dataTransfer: drop, bubbles: true, cancelable: true }));
    box.dispatchEvent(new DragEvent('drop', { dataTransfer: drop, bubbles: true, cancelable: true }));
  })()`);
  const chips = () => js<{ names: string[]; thumb: string; hidden: boolean }>(`(() => {
    const tray = document.getElementById('composer-attachments');
    return { names: Array.from(tray.querySelectorAll('.attachment-name'), (n) => n.textContent), hidden: tray.hidden,
             thumb: (tray.querySelector('img.attachment-thumb')?.getAttribute('src') ?? '').slice(0, 22) };
  })()`);
  const attachedOk = await waitFor(async () => (await chips()).names.length === 2, 5000);
  const attached = await chips();
  const refusedBinary = await waitFor(async () =>
    js<boolean>(`Array.from(document.querySelectorAll('.transcript .notice.error'), (el) => el.textContent).some((m) => m.includes('blob.bin'))`), 5000);
  await js(`(() => { for (let i = 0; i < 10; i++) document.querySelector('#composer-attachments .attachment-remove')?.click(); })()`);
  const removed = await chips();
  check('composer-attachments', attachedOk && [...attached.names].sort().join() === 'notes.txt,pixel.png' && attached.thumb === 'data:image/png;base64,' &&
    !attached.hidden && refusedBinary && removed.names.length === 0 && removed.hidden, { attached, refusedBinary, removed });

  const activeSessions = await req('session/list', {});
  const sessionId = activeSessions.result.sessions.find((s: any) => s.project.launch_dir === real).session_id;
  const sessionEvent = (type: string, data: Record<string, unknown> = {}) =>
    wc.send('licode:notification', { method: 'session/event', params: { session_id: sessionId, type, ...data } });
  const markdown = [
    '**Recommended settings**',
    '- Use `num_ctx`.',
    '',
    '| Setting | Value |',
    '| --- | ---: |',
    '| `a\\|b` | **32768** |',
  ].join('\n');
  sessionEvent('turn_started', { text: 'Show recommended settings' });
  sessionEvent('text_delta', { text: markdown.slice(0, 40) });
  sessionEvent('text_delta', { text: markdown.slice(40) });
  sessionEvent('text', { text: markdown });
  sessionEvent('turn_completed', { status: 'success' });
  check('prompt-result-markdown', await waitFor(() => js<boolean>(`(() => {
    const bodies = document.querySelectorAll('.msg.assistant.latest .response-body > .msg-body');
    const body = bodies[0];
    return bodies.length === 1 && body.querySelector('p strong')?.textContent === 'Recommended settings' &&
      body.querySelector('li code')?.textContent === 'num_ctx' &&
      body.querySelector('thead th')?.textContent === 'Setting' &&
      body.querySelector('tbody td code')?.textContent === 'a|b' &&
      body.querySelector('td.md-align-right strong')?.textContent === '32768';
  })()`), 5000));

  sessionEvent('turn_started', { text: 'Show partial results' });
  sessionEvent('text_delta', { text: '**Partial result**' });
  sessionEvent('turn_completed', { status: 'interrupted' });
  check('interrupted-prompt-result-markdown', await waitFor(() => js<boolean>(
    `document.querySelector('.msg.assistant.latest .msg-body strong')?.textContent === 'Partial result'`), 5000));

  const followupTurn = await req('turn/start', { session_id: sessionId, text: 'Edit hello.txt' });
  const approvalPending = followupTurn.ok && await waitFor(() => js<boolean>(
    `!!document.querySelector('#approval-area button[data-key]')`), 5000);
  if (approvalPending) {
    const log: { cwd: string; env: NodeJS.ProcessEnv }[] = fs.readFileSync(path.join(process.env.E18_SCRATCH!, 'fake-claude.log'), 'utf8')
      .trim().split('\n').map((line) => JSON.parse(line));
    // The trust checks above restart the runtime and replace its session connection.
    const runtimeEnv = log.findLast(({ cwd, env }) => cwd === real && env.LICODE_SESSION_CAPABILITY)?.env;
    if (!runtimeEnv) throw new Error('Missing fake runtime session connection');
    const command = async (request: Record<string, unknown>) => {
      const { stdout } = await promisify(execFile)(serverPath, ['session', JSON.stringify(request)], {
        env: {
          ...process.env,
          LICODE_SESSION_SOCKET: runtimeEnv.LICODE_SESSION_SOCKET,
          LICODE_SESSION_CAPABILITY: runtimeEnv.LICODE_SESSION_CAPABILITY,
        },
        timeout: 5000,
      });
      return JSON.parse(stdout).result;
    };
    const comparison = path.join(process.env.E18_SCRATCH!, 'comparison.svg');
    fs.writeFileSync(comparison, '<svg xmlns="http://www.w3.org/2000/svg" width="60" height="60"><circle cx="30" cy="30" r="20" fill="green"/></svg>');
    await command({ action: 'publish_image', path: comparison, caption: 'Ring comparison' });
    const display = await waitFor(() => js<boolean>(`(() => {
      const image = document.querySelector('.assistant-image-preview img[alt="Ring comparison"]');
      return image?.naturalWidth === 60;
    })()`), 5000);
    const opened = display && await js<boolean>(`(() => {
      document.querySelector('.assistant-image-preview').click();
      const dialog = document.querySelector('#dialog');
      return dialog.open && !!dialog.querySelector('.assistant-image-full');
    })()`);
    check('assistant-image-inline-and-expanded', opened);
    const saveTo = path.join(process.env.E18_SCRATCH!, 'saved-comparison.svg');
    const originalSave = dialog.showSaveDialog;
    dialog.showSaveDialog = async () => ({ canceled: false, filePath: saveTo });
    try {
      if (opened) await js(`[...document.querySelectorAll('#dialog button')].find((button) => button.textContent === 'Save image')?.click()`);
      const saved = opened && await waitFor(async () => fs.existsSync(saveTo), 5000);
      check('assistant-image-save', saved && fs.readFileSync(saveTo).equals(fs.readFileSync(comparison)));
    } finally {
      dialog.showSaveDialog = originalSave;
      if (opened) await js(`document.querySelector('#dialog').close()`);
    }
    const childRows = () => js<number>(`[...document.querySelectorAll('.session-name')].filter(e => e.textContent.startsWith('↳ Chat ')).length`);
    const before = await childRows();
    const child = await command({ action: 'start', scratch: true });
    const added = await waitFor(async () => await childRows() === before + 1, 5000);
    const original = dialog.showMessageBox;
    let prompted = 0;
    dialog.showMessageBox = async () => ({ response: (prompted++, 0), checkboxChecked: false });
    try {
      const closed = (await command({ action: 'close', session_id: child.session_id })).closed === true;
      const removed = await waitFor(async () => await childRows() === before, 5000);
      check('agent-close-updates-sidebar-without-confirmation', added && closed && removed && prompted === 0);
    } finally {
      dialog.showMessageBox = original;
    }
  } else {
    check('agent-close-updates-sidebar-without-confirmation', false);
    check('assistant-image-inline-and-expanded', false);
    check('assistant-image-save', false);
  }
  const denied = followupTurn.ok && await waitFor(() => js<boolean>(`(() => {
    const deny = document.querySelector('#approval-area button[data-key]:not(.primary)');
    if (!deny) return false;
    deny.click();
    return true;
  })()`), 5000);
  const offeredFollowup = denied && await waitFor(() => js<boolean>(`(() => {
    const input = document.getElementById('composer-input');
    return input.value === '' && input.placeholder.startsWith('Show me what changed.');
  })()`), 5000);
  const insertedFollowup = offeredFollowup && await js<boolean>(`(() => {
    const input = document.getElementById('composer-input');
    const before = document.querySelectorAll('.transcript .msg.user').length;
    input.dispatchEvent(new KeyboardEvent('keydown', { key: 'ArrowRight', bubbles: true, cancelable: true }));
    const inserted = input.value === 'Show me what changed.' && input.selectionStart === input.value.length;
    return inserted && document.querySelectorAll('.transcript .msg.user').length === before;
  })()`);
  check('prompt-suggestion-inserts-draft', offeredFollowup && insertedFollowup);
  // The runtime can report the same error in an event and the turn outcome.
  const reportTurnError = (message: string) => {
    wc.send('licode:notification', { method: 'session/event', params: { session_id: sessionId, type: 'error', message } });
    wc.send('licode:notification', { method: 'turn/finished', params: { session_id: sessionId, status: 'error', error_message: message } });
  };
  const cancellation = 'folder was not chosen by the person';
  const failure = 'Test runtime failure';
  reportTurnError(cancellation);
  reportTurnError(failure);
  const errorNotices = () => js<string[]>(`Array.from(document.querySelectorAll('.transcript .notice.error'), el => el.textContent)`);
  const failureVisible = await waitFor(async () => (await errorNotices()).includes(failure), 5000);
  const notices = await errorNotices();
  check('folder-cancellation-silent', failureVisible && !notices.includes(cancellation), notices);
  check('turn-error-displayed-once', notices.filter((message) => message === failure).length === 1, notices);
  wc.send('licode:notification', { method: 'session/event', params: { session_id: sessionId, type: 'turn_started', text: 'Another turn' } });
  reportTurnError(failure);
  check('turn-error-can-repeat-next-turn', await waitFor(async () => (await errorNotices()).filter((message) => message === failure).length === 2, 5000));
  // Activity follows the runtime's events and stops on completion.
  const activityLabel = () => js<string | null>(`document.querySelector('.turn-activity .activity-label')?.textContent ?? null`);
  sessionEvent('turn_started', { text: 'Trace permission mode behavior' });
  const thinking = await waitFor(async () => (await activityLabel()) === 'Thinking…', 5000);
  sessionEvent('tool_call', { tool: 'Bash', tool_use_id: 'activity-test', input: { command: 'git status', description: 'Tracing permission mode behavior' } });
  const running = await waitFor(async () => (await activityLabel()) === 'Running command…' && await js<boolean>(
    `document.querySelector('.tool.running .tool-summary')?.textContent === 'Tracing permission mode behavior'`), 5000);
  sessionEvent('tool_result', { tool_use_id: 'activity-test', content: 'Done' });
  const resolved = await waitFor(async () => (await activityLabel()) === 'Thinking…' && await js<boolean>(`!document.querySelector('.tool.running')`), 5000);
  sessionEvent('tool_call', { tool: 'Bash', tool_use_id: 'failed-tool' });
  sessionEvent('tool_result', { tool_use_id: 'failed-tool', content: 'Failed', is_error: true });
  const toolGroup = '.msg.latest .tool-group.error';
  const grouped = await waitFor(() => js<boolean>(`!!document.querySelector('${toolGroup}')`), 5000);
  check('tool-errors-stay-collapsed-with-scoped-color', grouped && await js<boolean>(`(() => {
    const group = document.querySelector('${toolGroup}');
    const details = group.querySelector('details');
    const [success, failure] = group.querySelectorAll('.tool > details');
    const statusColor = (el) => getComputedStyle(el.querySelector(':scope > summary > .tool-state')).color;
    const collapsed = !details.open && !success.open && !failure.open;
    const colors = statusColor(success) === getComputedStyle(success.querySelector('summary')).color &&
      statusColor(failure) === statusColor(details) && statusColor(failure) !== statusColor(success);
    details.querySelector('summary').click();
    failure.querySelector('summary').click();
    return collapsed && colors && details.open && failure.open && !success.open;
  })()`));
  sessionEvent('text_delta', { text: 'Here is what I found.' });
  const responding = await waitFor(async () => (await activityLabel()) === 'Responding…', 5000);
  wc.send('licode:notification', { method: 'turn/finished', params: { session_id: sessionId, status: 'interrupted' } });
  const activityStopped = await waitFor(async () => (await activityLabel()) === null, 5000);
  check('turn-activity', thinking && running && resolved && responding && activityStopped, { thinking, running, resolved, responding, activityStopped });

  // A sent message shows its attachments by name; events carry no contents.
  wc.send('licode:notification', { method: 'session/event', params: { session_id: sessionId, type: 'turn_started', text: '',
    attachments: [{ type: 'image', name: 'shot.png', media_type: 'image/png', bytes: 1234 }, { type: 'text', name: 'notes.txt', bytes: 10 }] } });
  check('sent-attachments-shown', await waitFor(async () => js<boolean>(`(() => {
    const msgs = document.querySelectorAll('.transcript .msg.user');
    const last = msgs[msgs.length - 1];
    const names = Array.from(last?.querySelectorAll('.attachment-name') ?? [], (n) => n.textContent).join();
    return names === 'shot.png,notes.txt' && !last.querySelector('.msg-body') && !last.querySelector('img');
  })()`), 5000));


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
  await waitFor(async () => q(`document.querySelectorAll('#details [data-section="outputs"] .detail-button[data-tooltip^="Open the diff"]').length === 5`), 8000);
  const before5 = await q(`[document.querySelectorAll('#details [data-section="outputs"] .detail-button[data-tooltip^="Open the diff"]').length, document.querySelector('#details .show-more')?.textContent ?? '']`);
  await screenshot('session-panel-light.png');
  await js(`document.querySelector('#details .show-more').click()`);
  const after = await q(`document.querySelectorAll('#details [data-section="outputs"] .detail-button[data-tooltip^="Open the diff"]').length`);
  await js(`document.querySelector('#details [data-section="outputs"] .detail-button[data-tooltip="Open the diff of out-3.txt"]').click()`);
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
  // Files copied in a file manager: the main process reads the clipboard's
  // file URLs (regular files only), and only while the window has focus.
  const copiedFile = path.join(process.env.E18_SCRATCH ?? '/tmp', 'e18 paste.txt');
  fs.writeFileSync(copiedFile, 'pasted file');
  await clipboard.write([new ClipboardItem({ 'text/uri-list': new Blob([`file:///etc\r\n${pathToFileURL(copiedFile).href}\r\n`], { type: 'text/uri-list' }) })]);
  win.focus();
  await sleep(200);
  const focused = win.isFocused();
  const pasted = await js<{ name: string; size: number }[]>(`window.licode.clipboardFiles().then((f) => f.map((x) => ({ name: x.name, size: x.data.length })))`);
  check('clipboard-files', focused ? pasted.length === 1 && pasted[0]!.name === 'e18 paste.txt' && pasted[0]!.size === 11 : pasted.length === 0, { focused, pasted });
  // Drive the queue through the real bridge with turns held open by the fake runtime.
  const fakeConfigPath = path.join(process.env.E18_SCRATCH!, 'fake-claude.json');
  const fakeConfig = JSON.parse(fs.readFileSync(fakeConfigPath, 'utf8'));
  const recorded = fs.readFileSync(fakeConfig.FAKE_CLAUDE_FIXTURE, 'utf8').trim().split('\n').map((line) => JSON.parse(line));
  const fixture = path.join(process.env.E18_SCRATCH!, 'prompt-queue.jsonl');
  const user = { dir: 'in', msg: { type: 'user' } };
  const interrupt = { dir: 'in', msg: { type: 'control_request', request: { subtype: 'interrupt' } } };
  const result = recorded.find((line) => line.seq === 6);
  const approval = recorded.find((line) => line.seq === 8);
  const answer = { dir: 'in', msg: { type: 'control_response' } };
  fs.writeFileSync(fixture, [
    ...recorded.slice(0, 3),
    user, approval, answer, result, user, result, user, result,
    user, interrupt, result, user, result,
    user, interrupt, result, user, result,
  ].map((line) => JSON.stringify(line)).join('\n') + '\n');
  fs.writeFileSync(fakeConfigPath, JSON.stringify({ ...fakeConfig, FAKE_CLAUDE_FIXTURE: fixture }));

  await js(`document.getElementById('new-chat').click()`);
  const queueSession = await waitFor(async () => js<boolean>(`(() => {
    const input = document.getElementById('composer-input');
    return input && !input.disabled && document.querySelector('.empty-hero .lead')?.textContent.includes('A private chat');
  })()`), 5000);
  const enterPrompt = (text: string, ctrlKey = false) => js(`(() => {
    const input = document.getElementById('composer-input');
    input.value = ${JSON.stringify(text)};
    input.dispatchEvent(new Event('input'));
    input.dispatchEvent(new KeyboardEvent('keydown', { key: 'Enter', ctrlKey: ${ctrlKey}, bubbles: true, cancelable: true }));
  })()`);
  const waitQueued = (count: number) => waitFor(() => js<boolean>(
    `document.querySelectorAll('.queued-prompt').length === ${count}`), 5000);
  const waitSent = (prompts: string[]) => waitFor(() => js<boolean>(`(() => {
    const sent = [...document.querySelectorAll('.transcript .msg.user .msg-body')].map((el) => el.textContent);
    return JSON.stringify(sent) === ${JSON.stringify(JSON.stringify(prompts))}
      && document.getElementById('composer-queue').hidden && !document.querySelector('#composer button.stop');
  })()`), 5000);
  if (queueSession) {
    await enterPrompt('Hold for approval');
    const waiting = await waitFor(() => js<boolean>(`!!document.querySelector('#approval-area button[data-key]:not(.primary)')`), 5000);
    await enterPrompt('Queued first');
    await enterPrompt('Queued second');
    const queued = await waitQueued(2);
    const held = await js<boolean>(`document.querySelectorAll('.transcript .msg.user').length === 1`);
    await js(`document.querySelector('#approval-area button[data-key]:not(.primary)')?.click()`);
    const prompts = ['Hold for approval', 'Queued first', 'Queued second'];
    const drained = await waitSent(prompts);
    check('prompt-queue-drains-in-order', waiting && queued && held && drained);
    for (const [label, useShortcut] of [['button', false], ['shortcut', true]] as const) {
      await enterPrompt(`Hold for ${label}`);
      const busy = await waitFor(() => js<boolean>(`!!document.querySelector('#composer button[aria-label="Interrupt"]:not(:disabled)')`), 5000);
      await enterPrompt(`Send with ${label}`);
      const queued = await waitQueued(1);
      if (useShortcut) await enterPrompt('', true);
      else await js(`document.querySelector('.queued-prompt button.small')?.click()`);
      prompts.push(`Hold for ${label}`, `Send with ${label}`);
      const sent = await waitSent(prompts);
      check(`prompt-queue-send-now-${label}`, busy && queued && sent);
    }
  } else {
    check('prompt-queue-opens-test-session', false);
  }

  // `/btw` during a turn: answered in the side pane, never queued or sent
  // as a prompt; the turn goes on.
  const sideFixture = path.join(process.env.E18_SCRATCH!, 'side-question.jsonl');
  fs.writeFileSync(sideFixture, [
    ...recorded.slice(0, 3),
    user,
    { dir: 'in', msg: { type: 'control_request', request: { subtype: 'side_question' } } },
    { dir: 'out', msg: { type: 'control_response', response: { subtype: 'success', request_id: '*', response: { response: 'It is **holding** for the test.', synthetic: false } } } },
    result,
  ].map((line) => JSON.stringify(line)).join('\n') + '\n');
  fs.writeFileSync(fakeConfigPath, JSON.stringify({ ...fakeConfig, FAKE_CLAUDE_FIXTURE: sideFixture }));
  await js(`document.getElementById('new-chat').click()`);
  const sideSession = await waitFor(async () => js<boolean>(`(() => {
    const input = document.getElementById('composer-input');
    return input && !input.disabled && document.querySelectorAll('.transcript .msg').length === 0;
  })()`), 5000);
  if (sideSession) {
    await enterPrompt('Hold for a side question');
    const busy = await waitFor(() => js<boolean>(`!!document.querySelector('#composer button[aria-label="Interrupt"]')`), 5000);
    await enterPrompt('/btw What are you doing?');
    const answered = await waitFor(() => js<boolean>(
      `document.querySelector('.side-pane .side-pane-answer .msg-body strong')?.textContent === 'holding'`), 5000);
    const shown = await js<{ queued: number; sent: string[]; question: string; draft: string }>(`({
      queued: document.querySelectorAll('.queued-prompt').length,
      sent: [...document.querySelectorAll('.transcript .msg.user .msg-body')].map((el) => el.textContent),
      question: document.querySelector('.side-pane .msg.user .msg-body')?.textContent ?? '',
      draft: document.getElementById('composer-input').value,
    })`);
    const finished = await waitFor(() => js<boolean>(`!document.querySelector('#composer button.stop')`), 5000);
    check('side-question-answered-beside-turn', busy && answered && finished && shown.queued === 0 && shown.draft === ''
      && shown.question === 'What are you doing?' && JSON.stringify(shown.sent) === JSON.stringify(['Hold for a side question']), shown);
    if (process.env.E18_SCREENSHOTS) fs.writeFileSync(path.join(process.env.E18_SCREENSHOTS, 'side-pane.png'), (await wc.capturePage()).toPNG());
    const closed = await js<boolean>(`(() => {
      document.querySelector('.side-pane-input').dispatchEvent(new KeyboardEvent('keydown', { key: 'Escape', bubbles: true, cancelable: true }));
      return !document.querySelector('.side-pane');
    })()`);
    check('side-pane-closes-on-escape', closed);
  } else {
    check('side-question-opens-test-session', false);
  }
  fs.writeFileSync(fakeConfigPath, JSON.stringify(fakeConfig));

  // Save a completed conversation through the desktop bridge, then restart
  // the server and reload the renderer as on the next launch.
  const savedStart = await req('session/start', { directory: real, runtime: 'codex', save: true });
  const savedId = savedStart.result?.session?.saved_id;
  const savedLive = savedStart.result?.session?.session_id;
  const readyToSave = await waitFor(async () => {
    const r = await req('session/list', {});
    return r.ok && r.result.sessions.some((s: any) => s.session_id === savedLive && s.state === 'idle');
  }, 10000);
  if (readyToSave) await req('turn/start', { session_id: savedLive, text: 'Persistence restart check' });
  const savedTurn = await waitFor(async () => {
    const r = await req('saved/read', { id: savedId });
    return r.ok && r.result.session.turns === 1;
  }, 10000);
  check('session-saved-before-restart', savedTurn);
  const t0 = Date.now();
  await desktop.stopServer();
  const stopped = await waitFor(() => !alive(serverPid) && processesIn(project).length === 0, 8000);
  check('stops-with-app', stopped, { ms: Date.now() - t0, server: alive(serverPid), runtime: processesIn(project) });
  if (savedTurn) {
    const restarted = await desktop.startServer();
    await new Promise<void>((resolve) => { wc.once('did-finish-load', () => resolve()); wc.reload(); });
    const listed = await waitFor(async () => js<boolean>(`[...document.querySelectorAll('.session-open')].some(b => b.textContent.includes('Persistence restart check'))`), 10000);
    check('saved-session-listed-after-restart', restarted.ok && listed);
    if (listed) {
      await js(`[...document.querySelectorAll('.session-open')].find(b => b.textContent.includes('Persistence restart check')).click()`);
      const restored = await waitFor(async () => js<boolean>(`document.querySelector('.transcript')?.textContent.includes('Persistence restart check') && document.querySelector('.transcript')?.textContent.includes('Hello from fake Codex.')`), 10000);
      check('saved-session-transcript-restored', restored);
      const editable = await waitFor(async () => js<boolean>(`!!document.querySelector('.msg.user .edit-prompt:enabled')`), 5000);
      check('saved-prompt-editable', editable);
      if (editable) {
        const opened = await js<boolean>(`(() => {
          const input = document.querySelector('#composer-input');
          for (let i = 0; i < 2; ++i) input.dispatchEvent(new KeyboardEvent('keydown', { key: 'Escape', bubbles: true }));
          const editor = document.querySelector('.msg.user textarea');
          return editor?.value === 'Persistence restart check' && editor.parentElement.textContent.includes('Files changed after this message are not reverted');
        })()`);
        check('double-escape-edit', opened);
        if (opened) {
          const cancelled = await js<boolean>(`(() => {
            document.querySelector('.msg.user textarea').dispatchEvent(new KeyboardEvent('keydown', { key: 'Escape', bubbles: true }));
            return document.querySelector('.msg.user .msg-body')?.textContent === 'Persistence restart check';
          })()`);
          check('cancel-edit', cancelled);
          await js(`(() => {
            document.querySelector('.msg.user .edit-prompt').click();
            const editor = document.querySelector('.msg.user textarea');
            editor.value = 'Updated after restart';
            editor.dispatchEvent(new KeyboardEvent('keydown', { key: 'Enter', bubbles: true }));
          })()`);
          const replaced = await waitFor(async () => js<boolean>(`document.querySelector('.msg.user .msg-body')?.textContent === 'Updated after restart'
            && document.querySelectorAll('.msg.user').length === 1 && document.querySelectorAll('.msg.assistant.done').length === 1`), 5000);
          check('replace-saved-prompt', replaced);
        }
      }
    }
    if (listed) {
      const archiveViaMenu = async (selector: string, title?: string) => {
        await js(`[...document.querySelectorAll(${JSON.stringify(selector)})].find(row =>
          ${title === undefined} || row.querySelector('.session-name')?.textContent === ${JSON.stringify(title)}
        )?.querySelector('.session-menu')?.click()`);
        await js(`[...document.querySelectorAll('#menu .menu-label')].find(label => label.textContent === 'Archive')?.closest('button')?.click()`);
        return waitFor(async () => {
          const r = await req('saved/list', { archived: true });
          return r.ok && r.result.sessions.some((s: { id: string }) => s.id === savedId)
            && await js<boolean>(`!document.querySelector('dialog[open]') && !document.querySelector('.session-item.active')`);
        }, 5000);
      };
      const openArchiveSettings = async () => {
        await js(`document.querySelector('#welcome-settings').click()`);
        if (!await waitFor(() => js<boolean>(`!!document.querySelector('dialog.settings[open]')`), 5000)) return false;
        await js(`document.querySelector('[role="tab"][data-tab="archive"]').click()`);
        return waitFor(() => js<boolean>(`!!document.querySelector('.archive-row')`), 5000);
      };
      const archived = await archiveViaMenu('.session-item.active');
      check('archive-live-session-without-confirmation', archived);
      const archiveOpened = archived && await openArchiveSettings();
      check('archived-session-in-settings', archiveOpened);
      if (archiveOpened) {
        const title = await js<string>(`document.querySelector('.archive-title').textContent`);
        await js(`document.querySelector('.archive-title').click()`);
        const previewed = await waitFor(() => js<boolean>(`document.querySelector('dialog[open]:not(.settings) .imported-transcript')?.textContent.includes('Hello from fake Codex.')`), 5000);
        check('archived-session-preview', previewed);
        await js(`document.querySelector('dialog[open]:not(.settings) .dialog-header button')?.click()`);
        await js(`document.querySelector('.archive-row button[aria-label^="Restore "]').click()`);
        const restored = await waitFor(() => js<boolean>(`!document.querySelector('.archive-row')
          && [...document.querySelectorAll('.session-item .session-name')].some(name => name.textContent === ${JSON.stringify(title)})`), 5000);
        check('archive-restore-to-sidebar', restored);
        await js(`document.querySelector('dialog.settings .dialog-header button').click()`);
        const rearchived = restored && await archiveViaMenu('.session-item', title);
        if (rearchived && await openArchiveSettings()) {
          await js(`document.querySelector('.archive-row button[aria-label^="Delete "]').click()`);
          check('archive-delete-confirmation', await js<boolean>(`document.querySelector('dialog[open]:not(.settings) h2')?.textContent === 'Delete saved session?'`));
          await js(`[...document.querySelectorAll('dialog[open]:not(.settings) button')].find(b => b.textContent === 'Cancel')?.click()`);
          await waitFor(() => js<boolean>(`document.querySelectorAll('dialog').length === 1`), 5000);
          await js(`document.querySelector('.archive-toolbar button.danger').click()`);
          check('archive-delete-all-confirmation', await js<boolean>(`document.querySelector('dialog[open]:not(.settings) h2')?.textContent === 'Delete all archived sessions?'`));
          await js(`document.querySelector('dialog[open]:not(.settings) button.danger')?.click()`);
          check('archive-delete-all-hides-button', await waitFor(() => js<boolean>(`document.querySelector('.archive-toolbar button.danger').hidden`), 5000));
          check('archive-deleted-from-settings', await waitFor(() => js<boolean>(`!!document.querySelector('dialog.settings[open]') && !document.querySelector('.archive-row')`), 5000));
        } else {
          check('archive-closed-session', false);
        }
      }
    }
    await desktop.server?.stop();
  }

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
