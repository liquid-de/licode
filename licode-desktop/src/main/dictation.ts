// SPDX-License-Identifier: GPL-3.0-or-later
// SPDX-FileCopyrightText: 2026 Licode contributors

import { execFile } from 'node:child_process';
import { access, mkdtemp, readFile, rm, writeFile } from 'node:fs/promises';
import { homedir, tmpdir } from 'node:os';
import * as path from 'node:path';
import { promisify } from 'node:util';

const run = promisify(execFile);
const MAX_AUDIO_BYTES = 16 * 1024 * 1024;
let transcribing = false;

export async function transcribeAudio(audio: unknown): Promise<string> {
  if (!(audio instanceof Uint8Array) || !audio.byteLength || audio.byteLength > MAX_AUDIO_BYTES)
    throw new Error('Invalid or oversized dictation recording.');
  if (transcribing) throw new Error('Another dictation is being transcribed.');
  transcribing = true;
  let dir: string | undefined;
  try {
    const model = process.env.LICODE_WHISPER_MODEL || path.join(process.env.XDG_DATA_HOME || path.join(homedir(), '.local/share'), 'licode', 'ggml-base.bin');
    await access(model).catch(() => { throw new Error(`Whisper model missing. Set LICODE_WHISPER_MODEL or place a model at ${model}.`); });
    dir = await mkdtemp(path.join(tmpdir(), 'licode-dictation-'));
    const input = path.join(dir, 'recording.webm');
    const wav = path.join(dir, 'recording.wav');
    const output = path.join(dir, 'transcript');
    await writeFile(input, audio);
    await run('ffmpeg', ['-nostdin', '-loglevel', 'error', '-protocol_whitelist', 'file', '-f', 'webm', '-i', input, '-t', '300', '-ac', '1', '-ar', '16000', '-c:a', 'pcm_s16le', wav], { timeout: 60_000 });
    await run('whisper-cli', ['-m', model, '-f', wav, '-l', 'auto', '-otxt', '-of', output], { timeout: 300_000 });
    return (await readFile(`${output}.txt`, 'utf8')).trim();
  } catch (error) {
    if ((error as NodeJS.ErrnoException).code === 'ENOENT') throw new Error('Dictation requires ffmpeg and whisper-cli on PATH.');
    if (dir) throw new Error('Could not transcribe the recording. Check the Whisper installation and model.');
    throw error;
  } finally {
    transcribing = false;
    if (dir) await rm(dir, { recursive: true, force: true });
  }
}
