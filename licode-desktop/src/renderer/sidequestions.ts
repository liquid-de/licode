// SPDX-License-Identifier: GPL-3.0-or-later
// SPDX-FileCopyrightText: 2026 Licode contributors

// The `/btw` pane: quick questions about the conversation, asked beside it
// while the work goes on. Answers come from the runtime without tools and
// never join the conversation; the pane keeps them in memory only, and sends
// the earlier ones back as context for the next question.

import { SIDE_QUESTION_LIMITS } from '../shared/protocol';
import { clear, h, visibleText } from './dom';
import { cancelDictation, dictationControl, finishDictation } from './dictation';
import { icon } from './icons';
import { copyButton, renderMarkdown, type Copier, type LinkOpener } from './markdown';

export interface SideExchange {
  question: string;
  response: string;
}

export type SideAskResult = { ok: true; requestId: string } | { ok: false; error: string };

export interface SidePaneDeps {
  ask(question: string, history: SideExchange[]): Promise<SideAskResult>;
  openLink: LinkOpener;
  copy: Copier;
  // Called after the pane opens or closes, so the layout can follow.
  toggled(open: boolean): void;
}

interface Entry {
  question: string;
  requestId: string | null; // null until the server accepted the question
  response?: string;
  error?: string;
}

// Matches `/btw` with or without a question after it.
export function parseBtw(text: string): string | null {
  const m = /^\s*\/btw(?:\s+([\s\S]*))?$/.exec(text);
  return m ? (m[1] ?? '').trim() : null;
}

export class SidePane {
  readonly el: HTMLElement;
  private isOpen = false;
  private entries: Entry[] = [];
  // Answers that arrived before the request's own reply.
  private early = new Map<string, { text?: string; error?: string }>();
  private log: HTMLElement;
  private input: HTMLTextAreaElement;
  private send: HTMLButtonElement;
  private unavailable = '';

  constructor(private deps: SidePaneDeps) {
    this.input = h('textarea', { class: 'side-pane-input', 'aria-label': 'Side question' });
    this.input.rows = 1;
    this.input.placeholder = 'Ask a side question';
    const fit = () => {
      this.input.style.height = 'auto';
      this.input.style.height = `${Math.min(this.input.scrollHeight, window.innerHeight / 4)}px`;
    };
    this.input.addEventListener('input', () => {
      fit();
      this.updateSend();
    });
    this.input.addEventListener('keydown', (e) => {
      if (e.isComposing) return;
      if (e.key === 'Enter' && !e.shiftKey && !e.altKey) {
        e.preventDefault();
        if (!e.repeat) void this.submit();
      } else if (e.key === 'Escape' && !e.ctrlKey && !e.altKey && !e.shiftKey && !e.metaKey) {
        // Not the window's Escape, which would interrupt the turn.
        e.preventDefault();
        e.stopPropagation();
        this.close();
      }
    });
    const dictation = dictationControl(this.input);
    this.send = h('button', {
      class: 'round-button send', tooltip: 'Ask (Enter; Shift+Enter for a new line)', 'aria-label': 'Ask', disabled: true,
      onclick: () => void this.submit(),
    }, icon('send'));
    this.log = h('div', { class: 'side-pane-log', role: 'log', 'aria-live': 'polite', 'aria-label': 'Side questions and answers' });
    const clearButton = h('button', {
      class: 'tool-button small-icon', tooltip: 'Clear side questions', 'aria-label': 'Clear side questions',
      onclick: () => this.reset(),
    }, icon('trash'));
    const closeButton = h('button', {
      class: 'tool-button small-icon', tooltip: 'Close (Esc)', 'aria-label': 'Close side questions',
      onclick: () => this.close(),
    }, icon('close'));
    this.el = h(
      'aside',
      { class: 'side-pane', 'aria-label': 'Side questions' },
      h('header', { class: 'side-pane-header' },
        h('div', { class: 'side-pane-title' }, h('span', null, 'By the way'), h('span', { class: 'muted small' }, 'Not added to the conversation')),
        clearButton, closeButton),
      this.log,
      h('div', { class: 'side-pane-composer composer' },
        h('div', { class: 'composer-box' },
          this.input,
          h('div', { class: 'composer-tools' }, dictation.bar, h('div', { class: 'composer-right' }, dictation.control, this.send)))),
    );
    requestAnimationFrame(fit);
    this.render();
  }

  get open(): boolean {
    return this.isOpen;
  }

  private get pending(): boolean {
    return this.entries.some((e) => e.response === undefined && e.error === undefined);
  }

  show(focus = true): void {
    if (!this.isOpen) {
      this.isOpen = true;
      this.deps.toggled(true);
    }
    if (focus) requestAnimationFrame(() => this.input.focus());
  }

  close(): void {
    if (!this.isOpen) return;
    cancelDictation();
    this.isOpen = false;
    this.deps.toggled(false);
  }

  toggle(): void {
    if (this.isOpen) this.close();
    else this.show();
  }

  // Why questions can't be asked now (the session ended), or '' when they can.
  setUnavailable(reason: string): void {
    if (this.unavailable === reason) return;
    this.unavailable = reason;
    this.input.disabled = !!reason;
    this.input.placeholder = reason || 'Ask a side question';
    this.updateSend();
  }

  // A new conversation: the earlier questions no longer apply.
  reset(): void {
    this.entries = [];
    this.early.clear();
    this.render();
  }

  // The session stopped: questions still waiting get no answer.
  failPending(message: string): void {
    for (const e of this.entries) {
      if (e.response === undefined && e.error === undefined) e.error = message;
    }
    this.render();
  }

  answer(requestId: string, text?: string, error?: string): void {
    const entry = this.entries.find((e) => e.requestId === requestId);
    if (!entry) {
      this.early.set(requestId, { text, error });
      return;
    }
    if (entry.response !== undefined || entry.error !== undefined) return;
    if (text !== undefined && !error) entry.response = text;
    else entry.error = error || 'No answer';
    this.render();
  }

  async ask(question: string): Promise<void> {
    question = question.trim();
    if (!question || this.pending) return;
    if (this.unavailable) {
      this.entries.push({ question, requestId: null, error: this.unavailable });
      this.render();
      return;
    }
    if (question.length > SIDE_QUESTION_LIMITS.questionChars) {
      this.entries.push({ question: question.slice(0, 200), requestId: null, error: 'The question is too long.' });
      this.render();
      return;
    }
    const history = this.history();
    const entry: Entry = { question, requestId: null };
    this.entries.push(entry);
    this.render();
    const r = await this.deps.ask(question, history);
    if (!this.entries.includes(entry)) return; // cleared meanwhile
    if (!r.ok) {
      entry.error = r.error;
    } else {
      entry.requestId = r.requestId;
      const early = this.early.get(r.requestId);
      if (early) {
        this.early.delete(r.requestId);
        this.answer(r.requestId, early.text, early.error);
        return;
      }
    }
    this.render();
  }

  private async submit(): Promise<void> {
    if (this.pending || this.input.disabled) return;
    await finishDictation(this.input);
    const text = this.input.value;
    if (!text.trim()) return;
    this.input.value = '';
    this.input.dispatchEvent(new Event('input'));
    await this.ask(text);
  }

  // The newest answered questions that fit the server's limits.
  private history(): SideExchange[] {
    const out: SideExchange[] = [];
    for (const e of this.entries) {
      if (e.response === undefined) continue;
      out.push({ question: e.question, response: e.response.slice(0, SIDE_QUESTION_LIMITS.responseChars) });
    }
    return out.slice(-SIDE_QUESTION_LIMITS.history);
  }

  private updateSend(): void {
    this.send.disabled = this.pending || !!this.unavailable || !this.input.value.trim();
  }

  private render(): void {
    clear(this.log);
    if (!this.entries.length) {
      this.log.appendChild(h('p', { class: 'side-pane-empty muted small' },
        'Ask about the work in progress without interrupting it. Answers use the conversation so far, run no tools and are not saved.'));
    }
    for (const e of this.entries) {
      const body = e.response !== undefined
        ? h('div', { class: 'msg-body' }, renderMarkdown(e.response, this.deps.openLink, this.deps.copy))
        : e.error !== undefined
          ? h('div', { class: 'msg-body plain side-pane-error' }, visibleText(e.error))
          : h('div', { class: 'turn-activity' }, icon('sparkle'), h('span', { class: 'activity-label' }, 'Thinking'));
      const response = e.response;
      this.log.append(
        h('div', { class: 'msg user' }, h('div', { class: 'msg-body' }, visibleText(e.question))),
        h('div', { class: 'msg assistant side-pane-answer' }, body,
          response !== undefined ? h('div', { class: 'msg-actions' }, copyButton('tool-button', () => response, this.deps.copy, false)) : null),
      );
    }
    this.updateSend();
    this.log.scrollTop = this.log.scrollHeight;
  }
}
