// SPDX-License-Identifier: GPL-3.0-or-later
// SPDX-FileCopyrightText: 2026 Licode contributors

// The window's own title bar. The window has no system frame, so this draws
// the title bar the way KWin's Aurorae decoration draws it for other windows
// (/usr/share/kwin/aurorae/aurorae.qml and AuroraeButton.qml):
//
//  - height: Aurorae's (TitleEdgeTop + max(TitleHeight, ButtonHeight × size) +
//    TitleEdgeBottom) plus EXTRA_HEIGHT, with the buttons centred in it: the
//    space above and below them is also the space beside them at both ends
//    (at least TitleEdgeLeft and TitleEdgeRight);
//  - background: the top of the theme's decoration frame (decoration-top
//    without the shadow padding above the window), over decoration-center;
//    inactive and maximized frames when the theme has them;
//  - buttons: kwinrc's order, ButtonWidth × ButtonHeight cells ButtonSpacing
//    apart; each state element (active-center, hover-center, …) stretched over its cell;
//  - caption: the theme's text colours and KDE's title font; the app places
//    it and its tools using the CSS variables set here (--tb-start and
//    --tb-end: where the button groups end).
//
// It also applies KDE's colour scheme for the current mode (light or dark)
// and fonts to the whole page, as CSS variables.
//
// Without an Aurorae theme it paints plain discs on the app's own colours.
//
// Theme SVGs are only ever shown through <img> (data: URLs), where SVG runs no
// script and loads nothing, and are never inserted into this document.

import type {
  AuroraeMetrics,
  DecorationInfo,
  DecorationVariant,
  LicodeBridge,
  Notification,
  Palette,
  WindowAction,
  WindowState,
} from '../shared/protocol';

type Kind = 'close' | 'minimize' | 'maximize';

const KINDS: Record<string, Kind> = { X: 'close', I: 'minimize', A: 'maximize' };
const LABELS: Record<Kind, string> = { close: 'Close', minimize: 'Minimize', maximize: 'Maximize' };

// Used when there is no Aurorae theme: LiquidGlass's values.
const PAINTED_METRICS: AuroraeMetrics = {
  title_edge: { top: 8, bottom: 8, left: 12, right: 12 },
  title_edge_maximized: { top: 8, bottom: 8, left: 12, right: 12 },
  title_border_left: 3,
  title_border_right: 3,
  title_height: 15,
  button_height: 16,
  button_widths: { close: 16, minimize: 16, maximize: 16 },
  button_spacing: 8,
  button_margin_top: 2,
  button_margin_top_maximized: 2,
  padding_top: 0,
  active_text_color: '',
  inactive_text_color: '',
  title_alignment: 'center',
};

interface Box {
  x: number;
  y: number;
  w: number;
  h: number;
}

const SVG_NS = 'http://www.w3.org/2000/svg';
// Elements that draw nothing themselves but that a part may refer to.
const KEEP = new Set(['defs', 'linearGradient', 'radialGradient', 'pattern', 'clipPath', 'mask', 'filter', 'symbol', 'style', 'marker']);
const RASTER_LIMIT = 4096;
// How much taller than KWin's own title bar this one is.
const EXTRA_HEIGHT = 8;

function encodeSvg(text: string): string {
  return 'data:image/svg+xml;charset=utf-8,' + encodeURIComponent(text);
}

function loadImage(url: string): Promise<HTMLImageElement | null> {
  return new Promise((resolve) => {
    const img = new Image();
    img.onload = () => resolve(img);
    img.onerror = () => resolve(null);
    img.src = url;
  });
}

function viewBoxOf(root: Element): Box | null {
  const vb = (root.getAttribute('viewBox') ?? '').trim().split(/[\s,]+/).map(Number);
  if (vb.length === 4 && vb.every(Number.isFinite) && vb[2]! > 0 && vb[3]! > 0) return { x: vb[0]!, y: vb[1]!, w: vb[2]!, h: vb[3]! };
  const w = parseFloat(root.getAttribute('width') ?? '');
  const h = parseFloat(root.getAttribute('height') ?? '');
  return w > 0 && h > 0 ? { x: 0, y: 0, w, h } : null;
}

function hasElement(text: string, id: string): boolean {
  return text.includes(`id="${id}"`) || text.includes(`id='${id}'`);
}

// The theme's SVG reduced to one element: everything else that draws is
// removed, so the image shows only that part.
function isolate(text: string, id: string): { svg: Element; view: Box } | null {
  if (!hasElement(text, id)) return null;
  const doc = new DOMParser().parseFromString(text, 'image/svg+xml');
  const root = doc.documentElement;
  if (doc.getElementsByTagName('parsererror').length || root.namespaceURI !== SVG_NS || root.localName !== 'svg') return null;
  const view = viewBoxOf(root);
  if (!view) return null;
  let el: Element | null = null;
  for (const e of Array.from(root.querySelectorAll('[id]'))) {
    if (e.getAttribute('id') === id) {
      el = e;
      break;
    }
  }
  if (!el) return null;
  for (let node: Element = el; node !== root; node = node.parentElement!) {
    const parent = node.parentElement;
    if (!parent) return null;
    for (const sib of Array.from(parent.children)) if (sib !== node && !KEEP.has(sib.localName)) sib.remove();
    // A layer hidden in the editor still renders as an element in KWin.
    if (parent !== root) {
      parent.removeAttribute('display');
      const style = parent.getAttribute('style');
      if (style) parent.setAttribute('style', style.replace(/display\s*:\s*none\s*;?/g, ''));
    }
  }
  for (const s of Array.from(root.getElementsByTagName('script'))) s.remove();
  return { svg: root, view };
}

// Draws `view` (theme units) of the SVG. Elements may lie outside the
// document's own size, which KWin draws anyway, so the view is set here.
async function raster(svg: Element, view: Box, size?: { w: number; h: number }) {
  const scale = size ? 1 : Math.min(16, RASTER_LIMIT / Math.max(view.w, view.h));
  const W = size ? size.w : Math.max(1, Math.ceil(view.w * scale));
  const H = size ? size.h : Math.max(1, Math.ceil(view.h * scale));
  svg.setAttribute('viewBox', `${view.x} ${view.y} ${view.w} ${view.h}`);
  svg.setAttribute('width', String(view.w));
  svg.setAttribute('height', String(view.h));
  svg.setAttribute('preserveAspectRatio', 'none');
  const img = await loadImage(encodeSvg(new XMLSerializer().serializeToString(svg)));
  if (!img) return null;
  const canvas = document.createElement('canvas');
  canvas.width = W;
  canvas.height = H;
  const ctx = canvas.getContext('2d', { willReadFrequently: true });
  if (!ctx) return null;
  ctx.drawImage(img, 0, 0, W, H);
  return { data: ctx.getImageData(0, 0, W, H).data, W, H, scale };
}

// The element's bounds, as QSvgRenderer::boundsOnElement gives them to
// Aurorae: drawn with everything forced opaque (an invisible frame rectangle
// counts), then the box of what was drawn.
async function bounds(text: string, id: string): Promise<Box | null> {
  const iso = isolate(text, id);
  if (!iso) return null;
  const style = iso.svg.ownerDocument.createElementNS(SVG_NS, 'style');
  style.textContent = '* { opacity: 1 !important; fill: #000 !important; fill-opacity: 1 !important; stroke: none !important; visibility: visible !important; }';
  iso.svg.insertBefore(style, iso.svg.firstChild);
  const find = async (view: Box): Promise<Box | null> => {
    const r = await raster(iso.svg, view);
    if (!r) return null;
    let l = r.W, t = r.H, ri = -1, b = -1;
    for (let y = 0; y < r.H; y++)
      for (let x = 0; x < r.W; x++)
        if (r.data[(y * r.W + x) * 4 + 3]! > 0) {
          if (x < l) l = x;
          if (x > ri) ri = x;
          if (y < t) t = y;
          if (y > b) b = y;
        }
    if (ri < 0) return null;
    return { x: view.x + l / r.scale, y: view.y + t / r.scale, w: (ri - l + 1) / r.scale, h: (b - t + 1) / r.scale };
  };
  // First roughly, over the document and four times its size around it, then
  // closely around what was found.
  const v = iso.view;
  const rough = await find({ x: v.x - 4 * v.w, y: v.y - 4 * v.h, w: 9 * v.w, h: 9 * v.h });
  if (!rough) return null;
  const m = Math.max(9 * v.w, 9 * v.h) / RASTER_LIMIT * 2;
  return find({ x: rough.x - m, y: rough.y - m, w: rough.w + 2 * m, h: rough.h + 2 * m });
}

// An image of one element, cut to `box` (theme units), stretched to whatever
// size it is shown at, as Aurorae stretches its frame parts.
async function part(text: string, id: string, crop?: (b: Box) => Box): Promise<{ url: string; box: Box } | null> {
  const b = await bounds(text, id);
  const iso = b && isolate(text, id);
  if (!b || !iso) return null;
  const box = crop ? crop(b) : b;
  if (box.w <= 0 || box.h <= 0) return null;
  iso.svg.setAttribute('viewBox', `${box.x} ${box.y} ${box.w} ${box.h}`);
  iso.svg.setAttribute('width', String(box.w));
  iso.svg.setAttribute('height', String(box.h));
  iso.svg.setAttribute('preserveAspectRatio', 'none');
  return { url: encodeSvg(new XMLSerializer().serializeToString(iso.svg)), box };
}

// The colour in the middle of an element (decoration-center), as CSS.
async function centreColour(text: string, id: string): Promise<string | null> {
  const b = await bounds(text, id);
  const iso = b && isolate(text, id);
  if (!b || !iso) return null;
  const r = await raster(iso.svg, b, { w: 9, h: 9 });
  if (!r) return null;
  const i = (4 * 9 + 4) * 4;
  const [R, G, B, A] = [r.data[i]!, r.data[i + 1]!, r.data[i + 2]!, r.data[i + 3]!];
  return A === 0 ? null : `rgba(${R}, ${G}, ${B}, ${(A / 255).toFixed(3)})`;
}

// Aurorae's choice of state element, with its fallbacks
// (AuroraeButton.qml: a state the theme lacks shows the active one).
function stateIds(focused: boolean, hovered: boolean, pressed: boolean): string[] {
  const ids: string[] = [];
  if (pressed) ids.push(...(focused ? [] : ['pressed-inactive-center']), 'pressed-center');
  if (hovered) ids.push(...(focused ? [] : ['hover-inactive-center']), 'hover-center');
  if (!focused) ids.push('inactive-center');
  ids.push('active-center');
  return ids;
}

interface Frame {
  top: { url: string; height: number } | null;
  colour: string | null;
}

class ThemeParts {
  private cache = new Map<string, Promise<unknown>>();
  constructor(readonly variant: DecorationVariant) {}

  private once<T>(key: string, make: () => Promise<T>): Promise<T> {
    let p = this.cache.get(key) as Promise<T> | undefined;
    if (!p) {
      p = make();
      this.cache.set(key, p);
    }
    return p;
  }

  async button(svg: string, ids: string[]): Promise<string | null> {
    const text = this.variant.svgs[svg] ?? (svg === 'restore' ? this.variant.svgs.maximize : undefined);
    if (!text) return null;
    for (const id of ids) {
      const p = await this.once(`${svg}:${id}`, () => part(text, id));
      if (p) return p.url;
    }
    return null;
  }

  // The title bar's background: decoration-top without the shadow above the
  // window, and the centre's colour below it.
  frame(focused: boolean, maximized: boolean): Promise<Frame> {
    return this.once(`frame:${focused}:${maximized}`, async () => {
      const text = this.variant.svgs.decoration;
      if (!text) return { top: null, colour: null };
      const pick = (...ids: string[]) => ids.find((id) => hasElement(text, id)) ?? null;
      if (maximized && hasElement(text, 'decoration-maximized-center')) {
        const id = !focused && hasElement(text, 'decoration-maximized-inactive-center') ? 'decoration-maximized-inactive-center' : 'decoration-maximized-center';
        return { top: null, colour: await centreColour(text, id) };
      }
      const prefix = !focused && hasElement(text, 'decoration-inactive-center') ? 'decoration-inactive' : 'decoration';
      const centre = pick(`${prefix}-center`, 'decoration-center');
      const colour = centre ? await centreColour(text, centre) : null;
      // A maximized window has no borders: Aurorae draws only the centre.
      if (maximized) return { top: null, colour };
      const pad = this.variant.metrics.padding_top;
      const topId = pick(`${prefix}-top`, 'decoration-top');
      const top = topId ? await part(text, topId, (b) => ({ x: b.x, y: b.y + pad, w: b.w, h: b.h - pad })) : null;
      return { top: top ? { url: top.url, height: top.box.h } : null, colour };
    });
  }
}

// Painted discs and glyphs, LiquidGlass colours, in a 16-unit cell.
function paintedButton(kind: Kind, lit: boolean, hover: boolean, pressed: boolean, maximized: boolean, dark: boolean): string {
  const colors: Record<string, [string, string]> = {
    close: ['#f77368', '#b83a38'],
    minimize: ['#fec432', '#b98420'],
    maximize: ['#78d24c', '#52983a'],
    grey: dark ? ['#5a5a64', '#43434c'] : ['#d6d6da', '#b8b8be'],
  };
  const [fill, rim] = colors[lit ? kind : 'grey']!;
  let glyph = '';
  if (hover) {
    if (kind === 'close') glyph = '<path d="M5.2 5.2 L10.8 10.8 M10.8 5.2 L5.2 10.8" stroke="#8f0f0a" stroke-width="1.4" fill="none"/>';
    else if (kind === 'minimize') glyph = '<rect x="4.6" y="7.3" width="6.8" height="1.4" fill="#985712"/>';
    else if (maximized) glyph = '<path d="M8.7 7.3 V4.2 H11.8 Z M7.3 8.7 V11.8 H4.2 Z" fill="#0b650d"/>';
    else glyph = '<path d="M5.6 4.8 H11.2 V10.4 Z M4.8 5.6 L10.4 11.2 H4.8 Z" fill="#0b650d"/>';
  }
  const shade = pressed ? '<circle cx="8" cy="8" r="7.6" fill="#000" fill-opacity="0.2"/>' : '';
  return encodeSvg(
    `<svg xmlns="${SVG_NS}" viewBox="0 0 16 16" width="16" height="16"><circle cx="8" cy="8" r="7.2" fill="${fill}" stroke="${rim}" stroke-width="0.8"/>${shade}${glyph}</svg>`,
  );
}

interface ButtonParts {
  kind: Kind;
  button: HTMLButtonElement;
  img: HTMLImageElement;
}

export class TitleBar {
  private decoration: DecorationInfo | null = null;
  private state: WindowState = { focused: true, maximized: false, fullscreen: false };
  private parts: { dark: ThemeParts | null; light: ThemeParts | null } = { dark: null, light: null };
  private buttons: ButtonParts[] = [];
  private layoutKey = '';
  private hovered: Kind | null = null;
  private pressed: Kind | null = null;
  private generation = 0;
  private readonly dark = window.matchMedia('(prefers-color-scheme: dark)');
  private readonly left: HTMLElement;
  private readonly right: HTMLElement;
  private readonly background: HTMLImageElement;

  constructor(private readonly root: HTMLElement, private readonly bridge: LicodeBridge) {
    this.left = root.querySelector('.titlebar-buttons.left')!;
    this.right = root.querySelector('.titlebar-buttons.right')!;
    this.background = document.createElement('img');
    this.background.className = 'titlebar-background';
    this.background.alt = '';
    this.background.draggable = false;
    this.background.hidden = true;
    root.prepend(this.background);
    this.dark.addEventListener('change', () => {
      this.applyColors();
      void this.render();
    });
    document.addEventListener('mouseup', () => {
      if (this.pressed) {
        this.pressed = null;
        void this.render();
      }
    });
  }

  async start(): Promise<void> {
    const [decoration, state] = await Promise.all([this.bridge.decoration(), this.bridge.windowState()]);
    if (state) this.state = state;
    this.setDecoration(decoration);
  }

  onNotification(n: Notification): boolean {
    if (n.method === 'window/state') {
      this.state = n.params as unknown as WindowState;
      void this.render();
      return true;
    }
    if (n.method === 'window/decoration') {
      this.setDecoration(n.params as unknown as DecorationInfo);
      return true;
    }
    return false;
  }

  private setDecoration(d: DecorationInfo | null): void {
    this.decoration = d;
    this.parts = {
      dark: d?.dark ? new ThemeParts(d.dark) : null,
      light: d?.light ? new ThemeParts(d.light) : null,
    };
    const css = document.documentElement.style;
    // KDE's fonts come after SF Pro and SF Mono in style.css's font lists:
    // their family as the system font, and their size and weight.
    const font = (name: string, f: DecorationInfo['title_font'] | undefined, sized = true) => {
      const family = f ? f.family.replace(/["\\\n]/g, '') : '';
      if (family) css.setProperty(`--${name}-family`, `"${family}"`);
      else css.removeProperty(`--${name}-family`);
      if (!sized) return;
      css.setProperty(`--${name}-size`, f ? `${f.size_pt}pt` : '');
      css.setProperty(`--${name}-weight`, f ? String(f.weight) : '');
    };
    font('title-font', d?.title_font);
    font('ui-font', d?.ui_font);
    font('mono-font', d?.mono_font, false);
    this.applyColors();
    this.layoutKey = '';
    void this.render();
  }

  // KDE's colour scheme for surfaces and text in the mode in use; Licode's
  // forest accent colours (--accent, --accent-text, --link, --ok) stay on the
  // stylesheet's palette.
  private applyColors(): void {
    const p: Palette | null | undefined = this.dark.matches ? this.decoration?.colors.dark : this.decoration?.colors.light;
    const css = document.documentElement.style;
    const keys = ['bg', 'sidebar', 'panel', 'code_bg', 'text', 'muted', 'danger', 'warn'] as const;
    for (const k of keys) {
      const name = `--${k.replace('_', '-')}`;
      if (p) css.setProperty(name, p[k]);
      else css.removeProperty(name);
    }
    document.documentElement.dataset.colorScheme = p?.scheme ?? 'built-in';
  }

  private themeParts(): ThemeParts | null {
    return this.dark.matches ? this.parts.dark : this.parts.light;
  }

  // Creates the buttons when the order changed; they are kept while the
  // pointer is over them, and only their images and sizes change.
  private layout(): void {
    const d = this.decoration;
    const left = d ? d.buttons_left : '';
    const right = d ? d.buttons_right : 'IAX';
    const key = `${left}|${right}`;
    if (key === this.layoutKey) return;
    this.layoutKey = key;
    this.buttons = [];
    const make = (letters: string) =>
      [...letters].flatMap((c) => {
        const kind = KINDS[c];
        if (!kind) return [];
        const parts = this.createButton(kind);
        this.buttons.push(parts);
        return [parts.button];
      });
    this.left.replaceChildren(...make(left));
    this.right.replaceChildren(...make(right));
  }

  private createButton(kind: Kind): ButtonParts {
    const button = document.createElement('button');
    button.type = 'button';
    button.className = `window-button ${kind}`;
    button.tabIndex = -1;
    const img = document.createElement('img');
    img.alt = '';
    img.draggable = false;
    button.append(img);
    button.addEventListener('mouseenter', () => this.setHovered(kind));
    button.addEventListener('mouseleave', () => {
      if (this.hovered === kind) this.setHovered(null);
    });
    button.addEventListener('mousedown', (e) => {
      if (e.button !== 0) return;
      this.pressed = kind;
      void this.render();
    });
    button.addEventListener('click', () => {
      const action: WindowAction = kind === 'maximize' ? 'toggleMaximize' : kind;
      void this.bridge.windowControl(action);
    });
    return { kind, button, img };
  }

  private async render(): Promise<void> {
    const gen = ++this.generation;
    this.layout();
    const d = this.decoration;
    const parts = this.themeParts();
    const m = parts?.variant.metrics ?? PAINTED_METRICS;
    const f = d?.size_factor ?? 1;
    const { focused, maximized } = this.state;
    const edge = maximized ? m.title_edge_maximized : m.title_edge;
    const buttonH = m.button_height * f;
    const captionH = Math.max(m.title_height, buttonH);
    // The same space above, below and beside the buttons.
    const pad = Math.max(edge.left, edge.right, Math.round((edge.top + captionH + edge.bottom + EXTRA_HEIGHT - buttonH) / 2));
    const height = buttonH + 2 * pad;

    const [frame, images] = await Promise.all([
      parts ? parts.frame(focused, maximized) : Promise.resolve<Frame>({ top: null, colour: null }),
      Promise.all(this.buttons.map((b) => this.buttonImage(b.kind, parts))),
    ]);
    if (gen !== this.generation) return;

    const root = this.root;
    root.hidden = this.state.fullscreen;
    root.classList.toggle('inactive', !focused);
    root.classList.toggle('themed', !!parts);
    root.dataset.theme = parts?.variant.theme ?? 'painted';
    root.style.height = `${height}px`;
    root.style.backgroundColor = frame.colour ?? '';
    this.background.hidden = !frame.top;
    if (frame.top) {
      if (this.background.getAttribute('src') !== frame.top.url) this.background.src = frame.top.url;
      this.background.style.height = `${frame.top.height}px`;
    }
    this.left.style.left = `${pad}px`;
    this.right.style.right = `${pad}px`;
    for (const g of [this.left, this.right]) {
      g.style.top = `${pad}px`;
      g.style.height = `${buttonH}px`;
      g.style.gap = `${m.button_spacing * f}px`;
    }
    // Where the groups end, and the caption's row (aurorae.qml), for the
    // app's own title bar content.
    const groupWidth = (g: HTMLElement) =>
      this.buttons.filter((b) => g.contains(b.button)).reduce((w, b, i) => w + m.button_widths[b.kind] * f + (i ? m.button_spacing * f : 0), 0);
    root.style.setProperty('--tb-start', `${pad + groupWidth(this.left) + m.title_border_left}px`);
    root.style.setProperty('--tb-end', `${pad + groupWidth(this.right) + m.title_border_right}px`);
    root.style.setProperty('--tb-caption-top', `${(height - captionH) / 2}px`);
    root.style.setProperty('--tb-caption-height', `${captionH}px`);
    const text = (focused ? m.active_text_color : m.inactive_text_color) || '';
    if (text) root.style.setProperty('--tb-text', text);
    else root.style.removeProperty('--tb-text');

    this.buttons.forEach((b, i) => {
      const label = b.kind === 'maximize' && maximized ? 'Restore' : LABELS[b.kind];
      b.button.dataset.tooltip = label;
      b.button.setAttribute('aria-label', label);
      b.button.style.width = `${m.button_widths[b.kind] * f}px`;
      b.button.style.height = `${buttonH}px`;
      const img = images[i]!;
      b.button.dataset.source = img.source;
      if (b.img.getAttribute('src') !== img.src) b.img.src = img.src;
    });
  }

  private async buttonImage(kind: Kind, parts: ThemeParts | null): Promise<{ source: string; src: string }> {
    const { focused, maximized } = this.state;
    const hovered = this.hovered === kind;
    const pressed = this.pressed === kind;
    const url = parts ? await parts.button(kind === 'maximize' && maximized ? 'restore' : kind, stateIds(focused, hovered, pressed)) : null;
    if (url) return { source: 'theme', src: url };
    return { source: 'painted', src: paintedButton(kind, focused || hovered, hovered || pressed, pressed, maximized, this.dark.matches) };
  }

  private setHovered(kind: Kind | null): void {
    if (this.hovered === kind) return;
    this.hovered = kind;
    void this.render();
  }
}
