// SPDX-License-Identifier: GPL-3.0-or-later
// SPDX-FileCopyrightText: 2026 Licode contributors

// Small line icons, drawn in the text colour (24-unit grid, 1.5 stroke,
// round caps).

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
  microphone: ['M9 5a3 3 0 0 1 6 0v7a3 3 0 0 1-6 0z', 'M6 11v1a6 6 0 0 0 12 0v-1', 'M12 18v4', 'M9 22h6'],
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
  compose: ['M11 4.5H6.5a2 2 0 0 0-2 2v11a2 2 0 0 0 2 2h11a2 2 0 0 0 2-2V13', 'M17.6 4.4a1.9 1.9 0 0 1 2.7 2.7L12.5 15l-3.5.9.9-3.5z'],
  search: ['M10.5 4.5a6 6 0 1 1 0 12 6 6 0 0 1 0-12z', 'M15 15l4.5 4.5'],
  sliders: ['M5 7h9', 'M18 7h1', 'M16 5v4', 'M5 12h3', 'M12 12h7', 'M10 10v4', 'M5 17h9', 'M18 17h1', 'M16 15v4'],
  copy: ['M9 9h10v10H9z', 'M15 9V5H5v10h4'],
  check: ['M5.5 12.5l4 4 9-9'],
  user: ['M12 12a3.5 3.5 0 1 0 0-7 3.5 3.5 0 0 0 0 7z', 'M5.5 19.5c.8-3.2 3.4-5 6.5-5s5.7 1.8 6.5 5'],
  sparkle: ['M12 3.5c.6 4.4 3.6 7.6 8 8.5-4.4.9-7.4 4.1-8 8.5-.6-4.4-3.6-7.6-8-8.5 4.4-.9 7.4-4.1 8-8.5z'],
  'chevron-right': ['M10 8l4 4-4 4'],
  file: ['M6.5 3.5h7.5l4 4v13h-11.5z', 'M13.5 3.5v4.5h4.5'],
  image: ['M4.5 5.5h15v13h-15z', 'M4.5 15.5l4-4 3.5 3.5 2.5-2.5 5 4.5', 'M15 9.5h.01'],

  // The session panel.
  branch: ['M7 4.5v10', 'M7 19.5a2 2 0 1 0 0-4 2 2 0 0 0 0 4z', 'M17 9.5a2 2 0 1 0 0-4 2 2 0 0 0 0 4z', 'M17 9.5c0 4-4 4.5-9.4 6.8'],
  note: ['M6.5 3.5h7l4 4v13h-11z', 'M13.5 3.5v4h4', 'M9 12h6', 'M9 15.5h6'],
  memory: ['M8 4.5h8a2 2 0 0 1 2 2v13l-6-3.5-6 3.5v-13a2 2 0 0 1 2-2z'],
  plug: ['M9 3.5v4', 'M15 3.5v4', 'M6.5 7.5h11v3a5.5 5.5 0 0 1-11 0z', 'M12 16v4.5'],
  output: ['M6 3.5h8.5L19 8v12.5H6z', 'M9.5 14.5l2.5 2.5 2.5-2.5', 'M12 10v7'],
  layers: ['M12 4l8 4-8 4-8-4z', 'M4 12l8 4 8-4', 'M4 16l8 4 8-4'],
  trash: ['M5 7h14', 'M9.5 7V5h5v2', 'M7 7l.8 12.5h8.4L17 7'],
  archive: ['M4 5h16v4H4z', 'M6 9v10h12V9', 'M10 13h4'],
};

export function icon(name: keyof typeof PATHS | string, label?: string): SVGSVGElement {
  const svg = document.createElementNS(SVG_NS, 'svg');
  svg.setAttribute('viewBox', '0 0 24 24');
  svg.setAttribute('class', `icon icon-${name}`);
  svg.setAttribute('fill', 'none');
  svg.setAttribute('stroke', 'currentColor');
  svg.setAttribute('stroke-width', name === 'more' ? '2.6' : '1.5');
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
