// SPDX-License-Identifier: GPL-3.0-or-later
// SPDX-FileCopyrightText: 2026 Licode contributors

import { h } from './dom';
import { icon } from './icons';

interface ActiveDictation {
  input: HTMLTextAreaElement;
  cancel: () => void;
  finish: () => Promise<void>;
}

let active: ActiveDictation | undefined;

export function cancelDictation(): void {
  active?.cancel();
}

export async function finishDictation(input: HTMLTextAreaElement): Promise<void> {
  if (!active) return;
  if (active.input !== input) {
    active.cancel();
    return;
  }
  await active.finish();
}

export function dictationControl(input: HTMLTextAreaElement): HTMLElement {
  const button = h('button', { type: 'button', class: 'round-button dictation', disabled: input.disabled,
    'aria-label': 'Start dictation', 'aria-pressed': 'false', tooltip: 'Start dictation' }, icon('microphone'));
  const status = h('span', { class: 'dictation-status', 'aria-live': 'polite' });
  let recorder: MediaRecorder | undefined;
  let stream: MediaStream | undefined;
  let timer: number | undefined;
  let finishPromise: Promise<void> | undefined;
  let resolveFinish: (() => void) | undefined;
  let generation = 0;
  const observer = new MutationObserver(() => { if (!input.isConnected || input.disabled || input.closest('[hidden]')) cancel(); });

  function release(): void {
    window.clearTimeout(timer);
    stream?.getTracks().forEach((track) => track.stop());
    stream = undefined;
  }

  function settle(): void {
    resolveFinish?.();
    resolveFinish = undefined;
    finishPromise = undefined;
  }

  function reset(): void {
    release();
    recorder = undefined;
    observer.disconnect();
    if (active?.cancel === cancel) active = undefined;
    button.disabled = input.disabled;
    button.setAttribute('aria-pressed', 'false');
    button.setAttribute('aria-label', 'Start dictation');
    button.dataset.tooltip = 'Start dictation';
    settle();
  }

  function cancel(): void {
    generation++;
    if (recorder?.state === 'recording') recorder.stop();
    reset();
    status.textContent = '';
  }

  async function finish(): Promise<void> {
    if (recorder?.state === 'recording') {
      button.disabled = true;
      recorder.stop();
      release();
    }
    if (finishPromise) {
      await finishPromise;
    } else {
      cancel();
    }
  }

  button.addEventListener('click', async () => {
    if (recorder?.state === 'recording') {
      button.disabled = true;
      recorder.stop();
      release();
      return;
    }
    cancelDictation();
    const attempt = ++generation;
    active = { input, cancel, finish };
    observer.observe(document.body, { childList: true, subtree: true, attributes: true, attributeFilter: ['disabled', 'hidden'] });
    button.disabled = true;
    status.textContent = 'Preparing dictation (first use downloads 148 MB)…';
    try {
      await window.licode.prepareDictation();
      if (attempt !== generation || !input.isConnected) return;
      status.textContent = 'Opening microphone…';
      const audio = await navigator.mediaDevices.getUserMedia({ audio: true });
      if (attempt !== generation || !input.isConnected) { audio.getTracks().forEach((track) => track.stop()); return; }
      stream = audio;
      recorder = new MediaRecorder(stream, { mimeType: 'audio/webm;codecs=opus' });
      finishPromise = new Promise<void>((resolve) => { resolveFinish = resolve; });
      const chunks: Blob[] = [];
      recorder.ondataavailable = (event) => chunks.push(event.data);
      recorder.onerror = () => {
        if (attempt !== generation) return;
        cancel();
        status.textContent = 'Microphone recording failed.';
      };
      recorder.onstop = async () => {
        if (attempt !== generation) return;
        release();
        button.disabled = true;
        status.textContent = 'Transcribing…';
        try {
          const bytes = new Uint8Array(await new Blob(chunks).arrayBuffer());
          const text = await window.licode.transcribeAudio(bytes);
          if (attempt !== generation || !input.isConnected || input.disabled) return;
          if (text) {
            const start = input.selectionStart;
            const end = input.selectionEnd;
            const prefix = start && !/\s$/.test(input.value.slice(0, start)) ? ' ' : '';
            const suffix = end < input.value.length && !/^\s/.test(input.value.slice(end)) ? ' ' : '';
            input.setRangeText(prefix + text + suffix, start, end, 'end');
            input.dispatchEvent(new Event('input'));
            input.focus();
          }
          status.textContent = text ? '' : 'No speech detected.';
        } catch (error) {
          if (attempt === generation) status.textContent = error instanceof Error ? error.message : String(error);
        } finally {
          if (attempt === generation) reset();
        }
      };
      recorder.start();
      timer = window.setTimeout(() => { if (recorder?.state === 'recording') recorder.stop(); }, 300_000);
      button.disabled = false;
      button.setAttribute('aria-pressed', 'true');
      button.setAttribute('aria-label', 'Stop dictation');
      button.dataset.tooltip = 'Stop dictation';
      status.textContent = 'Recording…';
    } catch (error) {
      if (attempt === generation) {
        reset();
        status.textContent = error instanceof Error ? error.message : 'Microphone unavailable.';
      }
    }
  });
  return h('div', { class: 'dictation-control' }, status, button);
}
