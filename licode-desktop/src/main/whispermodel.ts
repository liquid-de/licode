// SPDX-License-Identifier: GPL-3.0-or-later
// SPDX-FileCopyrightText: 2026 Licode contributors

import { createHash } from 'node:crypto';
import { createWriteStream } from 'node:fs';
import { access, mkdir, mkdtemp, rename, rm } from 'node:fs/promises';
import { homedir } from 'node:os';
import * as path from 'node:path';
import { Readable } from 'node:stream';
import { pipeline } from 'node:stream/promises';

// The multilingual base model from the whisper.cpp project's model repository.
const MODEL_URL = 'https://huggingface.co/ggerganov/whisper.cpp/resolve/0b364b566045a405be7225ee1e415a073e04da77/ggml-base.bin';
const MODEL_SHA256 = '60ed5bc3dd14eea856493d334349b405782ddcaf0028d4b5df4088345fba2efe';
const MAX_MODEL_BYTES = 160 * 1024 * 1024;
let pendingDownload: Promise<string> | undefined;

// Keep the final cache path usable only after the entire model is verified.
export async function cacheWhisperModel(destination: string, fetchModel: () => Promise<Response>, expectedSha256: string): Promise<string> {
  try {
    await access(destination);
    return destination;
  } catch (error) {
    if ((error as NodeJS.ErrnoException).code !== 'ENOENT') throw error;
  }
  await mkdir(path.dirname(destination), { recursive: true, mode: 0o700 });
  const dir = await mkdtemp(path.join(path.dirname(destination), '.whisper-download-'));
  const temporary = path.join(dir, 'model.bin');
  try {
    const response = await fetchModel();
    if (!response.ok || !response.body) throw new Error(`Whisper model download failed (HTTP ${response.status}).`);
    const hash = createHash('sha256');
    let size = 0;
    await pipeline(Readable.fromWeb(response.body as import('node:stream/web').ReadableStream<Uint8Array>), async function* (chunks) {
      for await (const chunk of chunks) {
        size += chunk.length;
        if (size > MAX_MODEL_BYTES) throw new Error('Whisper model download exceeded its expected size.');
        hash.update(chunk);
        yield chunk;
      }
    }, createWriteStream(temporary, { flags: 'wx', mode: 0o600 }));
    if (hash.digest('hex') !== expectedSha256) throw new Error('Whisper model download failed its checksum.');
    await rename(temporary, destination);
    return destination;
  } finally {
    await rm(dir, { recursive: true, force: true });
  }
}

export async function whisperModel(): Promise<string> {
  const custom = process.env.LICODE_WHISPER_MODEL;
  if (custom) {
    await access(custom).catch(() => { throw new Error(`Whisper model missing at ${custom}.`); });
    return custom;
  }
  const data = process.env.XDG_DATA_HOME || path.join(homedir(), '.local/share');
  const destination = path.join(data, 'licode', 'ggml-base.bin');
  pendingDownload ??= cacheWhisperModel(destination, () => fetch(MODEL_URL, {
    signal: AbortSignal.timeout(10 * 60_000),
  }), MODEL_SHA256).finally(() => { pendingDownload = undefined; });
  return pendingDownload;
}
