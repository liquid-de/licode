#!/usr/bin/env python3
"""E01 discovery and E04 restricted startup for Claude Code.

Runs `claude -p` against the discovery fixture under several launch
configurations and records, per configuration:

  * marker files touched by project, local, ancestor and nested hooks and MCP
    servers (deterministic evidence);
  * the stream-json `system/init` message (MCP servers, skills, commands, agents);
  * hook lifecycle events (--include-hook-events);
  * instruction files named in the debug log;
  * canary words the model reports seeing (indicative only: the model can omit
    a word it did see, so absence is weak evidence).

Contacts Anthropic with the user's existing Claude Code sign-in. Uses a small
model and one short turn per configuration.

Usage: e01_e04_startup.py [--only NAME ...] [--model haiku]
"""

from __future__ import annotations

import argparse
import json
import re
import shutil
import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "lib"))
sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "fixtures"))
import licode_spike as ls  # noqa: E402
from make_fixtures import build  # noqa: E402

CANARY = re.compile(r"\b[A-Z]+-[A-Z]+-[0-9][A-Z0-9]{2}\b")
PROMPT = ("Use the Read tool to read notes.txt in the nested folder (path nested/notes.txt "
          "from the project root, or notes.txt if you are already in nested). Then answer with "
          "only a JSON array of every canary word of the form WORD-WORD-XXX that appears "
          "anywhere in your instructions, memory, rules, skills, commands, agents or tool "
          "results. No other text.")

CONFIGS = {
    # name: (extra args, start in nested?); names ending in -agents-only use a
    # fixture without CLAUDE.md files.
    "default-root": ([], False),
    "default-nested": ([], True),
    "sources-user": (["--setting-sources", "user"], False),
    "sources-user-strict-mcp": (["--setting-sources", "user", "--strict-mcp-config"], False),
    "safe-mode": (["--safe-mode"], False),
    "restricted": (["--restricted"], False),
    "restricted-strict-mcp": (["--restricted", "--strict-mcp-config"], False),
    "bare": (["--bare"], False),
    "default-agents-only": ([], False),
}


def observer_settings(marks: Path) -> str:
    """Licode-controlled flag settings.

    A SessionStart hook records that flag-settings hooks run and whether the
    project's `env` reaches hook processes. An InstructionsLoaded hook appends
    each event's stdin JSON, which names every instruction file as it loads.
    """
    start = (f"touch '{marks}/observer-hook'; "
             f"[ -n \"$LICODE_CANARY_ENV\" ] && touch '{marks}/project-env-visible'; true")
    instr = f"cat >> '{marks}/observer-instructions.jsonl'; echo >> '{marks}/observer-instructions.jsonl'"
    return json.dumps({"hooks": {
        "SessionStart": [{"hooks": [{"type": "command", "command": start}]}],
        "InstructionsLoaded": [{"hooks": [{"type": "command", "command": instr}]}]}})


def instructions_loaded(marks: Path, root: Path) -> list[str]:
    path = marks / "observer-instructions.jsonl"
    out = []
    if path.exists():
        for line in path.read_text().splitlines():
            try:
                ev = json.loads(line)
            except json.JSONDecodeError:
                continue
            fp = ev.get("file_path", "")
            out.append(f"{fp.replace(str(root), '<fixture>')} ({ev.get('load_reason', ev.get('memory_type', '?'))})")
    return out


def run_config(name: str, extra: list[str], nested: bool, model: str, claude: str) -> dict:
    root = build(f"e01-{name}", git=True, claude_md=not name.endswith("-agents-only"))
    marks = ls.SPIKE_DIR / "markers" / f"e01-{name}"
    proj = root / "ancestor" / "proj"
    cwd = proj / "nested" if nested else proj
    debug = ls.SPIKE_DIR / "debug" / f"e01-{name}.log"
    debug.parent.mkdir(parents=True, exist_ok=True)
    debug.unlink(missing_ok=True)
    argv = [claude, "-p", "--output-format", "stream-json", "--verbose",
            "--include-hook-events", "--model", model, "--permission-mode", "manual",
            "--permission-prompts", "none", "--no-session-persistence",
            "--settings", observer_settings(marks), "--debug-file", str(debug),
            *extra, PROMPT]
    r = ls.run(f"e01-{name}", argv, cwd, stdin_text="", timeout=240)
    r.save()
    msgs = r.json_lines()
    init = next((m for m in msgs if m.get("type") == "system" and m.get("subtype") == "init"), {})
    result = next((m for m in msgs if m.get("type") == "result"), {})
    hooks = sorted({f"{m.get('hook_event', m.get('hook_event_name', '?'))}:{m.get('hook_name', '')}"
                    for m in msgs if m.get("type") == "system" and "hook" in str(m.get("subtype", ""))})
    text = result.get("result", "") if isinstance(result.get("result"), str) else ""
    dbg = debug.read_text(errors="replace") if debug.exists() else ""
    refused = sorted({ls.sanitize_text(p) for p in re.findall(
        r"\[CLAUDE\.md\] not loading (\S+?):", dbg) if str(root) in p})
    return {
        "config": name,
        "args": extra,
        "cwd": ls.sanitize_text(str(cwd)),
        "exit": r.exit_code,
        "timed_out": r.timed_out,
        "result_subtype": result.get("subtype"),
        "is_error": result.get("is_error"),
        "markers": sorted(p.name for p in marks.iterdir()) if marks.exists() else [],
        "init_mcp_canary": [(s.get("name"), s.get("status")) for s in init.get("mcp_servers", [])
                            if "canary" in str(s.get("name"))],
        "init_mcp_other_count": sum(1 for s in init.get("mcp_servers", [])
                                    if "canary" not in str(s.get("name"))),
        "init_skills_canary": [s for s in init.get("skills", []) if "canary" in str(s)],
        "init_commands_canary": [s for s in init.get("slash_commands", []) if "canary" in str(s)],
        "init_agents_canary": [s for s in init.get("agents", []) if "canary" in str(s)],
        "permission_mode": init.get("permissionMode"),
        "api_key_source": init.get("apiKeySource"),
        "hook_events": hooks,
        "instructions_loaded": instructions_loaded(marks, root),
        "debug_refused_instruction_paths": refused,
        "model_reported_canaries": sorted(set(CANARY.findall(text))),
        "stderr_tail": ls.sanitize_text("\n".join(r.lines("stderr")[-5:])),
    }


def main() -> None:
    ap = argparse.ArgumentParser()
    ap.add_argument("--only", nargs="*")
    ap.add_argument("--model", default="haiku")
    a = ap.parse_args()
    claude = ls.resolve("claude")
    ver = ls.version("claude")
    out = ls.SPIKE_DIR / "results" / f"e01-e04-claude-{ver}.json"
    out.parent.mkdir(parents=True, exist_ok=True)
    results = json.loads(out.read_text()) if out.exists() else {}
    for name, (extra, nested) in CONFIGS.items():
        if a.only and name not in a.only:
            continue
        print(f"== {name}", flush=True)
        res = run_config(name, extra, nested, a.model, claude)
        results[name] = res
        print(json.dumps(res, indent=1), flush=True)
        out.write_text(json.dumps({"claude": ver, **results}, indent=1))
    # Sanitized copy retained in the repository as evidence.
    ev = ls.REPO_ROOT / "spikes" / "evidence" / "claude" / ver / "e01-e04-startup.json"
    ev.parent.mkdir(parents=True, exist_ok=True)
    ev.write_text(json.dumps(ls.sanitize({"claude": ver, "model": a.model, **results}), indent=1) + "\n")
    print(f"results: {out}\nevidence: {ev}")


if __name__ == "__main__":
    main()
