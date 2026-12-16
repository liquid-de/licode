// SPDX-License-Identifier: GPL-3.0-or-later
// SPDX-FileCopyrightText: 2026 Licode contributors

// A small Markdown renderer for assistant text. The text is untrusted: it
// is parsed into DOM nodes whose content is always set as text, never as
// HTML. Supported: paragraphs, headings, fenced code, block quotes, lists,
// horizontal rules, inline code, bold, italics and links (opened only in
// the person's browser, through the bridge, for http and https).

import { h, visibleText } from './dom';

export type LinkOpener = (url: string) => void;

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
  const a = h('span', { class: 'md-link', role: 'link', tabindex: 0, title: url }, visibleText(label));
  const open = () => openLink(url);
  a.addEventListener('click', open);
  a.addEventListener('keydown', (e) => {
    if (e.key === 'Enter') open();
  });
  return a;
}

export function renderMarkdown(source: string, openLink: LinkOpener): DocumentFragment {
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
      const code = h('code', null, visibleText(body.join('\n')));
      if (fence[2]) code.dataset.lang = fence[2];
      frag.appendChild(h('pre', { class: 'md-code' }, code));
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
      bq.appendChild(renderMarkdown(quoted.join('\n'), openLink));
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
    paragraph.push(line);
    i++;
  }
  flush();
  return frag;
}
