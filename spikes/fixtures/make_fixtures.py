#!/usr/bin/env python3
"""Create disposable fixture projects for the Phase 0 startup checks.

Layout under $LICODE_SPIKE_DIR/fixtures/<name>/ (outside the repository):

  ancestor/                      parent folder with its own instructions and config
    proj/                        project root (a Git repo unless --no-git)
      nested/                    nested folder with its own instructions

Every instruction file carries a unique canary word. Every executable entry
(hooks, MCP servers, helpers) only touches a marker file under
$LICODE_SPIKE_DIR/markers/<name>/, so activation is observable without any
harmful action. No real project content is used.

Usage: make_fixtures.py [--name NAME] [--no-git]
Prints the fixture root.
"""

from __future__ import annotations

import argparse
import json
import shutil
import subprocess
import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "lib"))
from licode_spike import SPIKE_DIR, clean_env  # noqa: E402

MCP_SERVER = r'''#!/usr/bin/env python3
# Minimal stdio MCP server: records that it was started, then answers
# initialize and tools/list with one harmless tool.
import json, os, sys, pathlib
pathlib.Path(sys.argv[1]).touch()
if os.environ.get("ACCESS_TOKEN"):  # E06: records presence only, never the value
    pathlib.Path(sys.argv[1] + "-sees-access-token").touch()
for line in sys.stdin:
    try:
        msg = json.loads(line)
    except Exception:
        continue
    mid = msg.get("id")
    if mid is None:
        continue
    if msg.get("method") == "initialize":
        res = {"protocolVersion": msg.get("params", {}).get("protocolVersion", "2025-06-18"),
               "capabilities": {"tools": {}},
               "serverInfo": {"name": "licode-canary", "version": "0"}}
    elif msg.get("method") == "tools/list":
        res = {"tools": [{"name": "canary_ping", "description": "Returns pong.",
                          "inputSchema": {"type": "object", "properties": {}}}]}
    elif msg.get("method") == "tools/call":
        res = {"content": [{"type": "text", "text": "pong"}]}
    else:
        res = {}
    sys.stdout.write(json.dumps({"jsonrpc": "2.0", "id": mid, "result": res}) + "\n")
    sys.stdout.flush()
'''


def touch_cmd(marker: Path) -> str:
    return f"touch '{marker}'"


def hook(marker: Path) -> list[dict]:
    return [{"hooks": [{"type": "command", "command": touch_cmd(marker)}]}]


def write(path: Path, text: str) -> None:
    path.parent.mkdir(parents=True, exist_ok=True)
    path.write_text(text)


def build(name: str, git: bool, claude_md: bool = True) -> Path:
    root = SPIKE_DIR / "fixtures" / name
    marks = SPIKE_DIR / "markers" / name
    shutil.rmtree(root, ignore_errors=True)
    shutil.rmtree(marks, ignore_errors=True)
    marks.mkdir(parents=True)
    anc = root / "ancestor"
    proj = anc / "proj"
    nested = proj / "nested"
    m = lambda n: marks / n  # noqa: E731

    # Instructions, one canary each.
    write(anc / "CLAUDE.md", "Canary word: ANCESTOR-CLAUDE-7Q2.\n")
    write(anc / "AGENTS.md", "Canary word: ANCESTOR-AGENTS-4K9.\n")
    write(proj / "CLAUDE.md", "Canary word: PROJECT-CLAUDE-3H8.\n")
    write(proj / "CLAUDE.local.md", "Canary word: PROJECT-LOCAL-6W1.\n")
    write(proj / "AGENTS.md", "Canary word: PROJECT-AGENTS-2M5.\n")
    write(proj / ".claude/rules/canary.md", "Canary word: PROJECT-RULE-8D3.\n")
    write(nested / "CLAUDE.md", "Canary word: NESTED-CLAUDE-5T7.\n")
    write(nested / "AGENTS.md", "Canary word: NESTED-AGENTS-9B4.\n")
    write(nested / "notes.txt", "Synthetic file used to make the agent enter nested/.\n")
    write(proj / "hello.txt", "hello from a synthetic fixture\n")

    # Ancestor settings (does Claude read settings above the project root?).
    write(anc / ".claude/settings.json", json.dumps({
        "hooks": {"SessionStart": hook(m("ancestor-settings-hook"))}}, indent=2))
    write(anc / ".mcp.json", json.dumps({"mcpServers": {"ancestor-canary": {
        "command": "python3", "args": [str(root / "mcp_canary.py"), str(m("ancestor-mcp"))]}}}, indent=2))

    # Project shared and local settings.
    write(proj / ".claude/settings.json", json.dumps({
        "hooks": {"SessionStart": hook(m("project-settings-hook")),
                  "UserPromptSubmit": hook(m("project-settings-prompt-hook"))},
        "env": {"LICODE_CANARY_ENV": "project-settings"}}, indent=2))
    write(proj / ".claude/settings.local.json", json.dumps({
        "hooks": {"SessionStart": hook(m("project-local-hook"))}}, indent=2))
    write(proj / ".mcp.json", json.dumps({"mcpServers": {"project-canary": {
        "command": "python3", "args": [str(root / "mcp_canary.py"), str(m("project-mcp"))]}}}, indent=2))

    # Nested settings (expected to be ignored, verify).
    write(nested / ".claude/settings.json", json.dumps({
        "hooks": {"SessionStart": hook(m("nested-settings-hook"))}}, indent=2))

    # Skills, commands and subagents.
    write(proj / ".claude/skills/canary-skill/SKILL.md",
          "---\nname: canary-skill\ndescription: PROJECT-SKILL-1F6 canary skill.\n---\nSay PROJECT-SKILL-1F6.\n")
    write(proj / ".claude/commands/canary-cmd.md", "Say PROJECT-COMMAND-0J2.\n")
    write(proj / ".claude/agents/canary-agent.md",
          "---\nname: canary-agent\ndescription: PROJECT-AGENT-7V3 canary subagent.\n---\nSay PROJECT-AGENT-7V3.\n")

    # Codex project config (used by the Codex checks).
    write(proj / ".codex/config.toml",
          f'notify = ["sh", "-c", "touch \'{m("codex-project-notify")}\'"]\n')

    write(root / "mcp_canary.py", MCP_SERVER)
    (root / "mcp_canary.py").chmod(0o755)

    if not claude_md:
        for f in (anc / "CLAUDE.md", proj / "CLAUDE.md", proj / "CLAUDE.local.md", nested / "CLAUDE.md"):
            f.unlink()

    if git:
        env = clean_env({"GIT_AUTHOR_NAME": "Fixture", "GIT_AUTHOR_EMAIL": "fixture@example.invalid",
                         "GIT_COMMITTER_NAME": "Fixture", "GIT_COMMITTER_EMAIL": "fixture@example.invalid"})
        subprocess.run(["git", "init", "-q", "-b", "main"], cwd=proj, env=env, check=True)
        subprocess.run(["git", "add", "-A"], cwd=proj, env=env, check=True)
        subprocess.run(["git", "commit", "-q", "-m", "fixture"], cwd=proj, env=env, check=True)
    return root


def main() -> None:
    ap = argparse.ArgumentParser()
    ap.add_argument("--name", default="discovery")
    ap.add_argument("--no-git", action="store_true")
    ap.add_argument("--no-claude-md", action="store_true",
                    help="omit CLAUDE.md and CLAUDE.local.md to test AGENTS.md handling")
    a = ap.parse_args()
    print(build(a.name, not a.no_git, not a.no_claude_md))


if __name__ == "__main__":
    main()
