// SPDX-License-Identifier: GPL-3.0-or-later
// SPDX-FileCopyrightText: 2026 Licode contributors

import type { PromptCommand } from '../shared/protocol';
import { h } from './dom';
import { hideTooltip } from './tooltip';

// Keep the native textarea for editing, selection, IME and multiline input.
// A text-only mirror colours the leading command and shows its argument hint.
export function commandInput(input: HTMLTextAreaElement, commands: PromptCommand[]): HTMLElement {
  const field = h('div', { class: 'command-field' });
  const mirror = h('div', { class: 'command-mirror', 'aria-hidden': 'true' });
  const menu = h('div', { id: `${input.id}-commands`, class: 'command-menu', role: 'listbox', hidden: true });
  field.append(mirror, input, menu);
  input.setAttribute('aria-autocomplete', 'list');
  input.setAttribute('aria-controls', menu.id);
  input.setAttribute('aria-expanded', 'false');
  let matches: PromptCommand[] = [];
  let selected = 0;
  let dismissed = false;

  function close(): void {
    menu.hidden = true;
    input.setAttribute('aria-expanded', 'false');
    input.removeAttribute('aria-activedescendant');
  }

  function select(index: number): void {
    selected = index;
    Array.from(menu.querySelectorAll('[role=option]')).forEach((option, i) => {
      option.setAttribute('aria-selected', String(i === selected));
    });
    const option = menu.querySelectorAll('[role=option]')[selected];
    if (option) {
      input.setAttribute('aria-activedescendant', option.id);
      option.scrollIntoView({ block: 'nearest' });
    }
  }

  function complete(command: PromptCommand): void {
    input.setRangeText(`/${command.name} `, 0, input.value.length, 'end');
    input.focus();
    input.dispatchEvent(new Event('input'));
  }

  function syncScroll(): void {
    mirror.scrollTop = input.scrollTop;
    mirror.scrollLeft = input.scrollLeft;
    mirror.style.right = `${input.offsetWidth - input.clientWidth}px`;
  }

  function update(): void {
    const text = input.value;
    const token = /^\/([^\s/]*)(?=\s|$)/.exec(text)?.[1];
    const command = commands.find((c) => c.name === token);
    input.classList.toggle('has-command', !!command);
    mirror.replaceChildren();
    if (command) {
      const prefix = `/${command.name}`;
      mirror.append(h('span', { class: 'command-accent' }, prefix), text.slice(prefix.length), '\u200b');
      if (text === prefix + ' ' && command.argument_hint) {
        mirror.append(h('span', { class: 'command-hint' }, command.argument_hint));
      }
    }
    syncScroll();
    if (input.disabled || dismissed || document.activeElement !== input || token === undefined || text !== `/${token}`) {
      close();
      return;
    }
    matches = commands.filter((c) => c.name.toLowerCase().startsWith(token.toLowerCase()));
    if (!matches.length) {
      close();
      return;
    }
    menu.replaceChildren(h('div', { class: 'menu-heading' }, 'Commands'));
    matches.forEach((c, i) => {
      const option = h('button', { id: `${menu.id}-${i}`, class: 'command-option', role: 'option', tabindex: -1, tooltip: c.description, onclick: () => complete(c) },
        h('span', null, `/${c.name}`), c.description ? h('span', { class: 'command-description' }, c.description) : null);
      option.addEventListener('mousedown', (e) => e.preventDefault());
      menu.append(option);
    });
    if (menu.hidden) hideTooltip();
    menu.hidden = false;
    input.setAttribute('aria-expanded', 'true');
    select(0);
  }

  input.addEventListener('input', () => { dismissed = false; update(); });
  input.addEventListener('focus', update);
  input.addEventListener('blur', close);
  input.addEventListener('scroll', syncScroll);
  input.addEventListener('keydown', (e) => {
    if (menu.hidden || e.isComposing || e.shiftKey || e.ctrlKey || e.metaKey || e.altKey) return;
    switch (e.key) {
      case 'ArrowDown': select((selected + 1) % matches.length); break;
      case 'ArrowUp': select((selected + matches.length - 1) % matches.length); break;
      case 'Enter':
      case 'Tab': complete(matches[selected]); break;
      case 'Escape': dismissed = true; close(); break;
      default: return;
    }
    e.preventDefault();
    e.stopImmediatePropagation();
  }, true);
  requestAnimationFrame(update);
  return field;
}
