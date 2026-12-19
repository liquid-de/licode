// SPDX-License-Identifier: GPL-3.0-or-later
// SPDX-FileCopyrightText: 2026 Licode contributors

// Pictures and text files pasted or dropped into the composer. Only what
// the person pasted is read (File objects from the clipboard or a drop),
// never a path. Pictures become base64 PNG, JPEG, GIF or WebP, shrunk when
// they are over the limit; other files must be UTF-8 text.

import { ATTACHMENT_LIMITS, AttachmentSummary, ClipboardFile, PromptAttachment } from '../shared/protocol';
import { h, visibleText } from './dom';
import { icon } from './icons';

// Bigger files are refused before they are read.
const MAX_READ_BYTES = 32 * 1024 * 1024;
// Long edges tried, in order, when a picture is too large to send as is.
const SHRINK_EDGES = [2048, 1568, 1024];

function sniffImage(b: Uint8Array): string | null {
  const starts = (...bytes: number[]) => bytes.every((v, i) => b[i] === v);
  if (starts(0x89, 0x50, 0x4e, 0x47, 0x0d, 0x0a, 0x1a, 0x0a)) return 'image/png';
  if (starts(0xff, 0xd8, 0xff)) return 'image/jpeg';
  if (starts(0x47, 0x49, 0x46, 0x38)) return 'image/gif';
  if (starts(0x52, 0x49, 0x46, 0x46) && b[8] === 0x57 && b[9] === 0x45 && b[10] === 0x42 && b[11] === 0x50) return 'image/webp';
  return null;
}

function toBase64(b: Uint8Array): string {
  let s = '';
  for (let i = 0; i < b.length; i += 0x8000) s += String.fromCharCode(...b.subarray(i, i + 0x8000));
  return btoa(s);
}

// A picture redrawn as JPEG (white behind transparency) with a smaller long edge.
async function shrink(file: Blob): Promise<string | null> {
  let bitmap: ImageBitmap;
  try {
    bitmap = await createImageBitmap(file);
  } catch {
    return null;
  }
  try {
    for (const edge of SHRINK_EDGES) {
      const scale = Math.min(1, edge / Math.max(bitmap.width, bitmap.height));
      const canvas = document.createElement('canvas');
      canvas.width = Math.max(1, Math.round(bitmap.width * scale));
      canvas.height = Math.max(1, Math.round(bitmap.height * scale));
      const ctx = canvas.getContext('2d');
      if (!ctx) return null;
      ctx.fillStyle = '#fff';
      ctx.fillRect(0, 0, canvas.width, canvas.height);
      ctx.drawImage(bitmap, 0, 0, canvas.width, canvas.height);
      const blob = await new Promise<Blob | null>((resolve) => canvas.toBlob(resolve, 'image/jpeg', 0.88));
      if (!blob) return null;
      const data = toBase64(new Uint8Array(await blob.arrayBuffer()));
      if (data.length <= ATTACHMENT_LIMITS.imageBase64Chars) return data;
    }
    return null;
  } finally {
    bitmap.close();
  }
}

function displayName(file: File, fallback: string): string {
  const name = file.name.replace(/[\u0000-\u001f\u007f"<>]/g, '_').trim();
  return (name || fallback).slice(0, 255);
}

async function readOne(file: File): Promise<PromptAttachment> {
  if (file.size > MAX_READ_BYTES) throw new Error(`${file.name || 'The file'} is too large (over 32 MiB).`);
  const bytes = new Uint8Array(await file.arrayBuffer());
  const sniffed = sniffImage(bytes);
  if (sniffed || file.type.startsWith('image/')) {
    const name = displayName(file, 'image.png');
    if (sniffed) {
      const data = toBase64(bytes);
      if (data.length <= ATTACHMENT_LIMITS.imageBase64Chars) return { type: 'image', name, media_type: sniffed, data };
    }
    // Too large, or a picture type the runtimes do not take (BMP, ...): redraw it.
    if (file.type !== 'image/svg+xml') {
      const data = await shrink(file);
      if (data) return { type: 'image', name, media_type: 'image/jpeg', data };
      throw new Error(`${name} could not be read as a picture, or is too large.`);
    }
  }
  const name = displayName(file, 'file.txt');
  let text: string;
  try {
    text = new TextDecoder('utf-8', { fatal: true }).decode(bytes);
  } catch {
    throw new Error(`${name} is not text or a PNG, JPEG, GIF or WebP picture.`);
  }
  if (text.includes('\u0000')) throw new Error(`${name} is not text or a PNG, JPEG, GIF or WebP picture.`);
  if (text.length > ATTACHMENT_LIMITS.textChars) throw new Error(`${name} is too long (at most ${ATTACHMENT_LIMITS.textChars / 1024} KiB of text).`);
  return { type: 'text', name, text };
}

function payloadChars(a: PromptAttachment): number {
  return (a.data ?? a.text ?? '').length;
}

// Reads the files and adds those that fit to `list`. Returns the problems.
export async function addFiles(list: PromptAttachment[], files: File[]): Promise<string[]> {
  const errors: string[] = [];
  for (const file of files) {
    if (list.length >= ATTACHMENT_LIMITS.count) {
      errors.push(`At most ${ATTACHMENT_LIMITS.count} attachments per message.`);
      break;
    }
    try {
      const a = await readOne(file);
      const total = list.reduce((n, x) => n + payloadChars(x), 0) + payloadChars(a);
      if (total > ATTACHMENT_LIMITS.totalChars) {
        errors.push(`${a.name} does not fit: the attachments of one message are at most ${ATTACHMENT_LIMITS.totalChars / (1024 * 1024)} MiB.`);
        continue;
      }
      list.push(a);
    } catch (e) {
      errors.push(e instanceof Error ? e.message : String(e));
    }
  }
  return errors;
}

// Ctrl+V of files or a picture into `input`, and files dropped on `zone`.
// Plain text pastes are left to the text field. Files copied in a file
// manager arrive only as URLs: `copiedFiles` has the main process read them.
export function acceptFiles(
  zone: HTMLElement,
  input: HTMLTextAreaElement,
  add: (files: File[]) => void,
  copiedFiles: () => Promise<ClipboardFile[]>,
): void {
  input.addEventListener('paste', (e) => {
    const data = e.clipboardData;
    if (!data || input.disabled) return;
    const files = Array.from(data.files);
    if (files.length) {
      e.preventDefault();
      add(files);
      return;
    }
    if (!data.types.includes('text/uri-list') || !/^file:\/\//m.test(data.getData('text/uri-list'))) return;
    e.preventDefault();
    const plain = data.getData('text/plain');
    void copiedFiles().then((copied) => {
      if (copied.length) add(copied.map((c) => new File([new Uint8Array(c.data)], c.name)));
      else if (plain) {
        input.focus();
        document.execCommand('insertText', false, plain);
      }
    });
  });
  const hasFiles = (e: DragEvent) => Array.from(e.dataTransfer?.types ?? []).includes('Files');
  zone.addEventListener('dragover', (e) => {
    if (!hasFiles(e) || input.disabled) return;
    e.preventDefault();
    if (e.dataTransfer) e.dataTransfer.dropEffect = 'copy';
    zone.classList.add('drop-target');
  });
  zone.addEventListener('dragleave', (e) => {
    if (!zone.contains(e.relatedTarget as Node | null)) zone.classList.remove('drop-target');
  });
  zone.addEventListener('drop', (e) => {
    zone.classList.remove('drop-target');
    if (!hasFiles(e) || input.disabled) return;
    e.preventDefault();
    add(Array.from(e.dataTransfer?.files ?? []));
  });
}

function thumbnail(a: { media_type?: string; data?: string; name: string }): HTMLElement {
  if (a.data && a.media_type) {
    const img = document.createElement('img');
    img.className = 'attachment-thumb';
    img.alt = '';
    img.src = `data:${a.media_type};base64,${a.data}`;
    return img;
  }
  return h('span', { class: 'attachment-thumb' }, icon(a.media_type ? 'image' : 'file'));
}

function sizeLabel(bytes: number): string {
  if (bytes < 1024) return `${bytes} B`;
  if (bytes < 1024 * 1024) return `${Math.round(bytes / 1024)} KiB`;
  return `${(bytes / (1024 * 1024)).toFixed(1)} MiB`;
}

// The composer's chips: each with a Remove button.
export function renderTray(tray: HTMLElement, list: PromptAttachment[], onRemove: (index: number) => void): void {
  tray.replaceChildren(
    ...list.map((a, i) =>
      h(
        'div',
        { class: 'attachment-chip', tooltip: visibleText(a.name) },
        thumbnail(a),
        h('span', { class: 'attachment-name' }, visibleText(a.name)),
        h('button', { class: 'attachment-remove', 'aria-label': `Remove ${visibleText(a.name)}`, onclick: () => onRemove(i) }, icon('close')),
      ),
    ),
  );
  tray.hidden = list.length === 0;
}

// The chips of a sent message. `sent` gives the pictures' contents when this
// window sent them; events carry only names and sizes.
export function sentChips(summaries: AttachmentSummary[], sent?: PromptAttachment[]): HTMLElement {
  return h(
    'div',
    { class: 'attachment-list' },
    ...summaries.map((s, i) =>
      h(
        'div',
        { class: 'attachment-chip', tooltip: `${visibleText(String(s.name))} · ${sizeLabel(Number(s.bytes) || 0)}` },
        thumbnail({ name: String(s.name), media_type: s.type === 'image' ? String(s.media_type ?? 'image/png') : undefined, data: sent?.[i]?.data }),
        h('span', { class: 'attachment-name' }, visibleText(String(s.name))),
      ),
    ),
  );
}
