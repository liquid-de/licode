// SPDX-License-Identifier: GPL-3.0-or-later
// SPDX-FileCopyrightText: 2026 Licode contributors

// A small Markdown renderer for assistant text. The text is untrusted: it
// is parsed into DOM nodes whose content is always set as text, never as
// HTML. Supported: paragraphs, headings, fenced code, block quotes, lists,
// horizontal rules, tables, inline code, bold, italics and links (opened only in
// the person's browser, through the bridge, for http and https).

import { h, visibleText } from './dom';
import { icon } from './icons';

export type LinkOpener = (url: string) => void;
// Copies a code block's text; resolves true when it reached the clipboard.
export type Copier = (text: string) => Promise<boolean>;

// A Copy button that says "Copied" for a moment after it worked.
export function copyButton(className: string, text: () => string, copy: Copier, withLabel = true): HTMLButtonElement {
  const label = withLabel ? h('span', null, 'Copy') : null;
  const b = h('button', { class: className, type: 'button', tooltip: 'Copy', 'aria-label': 'Copy' }, icon('copy'), label);
  let timer = 0;
  b.addEventListener('click', async () => {
    if (!(await copy(text()))) return;
    b.replaceChildren(icon('check'), ...(withLabel ? [h('span', null, 'Copied')] : []));
    window.clearTimeout(timer);
    timer = window.setTimeout(() => b.replaceChildren(icon('copy'), ...(label ? [label] : [])), 1500);
  });
  return b;
}

function inline(text: string, openLink: LinkOpener): Node[] {
  const out: Node[] = [];
  // `code`, **bold**, *em* / _em_, [label](url), <https://...>
  const re = /(`+)([\s\S]*?[^`])\1(?!`)|\*\*([^*\n]+)\*\*|__([^_\n]+)__|\*([^*\n]+)\*|(?<![\w])_([^_\n]+)_(?![\w])|\[([^\]\n]+)\]\(([^)\s]+)\)|<(https?:\/\/[^>\s]+)>/g;
  let last = 0;
  let m: RegExpExecArray | null;
  const pushText = (t: string) => {
    if (t) out.push(document.createTextNode(visibleText(t)));
  };
  while ((m = re.exec(text)) !== null) {
    pushText(text.slice(last, m.index));
    last = m.index + m[0].length;
    if (m[2] !== undefined) out.push(h('code', null, visibleText(m[2])));
    else if (m[3] !== undefined || m[4] !== undefined) out.push(h('strong', null, ...inline((m[3] ?? m[4])!, openLink)));
    else if (m[5] !== undefined || m[6] !== undefined) out.push(h('em', null, ...inline((m[5] ?? m[6])!, openLink)));
    else if (m[7] !== undefined) out.push(link(m[7], m[8]!, openLink));
    else if (m[9] !== undefined) out.push(link(m[9], m[9], openLink));
  }
  pushText(text.slice(last));
  return out;
}

function link(label: string, url: string, openLink: LinkOpener): Node {
  let safe = false;
  try {
    const u = new URL(url);
    safe = u.protocol === 'https:' || u.protocol === 'http:';
  } catch {
    safe = false;
  }
  if (!safe) return document.createTextNode(visibleText(`${label} (${url})`));
  // Not an <a href>: the renderer never navigates. The bridge opens it.
  const a = h('span', { class: 'md-link', role: 'link', tabindex: 0, tooltip: url }, visibleText(label));
  const open = () => openLink(url);
  a.addEventListener('click', open);
  a.addEventListener('keydown', (e) => {
    if (e.key === 'Enter') open();
  });
  return a;
}

function tableCells(line: string): string[] | null {
  if (!line.includes('|')) return null;
  const row = line.trim();
  const cells: string[] = [];
  let cell = '';
  for (const part of row.match(/\\.|[^\\|]+|[\\|]/g) ?? []) {
    if (part === '|') {
      cells.push(cell.trim());
      cell = '';
    } else {
      cell += part === '\\|' ? '|' : part;
    }
  }
  if (!cells.length) return null;
  if (row.startsWith('|')) cells.shift();
  if (cell) cells.push(cell.trim());
  return cells.length ? cells : null;
}

export function renderMarkdown(source: string, openLink: LinkOpener, copy?: Copier): DocumentFragment {
  const frag = document.createDocumentFragment();
  const lines = source.replace(/\r\n?/g, '\n').split('\n');
  let i = 0;
  let paragraph: string[] = [];
  const flush = () => {
    if (paragraph.length) {
      const p = h('p');
      paragraph.forEach((line, idx) => {
        if (idx > 0) p.appendChild(h('br'));
        for (const n of inline(line, openLink)) p.appendChild(n);
      });
      frag.appendChild(p);
      paragraph = [];
    }
  };
  while (i < lines.length) {
    const line = lines[i]!;
    const fence = /^\s*(```+|~~~+)\s*([\w+.-]*)\s*$/.exec(line);
    if (fence) {
      flush();
      const marker = fence[1]!;
      const body: string[] = [];
      i++;
      while (i < lines.length && !lines[i]!.trim().startsWith(marker)) body.push(lines[i++]!);
      i++; // closing fence
      const text = body.join('\n');
      const code = h('code', null, visibleText(text));
      if (fence[2]) code.dataset.lang = fence[2];
      const pre = h('pre', { class: 'md-code' }, code);
      // Open WebUI's code block: the language and Copy above the code.
      frag.appendChild(
        h(
          'div',
          { class: 'code-block' },
          h('div', { class: 'code-head' }, h('span', { class: 'code-lang' }, visibleText(fence[2] ?? '')), copy ? copyButton('code-copy', () => text, copy) : null),
          pre,
        ),
      );
      continue;
    }
    const heading = /^(#{1,6})\s+(.*)$/.exec(line);
    if (heading) {
      flush();
      const level = Math.min(6, heading[1]!.length + 2); // keep headings modest
      const el = document.createElement(`h${level}`);
      for (const n of inline(heading[2]!, openLink)) el.appendChild(n);
      frag.appendChild(el);
      i++;
      continue;
    }
    if (/^\s*([-*_])(\s*\1){2,}\s*$/.test(line)) {
      flush();
      frag.appendChild(h('hr'));
      i++;
      continue;
    }
    if (/^\s*>/.test(line)) {
      flush();
      const quoted: string[] = [];
      while (i < lines.length && /^\s*>/.test(lines[i]!)) quoted.push(lines[i++]!.replace(/^\s*>\s?/, ''));
      const bq = h('blockquote');
      bq.appendChild(renderMarkdown(quoted.join('\n'), openLink, copy));
      frag.appendChild(bq);
      continue;
    }
    const item = /^(\s*)([-*+]|\d+[.)])\s+(.*)$/.exec(line);
    if (item) {
      flush();
      const ordered = /\d/.test(item[2]!);
      const list = h(ordered ? 'ol' : 'ul');
      while (i < lines.length) {
        const m = /^(\s*)([-*+]|\d+[.)])\s+(.*)$/.exec(lines[i]!);
        if (!m || /\d/.test(m[2]!) !== ordered) break;
        const li = h('li');
        const content = [m[3]!];
        i++;
        // Continuation lines indented under the item.
        while (i < lines.length && /^\s{2,}\S/.test(lines[i]!) && !/^\s*([-*+]|\d+[.)])\s+/.test(lines[i]!))
          content.push(lines[i++]!.trim());
        content.forEach((c, idx) => {
          if (idx > 0) li.appendChild(h('br'));
          for (const n of inline(c, openLink)) li.appendChild(n);
        });
        list.appendChild(li);
      }
      frag.appendChild(list);
      continue;
    }
    if (!line.trim()) {
      flush();
      i++;
      continue;
    }
    const header = tableCells(line);
    const delimiter = header && i + 1 < lines.length ? tableCells(lines[i + 1]!) : null;
    if (header && delimiter?.length === header.length && delimiter.every((cell) => /^:?-+:?$/.test(cell))) {
      flush();
      const alignments = delimiter.map((cell) => cell.endsWith(':') ? cell.startsWith(':') ? 'center' : 'right' : 'left');
      const row = (tag: 'th' | 'td', cells: string[]) => h('tr', null, ...alignments.map((align, index) =>
        h(tag, { class: `md-align-${align}` }, ...inline(cells[index] ?? '', openLink)),
      ));
      const body = h('tbody');
      i += 2;
      while (i < lines.length) {
        const cells = tableCells(lines[i]!);
        if (!cells) break;
        body.appendChild(row('td', cells));
        i++;
      }
      frag.appendChild(h('div', { class: 'md-table' }, h('table', null, h('thead', null, row('th', header)), body)));
      continue;
    }
    paragraph.push(line);
    i++;
  }
  flush();
  return frag;
}
