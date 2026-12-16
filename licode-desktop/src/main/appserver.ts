// SPDX-License-Identifier: GPL-3.0-or-later
// SPDX-FileCopyrightText: 2026 Licode contributors

// The main process's connection to one `licode app-server`: JSON-RPC 2.0
// over the child's stdin and stdout, one JSON object per line.
//
// Lifetime: the server stops when its stdin closes, and it asks the kernel
// to signal it if this process dies (PR_SET_PDEATHSIG), so it cannot
// outlive the window. stop() also asks it to shut down and escalates to
// SIGTERM and SIGKILL if it does not exit in time.

import { ChildProcessWithoutNullStreams, spawn } from 'node:child_process';
import { EventEmitter } from 'node:events';
import * as fs from 'node:fs';
import * as path from 'node:path';

import { APP_SERVER_PROTOCOL_VERSION, BridgeResult, Notification, RpcError } from '../shared/protocol';

const MAX_LINE_BYTES = 64 * 1024 * 1024;

// Variables that would change how Electron, Node or the server itself run.
// The server builds the runtime's environment from an allowlist anyway.
const DROPPED_VARIABLES = /^(ELECTRON_|NODE_OPTIONS$|NODE_PATH$|LD_PRELOAD$|LD_LIBRARY_PATH$|LICODE_APP_SERVER$)/;

export function findAppServer(env: NodeJS.ProcessEnv = process.env): string | null {
  const candidates: string[] = [];
  if (env.LICODE_APP_SERVER) candidates.push(env.LICODE_APP_SERVER);
  for (const dir of (env.PATH ?? '').split(':')) {
    if (dir && path.isAbsolute(dir)) candidates.push(path.join(dir, 'licode'));
  }
  for (const c of candidates) {
    if (!path.isAbsolute(c)) continue;
    try {
      fs.accessSync(c, fs.constants.X_OK);
      if (fs.statSync(c).isFile()) return c;
    } catch {
      // try the next one
    }
  }
  return null;
}

interface Pending {
  resolve: (r: BridgeResult) => void;
  timer: NodeJS.Timeout | null;
}

export class AppServerClient extends EventEmitter {
  private child: ChildProcessWithoutNullStreams | null = null;
  private buffer = '';
  private nextId = 1;
  private pending = new Map<number, Pending>();
  private exited = false;
  private stopping = false;
  private stderrTail: string[] = [];
  readonly executable: string;

  constructor(executable: string) {
    super();
    this.executable = executable;
  }

  get pid(): number | undefined {
    return this.child?.pid;
  }

  get running(): boolean {
    return this.child !== null && !this.exited;
  }

  get recentStderr(): string[] {
    return [...this.stderrTail];
  }

  start(): void {
    const env: NodeJS.ProcessEnv = {};
    for (const [k, v] of Object.entries(process.env)) {
      if (!DROPPED_VARIABLES.test(k)) env[k] = v;
    }
    // From "/", so the server never starts inside a project folder.
    const child = spawn(this.executable, ['app-server'], { cwd: '/', env, stdio: ['pipe', 'pipe', 'pipe'] });
    this.child = child;
    child.stdout.setEncoding('utf8');
    child.stderr.setEncoding('utf8');
    child.stdout.on('data', (chunk: string) => this.onData(chunk));
    child.stderr.on('data', (chunk: string) => {
      for (const line of chunk.split('\n')) {
        if (!line.trim()) continue;
        this.stderrTail.push(line.slice(0, 500));
        if (this.stderrTail.length > 20) this.stderrTail.shift();
        process.stderr.write(`licode app-server: ${line}\n`);
      }
    });
    child.stdin.on('error', () => {
      // EPIPE when the server is gone: handled by 'exit'.
    });
    child.on('error', (err) => {
      this.stderrTail.push(String(err));
      this.onExit(null, null);
    });
    child.on('exit', (code, signal) => this.onExit(code, signal));
  }

  async initialize(developerMode: boolean): Promise<BridgeResult> {
    return this.request(
      'initialize',
      {
        protocol_version: APP_SERVER_PROTOCOL_VERSION,
        client: { name: 'licode-desktop', version: '0.1.0' },
        developer_mode: developerMode,
      },
      30000,
    );
  }

  request(method: string, params: Record<string, unknown> = {}, timeoutMs = 0): Promise<BridgeResult> {
    if (!this.child || this.exited) {
      return Promise.resolve({ ok: false, error: { code: -32099, message: 'licode app-server is not running' } });
    }
    const id = this.nextId++;
    return new Promise<BridgeResult>((resolve) => {
      const entry: Pending = { resolve, timer: null };
      if (timeoutMs > 0) {
        entry.timer = setTimeout(() => {
          this.pending.delete(id);
          resolve({ ok: false, error: { code: -32098, message: `licode app-server did not answer ${method}` } });
        }, timeoutMs);
      }
      this.pending.set(id, entry);
      this.child!.stdin.write(JSON.stringify({ jsonrpc: '2.0', id, method, params }) + '\n');
    });
  }

  // Asks the server to stop its runtimes and exit; closes its stdin; then
  // SIGTERM, then SIGKILL. Resolves once the process has exited.
  async stop(graceMs = 4000): Promise<void> {
    if (!this.child || this.exited) return;
    this.stopping = true;
    const child = this.child;
    const exited = new Promise<void>((resolve) => {
      if (this.exited) resolve();
      else child.once('exit', () => resolve());
    });
    const wait = (ms: number) =>
      Promise.race([exited.then(() => true), new Promise<boolean>((r) => setTimeout(() => r(false), ms))]);
    void this.request('shutdown', {}, graceMs);
    child.stdin.end();
    if (await wait(graceMs)) return;
    child.kill('SIGTERM');
    if (await wait(2000)) return;
    child.kill('SIGKILL');
    await exited;
  }

  // For process 'exit': no event loop left, so only a synchronous kill.
  killNow(): void {
    if (this.child && !this.exited) {
      try {
        this.child.kill('SIGTERM');
      } catch {
        // already gone
      }
    }
  }

  private onData(chunk: string): void {
    this.buffer += chunk;
    if (this.buffer.length > MAX_LINE_BYTES) {
      this.emit('protocol-error', 'message too large');
      this.killNow();
      return;
    }
    let nl: number;
    while ((nl = this.buffer.indexOf('\n')) >= 0) {
      const line = this.buffer.slice(0, nl);
      this.buffer = this.buffer.slice(nl + 1);
      if (!line.trim()) continue;
      let msg: any;
      try {
        msg = JSON.parse(line);
      } catch {
        this.emit('protocol-error', 'invalid JSON from licode app-server');
        continue;
      }
      if (msg === null || typeof msg !== 'object' || msg.jsonrpc !== '2.0') continue;
      if (typeof msg.method === 'string') {
        const n: Notification = { method: msg.method, params: msg.params ?? {} };
        this.emit('notification', n);
      } else if (typeof msg.id === 'number') {
        const p = this.pending.get(msg.id);
        if (!p) continue;
        this.pending.delete(msg.id);
        if (p.timer) clearTimeout(p.timer);
        if (msg.error && typeof msg.error === 'object') {
          const e: RpcError = {
            code: Number(msg.error.code) || -32603,
            message: String(msg.error.message ?? 'error'),
          };
          if (msg.error.data && typeof msg.error.data === 'object') e.data = msg.error.data;
          p.resolve({ ok: false, error: e });
        } else {
          p.resolve({ ok: true, result: msg.result });
        }
      }
    }
  }

  private onExit(code: number | null, signal: NodeJS.Signals | null): void {
    if (this.exited) return;
    this.exited = true;
    for (const [, p] of this.pending) {
      if (p.timer) clearTimeout(p.timer);
      p.resolve({ ok: false, error: { code: -32099, message: 'licode app-server stopped' } });
    }
    this.pending.clear();
    this.emit('exit', { code, signal, expected: this.stopping, stderr: this.recentStderr });
  }
}
