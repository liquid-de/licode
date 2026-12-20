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

const BAR_WIDTH = 2;
const BAR_GAP = 3.5;
const BAR_STEP = BAR_WIDTH + BAR_GAP;
const MIN_BAR_HEIGHT = 2;
const MAX_BAR_HEIGHT = 18;
const SAMPLE_INTERVAL_MS = 65;

export interface DictationElements {
  bar: HTMLElement;
  control: HTMLElement;
}

export function dictationControl(input: HTMLTextAreaElement): DictationElements {
  const button = h('button', {
    type: 'button',
    class: 'round-button dictation',
    disabled: input.disabled,
    'aria-label': 'Start dictation',
    'aria-pressed': 'false',
    tooltip: 'Start local dictation (audio stays on this device)',
  }, icon('microphone'));
  const status = h('span', { class: 'dictation-status', 'aria-live': 'polite' });
  const liveDot = h('span', {
    class: 'dictation-live-dot',
    role: 'status',
    'aria-label': 'Microphone live. Local dictation: audio stays on this device.',
    tooltip: 'Microphone live · local dictation, audio stays on this device',
  });
  const canvas = h('canvas', { class: 'dictation-waveform', 'aria-hidden': 'true' }) as HTMLCanvasElement;
  const bar = h('div', { class: 'dictation-bar', hidden: true }, liveDot, canvas);
  const control = h('div', { class: 'dictation-control' }, status, button);

  let recorder: MediaRecorder | undefined;
  let stream: MediaStream | undefined;
  let audioContext: AudioContext | undefined;
  let analyser: AnalyserNode | undefined;
  let samples: Float32Array<ArrayBuffer> | undefined;
  let rafId: number | undefined;
  let resizeObserver: ResizeObserver | undefined;
  let timer: number | undefined;
  let finishPromise: Promise<void> | undefined;
  let resolveFinish: (() => void) | undefined;
  let transcribing = false;
  let generation = 0;
  let history: number[] = [];
  let smoothedLevel = 0;
  let lastSampleTime = 0;

  const observer = new MutationObserver(() => {
    if (!input.isConnected || (!transcribing && input.disabled) || input.closest('[hidden]')) cancel();
  });

  function setTranscribingUI(on: boolean): void {
    transcribing = on;
    const composerBox = input.closest('.composer-box');
    composerBox?.classList.toggle('transcribing', on);
    if (on) {
      if (input.dataset.prevDisabled === undefined) input.dataset.prevDisabled = input.disabled ? '1' : '0';
      input.disabled = true;
      for (const b of composerBox?.querySelectorAll<HTMLButtonElement>('button') ?? []) {
        if (b.dataset.dictPrevDisabled === undefined) b.dataset.dictPrevDisabled = b.disabled ? '1' : '0';
        b.disabled = true;
      }
    } else {
      if (input.dataset.prevDisabled !== undefined) {
        input.disabled = input.dataset.prevDisabled === '1';
        delete input.dataset.prevDisabled;
      }
      for (const b of composerBox?.querySelectorAll<HTMLButtonElement>('button') ?? []) {
        if (b.dataset.dictPrevDisabled !== undefined) {
          b.disabled = b.dataset.dictPrevDisabled === '1';
          delete b.dataset.dictPrevDisabled;
        }
      }
    }
  }

  function setDictatingUI(live: boolean): void {
    const composerBox = input.closest('.composer-box');
    composerBox?.classList.toggle('dictating', live);
    bar.hidden = !live;
    input.classList.toggle('dictation-interim', live);
    button.classList.toggle('stop', live);
    button.replaceChildren(icon(live ? 'stop' : 'microphone'));
    button.setAttribute('aria-pressed', live ? 'true' : 'false');
    button.setAttribute('aria-label', live ? 'Stop dictation' : 'Start dictation');
    button.dataset.tooltip = live ? 'Stop dictation' : 'Start local dictation (audio stays on this device)';
  }

  function stopWaveform(): void {
    if (rafId !== undefined) {
      window.cancelAnimationFrame(rafId);
      rafId = undefined;
    }
    resizeObserver?.disconnect();
    resizeObserver = undefined;
    analyser = undefined;
    samples = undefined;
    history = [];
    smoothedLevel = 0;
    if (audioContext) {
      void audioContext.close().catch(() => {});
      audioContext = undefined;
    }
  }

  function release(): void {
    window.clearTimeout(timer);
    timer = undefined;
    stopWaveform();
    stream?.getTracks().forEach((track) => track.stop());
    stream = undefined;
    window.removeEventListener('beforeunload', cancel);
    window.removeEventListener('pagehide', cancel);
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
    setTranscribingUI(false);
    setDictatingUI(false);
    button.disabled = input.disabled || !!input.closest('.composer-box.sending');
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

  function startWaveform(audio: MediaStream): void {
    const Ctor = window.AudioContext;
    if (!Ctor) return;
    audioContext = new Ctor();
    const source = audioContext.createMediaStreamSource(audio);
    analyser = audioContext.createAnalyser();
    analyser.fftSize = 256;
    source.connect(analyser);
    samples = new Float32Array(new ArrayBuffer(analyser.fftSize * Float32Array.BYTES_PER_ELEMENT));
    history = [];
    smoothedLevel = 0;
    lastSampleTime = performance.now();

    const draw = (now: number) => {
      if (!analyser || !samples) return;
      rafId = window.requestAnimationFrame(draw);
      const rect = canvas.getBoundingClientRect();
      const cssW = Math.max(1, Math.round(rect.width));
      const cssH = Math.max(1, Math.round(rect.height));
      const dpr = Math.max(1, window.devicePixelRatio || 1);
      const pxW = Math.round(cssW * dpr);
      const pxH = Math.round(cssH * dpr);
      if (canvas.width !== pxW || canvas.height !== pxH) {
        canvas.width = pxW;
        canvas.height = pxH;
      }
      const ctx = canvas.getContext('2d');
      if (!ctx) return;

      analyser.getFloatTimeDomainData(samples);
      let sum = 0;
      for (let i = 0; i < samples.length; i++) {
        const v = samples[i]!;
        sum += v * v;
      }
      const rms = Math.sqrt(sum / samples.length);
      const noiseFloor = 0.012;
      const normalized = rms <= noiseFloor ? 0 : Math.min(1, Math.pow((rms - noiseFloor) / 0.25, 0.7));
      smoothedLevel = smoothedLevel + (normalized - smoothedLevel) * 0.35;

      const color = getComputedStyle(canvas).color || '#888';
      ctx.setTransform(dpr, 0, 0, dpr, 0, 0);
      ctx.clearRect(0, 0, cssW, cssH);

      if (window.matchMedia('(prefers-reduced-motion: reduce)').matches) {
        const trackH = 4;
        const y = (cssH - trackH) / 2;
        ctx.fillStyle = color;
        ctx.globalAlpha = 0.25;
        ctx.beginPath();
        ctx.roundRect(0, y, cssW, trackH, trackH / 2);
        ctx.fill();
        ctx.globalAlpha = 1;
        const meterW = Math.max(trackH, smoothedLevel * cssW);
        ctx.beginPath();
        ctx.roundRect(0, y, meterW, trackH, trackH / 2);
        ctx.fill();
        return;
      }

      const capacity = Math.ceil(cssW / BAR_STEP) + 2;
      if (history.length === 0) {
        history = new Array<number>(capacity).fill(0);
      }
      if (now - lastSampleTime >= SAMPLE_INTERVAL_MS) {
        const steps = Math.min(4, Math.floor((now - lastSampleTime) / SAMPLE_INTERVAL_MS));
        for (let s = 0; s < steps; s++) history.push(smoothedLevel);
        while (history.length > capacity) history.shift();
        lastSampleTime += steps * SAMPLE_INTERVAL_MS;
      }
      const progress = Math.min(1, Math.max(0, (now - lastSampleTime) / SAMPLE_INTERVAL_MS));
      ctx.fillStyle = color;
      const center = cssH / 2;
      for (let i = history.length - 1; i >= 0; i--) {
        const age = history.length - 1 - i;
        const x = cssW - BAR_WIDTH - age * BAR_STEP - progress * BAR_STEP;
        if (x + BAR_WIDTH < 0) break;
        const level = history[i]!;
        const barH = MIN_BAR_HEIGHT + level * (MAX_BAR_HEIGHT - MIN_BAR_HEIGHT);
        const y = center - barH / 2;
        ctx.beginPath();
        ctx.roundRect(x, y, BAR_WIDTH, barH, BAR_WIDTH / 2);
        ctx.fill();
      }
    };

    if (typeof ResizeObserver !== 'undefined') {
      resizeObserver = new ResizeObserver(() => {});
      resizeObserver.observe(canvas);
    }
    rafId = window.requestAnimationFrame(draw);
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
    window.addEventListener('beforeunload', cancel);
    window.addEventListener('pagehide', cancel);
    button.disabled = true;
    status.textContent = 'Preparing local dictation (first use downloads 148 MB)…';
    try {
      await window.licode.prepareDictation();
      if (attempt !== generation || !input.isConnected) return;
      status.textContent = 'Opening microphone…';
      const audio = await navigator.mediaDevices.getUserMedia({ audio: true });
      if (attempt !== generation || !input.isConnected) {
        audio.getTracks().forEach((track) => track.stop());
        return;
      }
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
        setDictatingUI(false);
        setTranscribingUI(true);
        input.classList.add('dictation-interim');
        status.textContent = 'Transcribing locally…';
        try {
          const bytes = new Uint8Array(await new Blob(chunks).arrayBuffer());
          const text = await window.licode.transcribeAudio(bytes);
          if (attempt !== generation || !input.isConnected) return;
          setTranscribingUI(false);
          if (input.disabled) return;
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
      setDictatingUI(true);
      startWaveform(audio);
      button.disabled = false;
      status.textContent = '';
    } catch (error) {
      if (attempt === generation) {
        reset();
        status.textContent = error instanceof Error ? error.message : 'Microphone unavailable.';
      }
    }
  });
  return { bar, control };
}
