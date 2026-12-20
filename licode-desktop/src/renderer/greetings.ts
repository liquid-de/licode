// SPDX-License-Identifier: GPL-3.0-or-later
// SPDX-FileCopyrightText: 2026 Licode contributors

// Time-of-day welcome greetings with tasteful, curated varieties.
// A stable seed is chosen once per launch so the welcome screen and empty chat
// hero stay consistent and smoothly upgrade when the user's name arrives.

export type TimeOfDay = 'morning' | 'afternoon' | 'evening' | 'lateNight';

export interface GreetingTemplate {
  named: string;
  anonymous: string;
}

export const GREETINGS: Readonly<Record<TimeOfDay, readonly GreetingTemplate[]>> = {
  morning: [
    { named: 'Good morning, {name}', anonymous: 'Good morning' },
    { named: 'Rise and shine, {name}', anonymous: 'Rise and shine' },
    { named: 'Top of the morning, {name}', anonymous: 'Top of the morning' },
    { named: 'Morning, {name} — ready to build?', anonymous: 'Morning — ready to build?' },
    { named: 'Fresh start, {name}', anonymous: 'Fresh start' },
    { named: 'Coffee first, then code, {name}', anonymous: 'Coffee first, then code' },
    { named: 'Bright and early, {name}', anonymous: 'Bright and early' },
  ],
  afternoon: [
    { named: 'Good afternoon, {name}', anonymous: 'Good afternoon' },
    { named: 'Afternoon, {name}', anonymous: 'Afternoon' },
    { named: 'How’s the day going, {name}?', anonymous: 'How’s the day going?' },
    { named: 'Back at it, {name}', anonymous: 'Back at it' },
    { named: 'What are we building, {name}?', anonymous: 'What are we building?' },
    { named: 'In the flow, {name}?', anonymous: 'In the flow?' },
    { named: 'Ready for the next thing, {name}?', anonymous: 'Ready for the next thing?' },
  ],
  evening: [
    { named: 'Good evening, {name}', anonymous: 'Good evening' },
    { named: 'Evening, {name}', anonymous: 'Evening' },
    { named: 'Winding down or gearing up, {name}?', anonymous: 'Winding down or gearing up?' },
    { named: 'Evening session, {name}', anonymous: 'Evening session' },
    { named: 'One more thing to ship, {name}?', anonymous: 'One more thing to ship?' },
    { named: 'Still going strong, {name}', anonymous: 'Still going strong' },
    { named: 'Quiet hours, clear head, {name}', anonymous: 'Quiet hours, clear head' },
  ],
  lateNight: [
    { named: 'Burning the midnight oil, {name}', anonymous: 'Burning the midnight oil' },
    { named: 'Night owl mode, {name}', anonymous: 'Night owl mode' },
    { named: 'Up late, {name}?', anonymous: 'Up late?' },
    { named: 'Late night coding, {name}', anonymous: 'Late night coding' },
    { named: 'Still awake, {name}?', anonymous: 'Still awake?' },
    { named: 'The quietest time to build, {name}', anonymous: 'The quietest time to build' },
    { named: 'Hello, {name}', anonymous: 'Hello' },
  ],
};

export function timeOfDayForHour(hour: number): TimeOfDay {
  if (hour >= 5 && hour < 12) return 'morning';
  if (hour >= 12 && hour < 18) return 'afternoon';
  if (hour >= 18 && hour < 23) return 'evening';
  return 'lateNight';
}

export function formatGreeting(hour: number, name: string | null | undefined, seed: number): string {
  const bucket = GREETINGS[timeOfDayForHour(hour)];
  const clamped = Number.isFinite(seed) ? Math.min(Math.max(seed, 0), 0.999999999) : 0;
  const template = bucket[Math.floor(clamped * bucket.length)] ?? bucket[0]!;
  const cleanName = typeof name === 'string' ? name.trim() : '';
  return cleanName ? template.named.replace('{name}', cleanName) : template.anonymous;
}
