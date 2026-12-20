// SPDX-License-Identifier: GPL-3.0-or-later
// SPDX-FileCopyrightText: 2026 Licode contributors

// Model and runtime icons from Lobe Icons (@lobehub/icons-static-svg, MIT,
// © LobeHub; notice in third-party/lobe-icons.LICENSE). The SVG files are
// bundled as data: URLs and shown only through <img>, where SVG runs no
// script and loads nothing.

import claudeColor from '@lobehub/icons-static-svg/icons/claude-color.svg';
import claudeCodeColor from '@lobehub/icons-static-svg/icons/claudecode-color.svg';
import codexColor from '@lobehub/icons-static-svg/icons/codex-color.svg';
import deepseekColor from '@lobehub/icons-static-svg/icons/deepseek-color.svg';
import geminiColor from '@lobehub/icons-static-svg/icons/gemini-color.svg';
import gemmaColor from '@lobehub/icons-static-svg/icons/gemma-color.svg';
import metaColor from '@lobehub/icons-static-svg/icons/meta-color.svg';
import mistralColor from '@lobehub/icons-static-svg/icons/mistral-color.svg';
import ollamaMono from '@lobehub/icons-static-svg/icons/ollama.svg';
import qwenColor from '@lobehub/icons-static-svg/icons/qwen-color.svg';

import licodeIcon from './licode-icon.svg';
import { h } from './dom';
import { icon } from './icons';

// Model names to icons, first match wins.
const MODELS: [RegExp, string][] = [
  [/claude|opus|sonnet|haiku|anthropic/i, claudeColor],
  [/gemini/i, geminiColor],
  [/qwen/i, qwenColor],
  [/gemma/i, gemmaColor],
  [/deepseek/i, deepseekColor],
  [/llama|meta/i, metaColor],
  [/mistral|mixtral|codestral/i, mistralColor],
  [/ollama|local/i, ollamaMono],
  [/gpt|codex|openai|\bo\d/i, codexColor],
];

const RUNTIMES: Record<string, string> = {
  'claude-code': claudeCodeColor,
  claude: claudeCodeColor,
  codex: codexColor,
  gemini: geminiColor,
  local: ollamaMono,
};

function image(src: string, className: string): HTMLElement {
  const mono = src === ollamaMono ? ' model-icon-mono' : '';
  const img = h('img', { class: className + mono }) as HTMLImageElement;
  img.alt = '';
  img.src = src;
  img.draggable = false;
  return img;
}

// The icon for a model ("claude-haiku-5-5", "Opus 5.5"); Claude's when
// nothing more is known, since Claude Code runs Claude models.
export function modelIcon(model: string, className = 'model-icon'): Element {
  const hit = MODELS.find(([re]) => re.test(model));
  return image(hit ? hit[1] : claudeColor, className);
}

// The icon for a runtime ("claude-code"); a plain sparkle for others.
export function runtimeIcon(runtime: string, className = 'model-icon'): Element {
  const src = RUNTIMES[runtime];
  return src ? image(src, className) : icon('sparkle');
}

// Licode's own flat app icon.
export function appIcon(className = 'app-icon'): Element {
  return image(licodeIcon, className);
}
