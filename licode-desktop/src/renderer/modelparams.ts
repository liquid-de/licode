// SPDX-License-Identifier: GPL-3.0-or-later
// SPDX-FileCopyrightText: 2026 Licode contributors

// Advanced params for local models, like Open WebUI's: every param is
// "Default" (not sent) until it is given a custom value.

import type { LocalModelParams } from '../shared/protocol';
import { h } from './dom';

export type ParamKind = 'bool' | 'effort' | 'number' | 'integer' | 'stop';

export interface ParamSpec {
  key: keyof LocalModelParams;
  label: string;
  kind: ParamKind;
  min?: number;
  max?: number;
  step?: number;
  fallback: boolean | string | number | string[];
  ollamaUnsupported?: boolean;
}

export const PARAM_SPECS: ParamSpec[] = [
  { key: 'think', label: 'Thinking', kind: 'bool', fallback: false },
  { key: 'reasoning_effort', label: 'Reasoning effort', kind: 'effort', fallback: 'medium' },
  { key: 'temperature', label: 'Temperature', kind: 'number', min: 0, max: 2, step: 0.05, fallback: 0.8 },
  { key: 'top_p', label: 'top_p', kind: 'number', min: 0, max: 1, step: 0.05, fallback: 0.9 },
  { key: 'top_k', label: 'top_k', kind: 'integer', min: 0, max: 1000, step: 1, fallback: 40, ollamaUnsupported: true },
  { key: 'min_p', label: 'min_p', kind: 'number', min: 0, max: 1, step: 0.01, fallback: 0.05, ollamaUnsupported: true },
  { key: 'repeat_penalty', label: 'Repeat penalty', kind: 'number', min: 0, max: 2, step: 0.05, fallback: 1.1, ollamaUnsupported: true },
  { key: 'num_ctx', label: 'Context length (num_ctx)', kind: 'integer', min: 256, max: 131072, step: 256, fallback: 8192, ollamaUnsupported: true },
  { key: 'max_tokens', label: 'Max tokens', kind: 'integer', min: 1, max: 131072, step: 1, fallback: 4096 },
  { key: 'seed', label: 'Seed', kind: 'integer', min: 0, max: 2147483647, step: 1, fallback: 0 },
  { key: 'stop', label: 'Stop sequences', kind: 'stop', fallback: [] },
];

export function countModified(p: LocalModelParams): number {
  return Object.values(p).filter((v) => v !== undefined).length;
}

// A copy without unset values or an empty stop list.
export function cleanedParams(p: LocalModelParams): LocalModelParams {
  const out: Record<string, unknown> = {};
  for (const [k, v] of Object.entries(p)) {
    if (v === undefined) continue;
    if (k === 'stop' && Array.isArray(v) && !v.length) continue;
    out[k] = Array.isArray(v) ? [...v] : v;
  }
  return out as LocalModelParams;
}

export function modelParamsEditor(
  initial: LocalModelParams,
  backend: string,
  onChange: (params: LocalModelParams) => void,
): HTMLElement {
  const current: Record<string, unknown> = { ...cleanedParams(initial) };
  const emit = () => onChange(cleanedParams(current as LocalModelParams));
  const root = h('div', { class: 'model-params' });

  const numberControl = (spec: ParamSpec): HTMLElement => {
    const range = h('input', { type: 'range' });
    const num = h('input', { type: 'number', class: 'model-param-number' });
    for (const input of [range, num]) {
      input.min = String(spec.min ?? 0);
      input.max = String(spec.max ?? 1);
      input.step = String(spec.step ?? 1);
      input.value = String(current[spec.key]);
    }
    const set = (raw: string, from: HTMLInputElement) => {
      let v = Number(raw);
      if (raw.trim() === '' || !Number.isFinite(v)) return;
      if (spec.kind === 'integer') v = Math.round(v);
      v = Math.min(spec.max ?? v, Math.max(spec.min ?? v, v));
      current[spec.key] = v;
      if (from !== range) range.value = String(v);
      if (from !== num) num.value = String(v);
      emit();
    };
    range.addEventListener('input', () => set(range.value, range));
    num.addEventListener('change', () => set(num.value, num));
    return h('div', { class: 'model-param-control' }, range, num);
  };

  const control = (spec: ParamSpec): HTMLElement => {
    const value = current[spec.key];
    if (spec.kind === 'bool') {
      const box = h('input', { type: 'checkbox' });
      box.checked = Boolean(value);
      box.addEventListener('change', () => {
        current[spec.key] = box.checked;
        emit();
      });
      return h('label', { class: 'model-param-control' }, box, 'On');
    }
    if (spec.kind === 'effort') {
      const select = h('select', null, ...['low', 'medium', 'high'].map((e) => h('option', { value: e }, e)));
      select.value = String(value);
      select.addEventListener('change', () => {
        current[spec.key] = select.value;
        emit();
      });
      return h('div', { class: 'model-param-control' }, select);
    }
    if (spec.kind === 'stop') {
      const input = h('input', { type: 'text' });
      input.placeholder = 'Comma-separated, e.g. </s>, User:';
      input.value = (value as string[]).join(', ');
      input.addEventListener('input', () => {
        current[spec.key] = input.value.split(',').map((s) => s.trim().slice(0, 64)).filter(Boolean).slice(0, 8);
        emit();
      });
      return h('div', { class: 'model-param-control' }, input);
    }
    return numberControl(spec);
  };

  const renderRow = (row: HTMLElement, spec: ParamSpec) => {
    const set = current[spec.key] !== undefined;
    const toggle = set
      ? h('button', { type: 'button', class: 'link-button small', 'aria-label': 'Reset to default', onclick: () => {
          delete current[spec.key];
          renderRow(row, spec);
          emit();
        } }, '×')
      : h('button', { type: 'button', class: 'link-button small', tooltip: 'Use a custom value', onclick: () => {
          current[spec.key] = Array.isArray(spec.fallback) ? [...spec.fallback] : spec.fallback;
          renderRow(row, spec);
          emit();
        } }, 'Default');
    const children: Node[] = [h('div', { class: 'model-param-head' }, h('span', { class: 'model-param-label' }, spec.label), toggle)];
    if (set) children.push(control(spec));
    if (set && backend === 'ollama' && spec.ollamaUnsupported)
      children.push(h('p', { class: 'muted small' }, 'Only applied with the Open WebUI backend.'));
    row.replaceChildren(...children);
  };

  for (const spec of PARAM_SPECS) {
    const row = h('div', { class: 'model-param' });
    renderRow(row, spec);
    root.appendChild(row);
  }
  return root;
}
