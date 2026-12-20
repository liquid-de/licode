// SPDX-License-Identifier: GPL-3.0-or-later
// SPDX-FileCopyrightText: 2026 Licode contributors

import test from 'node:test';
import assert from 'node:assert/strict';

import { formatGreeting, GREETINGS, timeOfDayForHour } from '../src/renderer/greetings';
import { extractGecosName, formatGreetingName, MAX_DISPLAY_NAME_CHARS, sanitizeDisplayName } from '../src/main/user';

test('timeOfDayForHour maps all 24 hours into morning, afternoon, evening, and lateNight', () => {
  for (let h = 0; h < 24; h++) {
    const expected =
      h >= 5 && h < 12 ? 'morning' :
      h >= 12 && h < 18 ? 'afternoon' :
      h >= 18 && h < 23 ? 'evening' :
      'lateNight';
    assert.equal(timeOfDayForHour(h), expected, `hour ${h}`);
  }
});

test('formatGreeting personalizes with name and falls back cleanly without name', () => {
  for (const [hour, bucket] of [[8, 'morning'], [14, 'afternoon'], [20, 'evening'], [1, 'lateNight']] as const) {
    const variants = GREETINGS[bucket];
    assert.ok(variants.length >= 5, `${bucket} should offer multiple varieties`);

    const namedSet = new Set<string>();
    const anonSet = new Set<string>();
    for (let i = 0; i < variants.length; i++) {
      const seed = (i + 0.5) / variants.length;
      const named = formatGreeting(hour, 'Mara', seed);
      const anon = formatGreeting(hour, null, seed);
      const blank = formatGreeting(hour, '   ', seed);
      assert.ok(named.includes('Mara'), `expected name in "${named}"`);
      assert.ok(!named.includes('{name}'), `unreplaced placeholder in "${named}"`);
      assert.equal(anon, blank);
      assert.ok(!anon.includes('{name}'));
      assert.ok(!anon.endsWith(','), `dangling comma in "${anon}"`);
      namedSet.add(named);
      anonSet.add(anon);
    }
    assert.equal(namedSet.size, variants.length);
    assert.equal(anonSet.size, variants.length);
  }
});

test('formatGreeting is stable for the same seed and clamps out-of-range seeds', () => {
  const a = formatGreeting(9, 'Mara', 0.42);
  const b = formatGreeting(9, 'Mara', 0.42);
  assert.equal(a, b);
  assert.equal(formatGreeting(9, 'Mara', -1), formatGreeting(9, 'Mara', 0));
  assert.equal(formatGreeting(9, 'Mara', 2), formatGreeting(9, 'Mara', 0.9999999));
  assert.equal(formatGreeting(9, 'Mara', Number.NaN), formatGreeting(9, 'Mara', 0));
});

test('sanitizeDisplayName strips control and bidi characters and bounds length', () => {
  assert.equal(sanitizeDisplayName('  Mara\t\n  Lindqvist\u0007  '), 'Mara Lindqvist');
  assert.equal(sanitizeDisplayName('\u202eMara\u2066'), 'Mara');
  assert.equal(sanitizeDisplayName('\u0000\u001f   '), null);
  const long = 'A'.repeat(MAX_DISPLAY_NAME_CHARS + 20);
  assert.equal(sanitizeDisplayName(long)?.length, MAX_DISPLAY_NAME_CHARS);
});

test('extractGecosName parses /etc/passwd entries including commas and & expansion', () => {
  const passwd = [
    'root:x:0:0:root:/root:/bin/bash',
    'mara:x:1000:1000:Mara Lindqvist,Room 4,555-0100::/home/mara:/bin/bash',
    'alex:x:1001:1001:& Rivera,,,:/home/alex:/bin/bash',
    'empty:x:1002:1002:,,,,:/home/empty:/bin/bash',
  ].join('\n');

  assert.equal(extractGecosName(passwd, 1000, 'mara'), 'Mara Lindqvist');
  assert.equal(extractGecosName(passwd, 1001, 'alex'), 'Alex Rivera');
  assert.equal(extractGecosName(passwd, 1002, 'empty'), null);
  assert.equal(extractGecosName(passwd, null, 'mara'), 'Mara Lindqvist');
});

test('formatGreetingName prefers first name from GECOS and formats username fallback', () => {
  assert.equal(formatGreetingName('Mara Lindqvist', 'mara'), 'Mara');
  assert.equal(formatGreetingName(null, 'mara'), 'Mara');
  assert.equal(formatGreetingName('', 'McFly'), 'McFly');
  assert.equal(formatGreetingName('', 'j_doe'), 'j_doe');
  assert.equal(formatGreetingName(null, null), null);
});
