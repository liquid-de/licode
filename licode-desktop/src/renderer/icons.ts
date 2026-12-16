// SPDX-License-Identifier: GPL-3.0-or-later
// SPDX-FileCopyrightText: 2026 Licode contributors

// Small line icons, drawn in the text colour (24-unit grid, 1.6 stroke).

const SVG_NS = 'http://www.w3.org/2000/svg';

const PATHS: Record<string, string[]> = {
  sidebar: ['M4 5h16v14H4z', 'M9.5 5v14'],
  panel: ['M4 5h16v14H4z', 'M14.5 5v14'],
  plus: ['M12 5v14', 'M5 12h14'],
  chat: ['M5 6h14v9H10l-4 3v-3H5z'],
  folder: ['M3.5 7.5V18h17V9h-8.5l-2-2.5h-6.5z'],
  gear: [
    'M12 9.2a2.8 2.8 0 1 0 0 5.6 2.8 2.8 0 0 0 0-5.6z',
    'M12 3.5v2.2M12 18.3v2.2M3.5 12h2.2M18.3 12h2.2M6 6l1.6 1.6M16.4 16.4L18 18M6 18l1.6-1.6M16.4 7.6L18 6',
  ],
  chevron: ['M8 10l4 4 4-4'],
  more: ['M6 12h.01', 'M12 12h.01', 'M18 12h.01'],
  send: ['M12 18V6', 'M7 11l5-5 5 5'],
  stop: ['M8 8h8v8H8z'],
  close: ['M7 7l10 10', 'M17 7L7 17'],
  runtime: ['M4.5 6h15v12h-15z', 'M8 10l2.5 2-2.5 2', 'M12.5 14.5H16'],
  shield: ['M12 3.5l7 2.8v5.2c0 4.2-3 7.2-7 9-4-1.8-7-4.8-7-9V6.3z'],
  diff: ['M6 3.5h8.5L19 8v12.5H6z', 'M12.5 8.5v5', 'M10 11h5', 'M10 16.5h5'],
  gauge: ['M4.5 16a7.5 7.5 0 1 1 15 0', 'M12 16l3.5-4.5'],
  events: ['M5 7h14', 'M5 12h14', 'M5 17h9'],
  refresh: ['M18.5 9A7 7 0 1 0 19 13', 'M19 4.5V9h-4.5'],
  state: ['M12 8v4l2.5 2.5', 'M12 4.5a7.5 7.5 0 1 1 0 15 7.5 7.5 0 0 1 0-15z'],
};

export function icon(name: keyof typeof PATHS | string, label?: string): SVGSVGElement {
  const svg = document.createElementNS(SVG_NS, 'svg');
  svg.setAttribute('viewBox', '0 0 24 24');
  svg.setAttribute('class', `icon icon-${name}`);
  svg.setAttribute('fill', 'none');
  svg.setAttribute('stroke', 'currentColor');
  svg.setAttribute('stroke-width', name === 'more' ? '2.6' : '1.6');
  svg.setAttribute('stroke-linecap', 'round');
  svg.setAttribute('stroke-linejoin', 'round');
  if (label) {
    svg.setAttribute('role', 'img');
    svg.setAttribute('aria-label', label);
  } else {
    svg.setAttribute('aria-hidden', 'true');
  }
  for (const d of PATHS[name] ?? []) {
    const p = document.createElementNS(SVG_NS, 'path');
    p.setAttribute('d', d);
    svg.appendChild(p);
  }
  return svg;
}
