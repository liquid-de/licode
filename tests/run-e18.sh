#!/bin/sh
# SPDX-License-Identifier: GPL-3.0-or-later
# SPDX-FileCopyrightText: 2026 Licode contributors
#
# E18: runs licode-desktop/test/e18.ts in Electron (headless) against
# `licode app-server` and the fake claude, in a throwaway HOME.
#
#   run-e18.sh ELECTRON E18_DIR APP_DIR LICODE FAKE_CLAUDE FIXTURE
set -eu

electron=$1
e18_dir=$(realpath "$2") app_dir=$(realpath "$3") licode=$(realpath "$4") fake=$(realpath "$5") fixture=$(realpath "$6")

scratch=$(mktemp -d "${TMPDIR:-/tmp}/licode-e18-XXXXXX")
trap 'rm -rf "$scratch"' EXIT INT TERM
home=$scratch/home
project=$scratch/project
mkdir -p "$home/.config/licode" "$project/.git" "$scratch/runtime"
chmod 700 "$home/.config/licode" "$scratch/runtime"
# The fake codex sits next to the fake claude; without it the app's Codex
# check would probe a real codex in /usr/bin.
printf '{"claude":{"path":"%s"},"codex":{"path":"%s"}}\n' "$fake" "$(dirname "$fake")/fake-codex" >"$home/.config/licode/providers.json"
chmod 600 "$home/.config/licode/providers.json"
# The fake claude reads its settings next to HOME (Licode passes it a clean
# environment).
printf '{"FAKE_CLAUDE_FIXTURE":"%s","FAKE_CLAUDE_LOG":"%s"}\n' "$fixture" "$scratch/fake-claude.log" >"$scratch/fake-claude.json"

# A KDE decoration for the title bar: a synthetic Aurorae theme (both schemes)
# with the buttons split between the two sides.
themes=$home/.local/share/aurorae/themes
mkdir -p "$themes"
for variant in LicodeTest-Light LicodeTest-Dark; do
    cp -r "$(dirname "$fixture")/aurorae/LicodeTest" "$themes/$variant"
    mv "$themes/$variant/LicodeTestrc" "$themes/$variant/${variant}rc"
done
printf '[org.kde.kdecoration2]\nlibrary=org.kde.kwin.aurorae\ntheme=__aurorae__svg__LicodeTest-Light\nButtonsOnLeft=XM\nButtonsOnRight=IA\n' >"$home/.config/kwinrc"
# The app's colours: the active KDE colour scheme (light) and its dark
# sibling, found by name.
mkdir -p "$home/.local/share/color-schemes"
cp "$(dirname "$fixture")/kde/LicodeTestLight.colors" "$(dirname "$fixture")/kde/LicodeTestDark.colors" "$home/.local/share/color-schemes/"
printf '[General]\nColorScheme=LicodeTestLight\n' >"$home/.config/kdeglobals"

# The session panel: a branch, a user rule (no ~/.claude/CLAUDE.md, so Add is
# offered), Claude Code's memory for the project and configured MCP servers.
# All synthetic.
printf 'ref: refs/heads/main\n' >"$project/.git/HEAD"
mkdir -p "$home/.claude/rules"
printf 'Prefer small commits.\n' >"$home/.claude/rules/commits.md"
key=$(realpath "$project" | sed 's/[^A-Za-z0-9]/-/g')
memory=$home/.claude/projects/$key/memory
mkdir -p "$memory"
printf -- '- [Tabs](tabs.md)\n' >"$memory/MEMORY.md"
printf -- '---\nname: tabs\ndescription: The user prefers tabs\n---\n\nTabs.\n' >"$memory/tabs.md"
printf -- '---\nname: old-note\ndescription: An outdated note\n---\n\nOld.\n' >"$memory/old.md"
printf '{"mcpServers":{"tracker":{"type":"http","url":"https://mcp.example.invalid/e18","headers":{"Authorization":"Bearer e18secret"}}}}\n' >"$home/.claude.json"

unset ELECTRON_RUN_AS_NODE
status=0
env -i \
    HOME="$home" \
    XDG_CONFIG_HOME="$home/.config" \
    XDG_DATA_HOME="$home/.local/share" \
    XDG_STATE_HOME="$home/.local/state" \
    XDG_CACHE_HOME="$home/.cache" \
    XDG_RUNTIME_DIR="$scratch/runtime" \
    PATH=/usr/bin:/bin \
    LANG=C.UTF-8 \
    E18_APP_DIR="$app_dir" \
    E18_PROJECT="$project" \
    E18_SCRATCH="$scratch" \
    E18_HOME="$home" \
    E18_MEMORY="$memory" \
    E18_SCREENSHOTS="${E18_SCREENSHOTS:-}" \
    E18_DICTATION_AUDIO="${E18_DICTATION_AUDIO:-}" \
    LICODE_WHISPER_MODEL="${E18_DICTATION_MODEL:-}" \
    LICODE_APP_SERVER="$licode" \
    "$electron" --ozone-platform=headless --disable-gpu "$e18_dir" || status=$?
exit "$status"
