// SPDX-License-Identifier: GPL-3.0-or-later
// SPDX-FileCopyrightText: 2026 Licode contributors

const margin = 6;
const gap = 6;
const tooltip = document.createElement('div');
tooltip.id = 'app-tooltip';
tooltip.className = 'app-tooltip';
tooltip.setAttribute('role', 'tooltip');
tooltip.setAttribute('popover', 'manual');

let anchor: HTMLElement | null = null;
let pressedTarget: HTMLElement | null = null;
let frame = 0;
let layout = '';

function clamp(value: number, min: number, max: number): number {
  return Math.max(min, Math.min(value, max));
}

function place(rect: DOMRect): boolean {
  const width = window.innerWidth - 2 * margin;
  const height = window.innerHeight - 2 * margin;
  const left = clamp(rect.left, margin, margin + width);
  const right = clamp(rect.right, margin, margin + width);
  const top = clamp(rect.top, margin, margin + height);
  const bottom = clamp(rect.bottom, margin, margin + height);
  const areas = [
    { side: 'top', x: margin, y: margin, w: width, h: top - margin - gap },
    { side: 'bottom', x: margin, y: bottom + gap, w: width, h: margin + height - bottom - gap },
    { side: 'right', x: right + gap, y: margin, w: margin + width - right - gap, h: height },
    { side: 'left', x: margin, y: margin, w: left - margin - gap, h: height },
  ].filter((area) => area.w > 0 && area.h > 0);

  tooltip.style.maxWidth = `${Math.min(320, width)}px`;
  tooltip.style.maxHeight = `${height}px`;
  const natural = tooltip.getBoundingClientRect();
  const area = areas.find((a) => natural.width <= a.w && natural.height <= a.h) ??
    areas.sort((a, b) => b.w * b.h - a.w * a.h)[0];
  if (!area) return false;

  tooltip.style.maxWidth = `${Math.min(320, area.w)}px`;
  tooltip.style.maxHeight = `${area.h}px`;
  const size = tooltip.getBoundingClientRect();
  if (size.width > area.w || size.height > area.h) return false;
  const centerX = (left + right - size.width) / 2;
  const centerY = (top + bottom - size.height) / 2;
  const x = area.side === 'left' ? area.x + area.w - size.width : area.side === 'right' ? area.x : centerX;
  const y = area.side === 'top' ? area.y + area.h - size.height : area.side === 'bottom' ? area.y : centerY;
  tooltip.style.left = `${clamp(x, area.x, area.x + area.w - size.width)}px`;
  tooltip.style.top = `${clamp(y, area.y, area.y + area.h - size.height)}px`;
  return true;
}

export function hideTooltip(): void {
  cancelAnimationFrame(frame);
  if (anchor) {
    const descriptions = (anchor.getAttribute('aria-describedby') ?? '').split(/\s+/).filter((id) => id && id !== tooltip.id);
    if (descriptions.length) anchor.setAttribute('aria-describedby', descriptions.join(' '));
    else anchor.removeAttribute('aria-describedby');
  }
  if (tooltip.matches(':popover-open')) tooltip.hidePopover();
  anchor = null;
  layout = '';
}

function update(): void {
  const text = anchor?.dataset.tooltip;
  if (!anchor?.isConnected || !text || !anchor.getClientRects().length || !tooltip.matches(':popover-open')) {
    hideTooltip();
    return;
  }
  const rect = anchor.getBoundingClientRect();
  if (rect.bottom <= 0 || rect.top >= window.innerHeight || rect.right <= 0 || rect.left >= window.innerWidth) {
    hideTooltip();
    return;
  }
  const nextLayout = JSON.stringify([text, rect.x, rect.y, rect.width, rect.height, window.innerWidth, window.innerHeight]);
  if (layout !== nextLayout) {
    tooltip.textContent = text;
    if (!place(rect)) { hideTooltip(); return; }
    layout = nextLayout;
  }
  frame = requestAnimationFrame(update);
}

function show(target: HTMLElement): void {
  if (target === anchor || target === pressedTarget) return;
  hideTooltip();
  if (!target.dataset.tooltip) return;
  anchor = target;
  // A modal dialog is in the top layer; its tooltip must be there too.
  (target.closest('dialog[open]') ?? document.body).appendChild(tooltip);
  const descriptions = (target.getAttribute('aria-describedby') ?? '').split(/\s+/).filter(Boolean);
  target.setAttribute('aria-describedby', [...descriptions, tooltip.id].join(' '));
  tooltip.showPopover();
  update();
}

function targetOf(value: EventTarget | null): HTMLElement | null {
  return value instanceof Element ? value.closest<HTMLElement>('[data-tooltip]') : null;
}

export function initTooltips(): void {
  document.addEventListener('pointerover', (event) => {
    const target = targetOf(event.target);
    if (target && target !== targetOf(event.relatedTarget)) show(target);
  });
  document.addEventListener('pointerout', (event) => {
    const target = targetOf(event.target);
    const related = targetOf(event.relatedTarget);
    if (target === pressedTarget && related !== pressedTarget) pressedTarget = null;
    if (target === anchor && related !== anchor) hideTooltip();
  });
  document.addEventListener('focusin', (event) => {
    const target = targetOf(event.target);
    if (target?.matches(':focus-visible')) show(target);
  });
  document.addEventListener('focusout', (event) => {
    if (targetOf(event.target) === anchor) hideTooltip();
  });
  document.addEventListener('pointerdown', (event) => {
    pressedTarget = targetOf(event.target);
    hideTooltip();
  }, true);
  document.addEventListener('click', hideTooltip, true);
  document.addEventListener('contextmenu', hideTooltip, true);
  document.addEventListener('keydown', (event) => {
    pressedTarget = null;
    if (event.key === 'Escape') hideTooltip();
  });
  window.addEventListener('blur', hideTooltip);
}
