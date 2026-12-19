// SPDX-License-Identifier: GPL-3.0-or-later
// SPDX-FileCopyrightText: 2026 Licode contributors

// DOM building without HTML strings: every piece of text becomes a text
// node, so runtime output can never turn into markup.

export type Child = Node | string | number | null | undefined | false;

export interface Attrs {
  class?: string;
  tooltip?: string;
  role?: string;
  id?: string;
  type?: string;
  disabled?: boolean;
  hidden?: boolean;
  tabindex?: number;
  value?: string;
  for?: string;
  [aria: `aria-${string}`]: string | undefined;
  [data: `data-${string}`]: string | undefined;
  onclick?: (e: MouseEvent) => void;
}

export function h<K extends keyof HTMLElementTagNameMap>(
  tag: K,
  attrs: Attrs | null = null,
  ...children: Child[]
): HTMLElementTagNameMap[K] {
  const el = document.createElement(tag);
  if (attrs) {
    for (const [k, v] of Object.entries(attrs)) {
      if (v === undefined || v === null || v === false) continue;
      if (k === 'onclick') el.addEventListener('click', v as (e: Event) => void);
      else if (k === 'class') el.className = String(v);
      else if (k === 'tooltip') el.dataset.tooltip = String(v);
      else if (k === 'disabled' || k === 'hidden') (el as any)[k] = Boolean(v);
      else if (k === 'value') (el as any).value = String(v);
      else el.setAttribute(k, v === true ? '' : String(v));
    }
  }
  append(el, ...children);
  return el;
}

export function append(el: Node, ...children: Child[]): void {
  for (const c of children) {
    if (c === null || c === undefined || c === false) continue;
    el.appendChild(typeof c === 'string' || typeof c === 'number' ? document.createTextNode(String(c)) : c);
  }
}

export function clear(el: Node): void {
  while (el.firstChild) el.removeChild(el.firstChild);
}

export function $(selector: string): HTMLElement {
  const el = document.querySelector<HTMLElement>(selector);
  if (!el) throw new Error(`missing ${selector}`);
  return el;
}

// Visible symbols for control characters, as the terminal shows them.
export function visibleText(text: string): string {
  return text.replace(/[\u0000-\u0008\u000b\u000c\u000e-\u001f\u007f]/g, (c) =>
    c === '\u007f' ? '␡' : String.fromCharCode(0x2400 + c.charCodeAt(0)),
  );
}
