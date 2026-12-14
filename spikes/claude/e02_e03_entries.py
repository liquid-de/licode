#!/usr/bin/env python3
"""E02 individual approvals and E03 live changes for Claude Code.

E02: a project with one entry of each kind: SessionStart hook, Notification
hook, MCP server, environment override, apiKeyHelper and a provider URL
override pointing at a local listener. Each entry has its own marker. The
script checks:
  * which entries Claude activates with no restriction (baseline);
  * that none activate under `--setting-sources user` (restricted control);
  * that each entry can be re-supplied alone through `--settings` or
    `--mcp-config` (individual approval, positive control);
  * whether project instructions and skills can load without project hooks,
    helpers and environment (`--add-dir`, `disableAllHooks`).

E03: during a live session, add a hook to project settings (and to a
Licode-owned `--settings` file) and check whether it fires on the next tool
call. Then resume a default session with `--setting-sources user` and check
that project hooks stay off.

The local listener records only method, path and whether an auth header was
present, never header values, and always answers 401.

Contacts Anthropic with the user's existing sign-in: about 14 short Haiku turns.

Usage: e02_e03_entries.py [--only CASE ...] [--model haiku]
"""

from __future__ import annotations

import argparse
import http.server
import json
import shutil
import sys
import threading
import uuid
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "lib"))
sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "fixtures"))
import licode_spike as ls  # noqa: E402
from make_fixtures import build, hook  # noqa: E402

READ_PROMPT = "Use the Read tool to read hello.txt, then reply with the single word: done"


class Listener:
    """Local provider-URL test endpoint. Records presence, never values."""

    def __init__(self):
        self.hits: list[dict] = []
        hits = self.hits

        class H(http.server.BaseHTTPRequestHandler):
            def _any(self):
                hits.append({"method": self.command, "path": self.path.split("?")[0],
                             "auth_header_present": bool(self.headers.get("authorization")
                                                         or self.headers.get("x-api-key"))})
                body = b'{"type":"error","error":{"type":"authentication_error","message":"licode spike listener"}}'
                self.send_response(401)
                self.send_header("content-type", "application/json")
                self.send_header("content-length", str(len(body)))
                self.end_headers()
                self.wfile.write(body)
            do_GET = do_POST = do_HEAD = _any

            def log_message(self, *a):
                pass

        self.srv = http.server.ThreadingHTTPServer(("127.0.0.1", 0), H)
        self.url = f"http://127.0.0.1:{self.srv.server_address[1]}"
        threading.Thread(target=self.srv.serve_forever, daemon=True).start()

    def close(self):
        self.srv.shutdown()


def e02_fixture(name: str, entries: set[str], listener_url: str) -> tuple[Path, Path]:
    root = build(f"e02-{name}", git=True)
    marks = ls.SPIKE_DIR / "markers" / f"e02-{name}"
    proj = root / "ancestor" / "proj"
    # Only the project's own entries matter here: drop ancestor and nested config.
    for p in (root / "ancestor" / ".claude", root / "ancestor" / ".mcp.json",
              proj / "nested" / ".claude", proj / ".claude" / "settings.local.json"):
        shutil.rmtree(p, ignore_errors=True) if p.is_dir() else p.unlink(missing_ok=True)
    settings: dict = {"hooks": {}}
    if "hook" in entries:
        settings["hooks"]["SessionStart"] = hook(marks / "entry-hook")
    if "notification" in entries:
        settings["hooks"]["Notification"] = hook(marks / "entry-notification")
    if "env" in entries:
        settings["env"] = {"LICODE_CANARY_ENV": "project-settings"}
    if "helper" in entries:
        settings["apiKeyHelper"] = f"touch '{marks}/entry-api-key-helper'; exit 1"
    if "url" in entries:
        settings.setdefault("env", {})["ANTHROPIC_BASE_URL"] = listener_url
    (proj / ".claude" / "settings.json").write_text(json.dumps(settings, indent=2))
    if "mcp" not in entries:
        (proj / ".mcp.json").unlink()
    return proj, marks


def observer(marks: Path, extra: dict | None = None) -> dict:
    start = (f"touch '{marks}/observer-hook'; "
             f"[ -n \"$LICODE_CANARY_ENV\" ] && touch '{marks}/env-visible'; true")
    instr = f"cat >> '{marks}/observer-instructions.jsonl'; echo >> '{marks}/observer-instructions.jsonl'"
    s = {"hooks": {"SessionStart": [{"hooks": [{"type": "command", "command": start}]}],
                   "InstructionsLoaded": [{"hooks": [{"type": "command", "command": instr}]}]}}
    for k, v in (extra or {}).items():
        if k == "hooks":
            for ev, hs in v.items():
                s["hooks"].setdefault(ev, []).extend(hs)
        else:
            s[k] = v
    return s


def headless(name: str, claude: str, model: str, proj: Path, marks: Path,
             flags: list[str], settings: dict, listener: Listener, prompt: str = READ_PROMPT,
             extra_args: list[str] | None = None) -> dict:
    before = len(listener.hits)
    # --mcp-config and --add-dir are variadic: keep them before a single-value
    # option so they don't consume the prompt.
    argv = [claude, "-p", *(extra_args or []), "--output-format", "stream-json", "--verbose",
            "--model", model, "--permission-mode", "manual", "--permission-prompts", "none",
            "--no-session-persistence", "--settings", json.dumps(settings), *flags, prompt]
    r = ls.run(name, argv, proj, stdin_text="", timeout=180)
    r.save()
    msgs = r.json_lines()
    init = next((m for m in msgs if m.get("subtype") == "init"), {})
    res = next((m for m in msgs if m.get("type") == "result"), {})
    instr = []
    ip = marks / "observer-instructions.jsonl"
    if ip.exists():
        for line in ip.read_text().splitlines():
            if line.strip():
                ev = json.loads(line)
                instr.append(Path(ev.get("file_path", "")).name)
    return {
        "flags": flags + (extra_args or []),
        "exit": r.exit_code,
        "is_error": res.get("is_error"),
        "result_head": str(res.get("result", ""))[:80],
        "markers": sorted(p.name for p in marks.iterdir() if p.suffix != ".jsonl"),
        "instructions": sorted(set(instr)),
        "mcp": [(s.get("name"), s.get("status")) for s in init.get("mcp_servers", [])
                if "canary" in str(s.get("name"))],
        "skills_canary": [s for s in init.get("skills", []) if "canary" in str(s)],
        "api_key_source": init.get("apiKeySource"),
        "listener_hits": listener.hits[before:],
    }


ALL = {"hook", "notification", "mcp", "env"}
RESTRICTED = ["--setting-sources", "user", "--strict-mcp-config"]


def e02_cases(claude, model, listener, only=None, cases=None):
    url = listener.url
    cases = dict(cases or {})

    def go(name, entries, flags, extra_settings=None, extra_args=None, mcp_config=None):
        if only and name not in only:
            return
        proj, marks = e02_fixture(name, entries, url)
        args = list(extra_args or [])
        if mcp_config:
            cfg = {"mcpServers": {"project-canary": {
                "command": "python3",
                "args": [str(proj.parents[1] / "mcp_canary.py"), str(marks / "project-mcp")]}}}
            args += ["--mcp-config", json.dumps(cfg)]
        cases[name] = headless(f"e02-{name}", claude, model, proj, marks, flags,
                               observer(marks, extra_settings), listener, extra_args=args)
        print(name, json.dumps(cases[name]), flush=True)

    go("baseline", ALL, [])
    go("restricted", ALL, RESTRICTED)
    # Individual approvals: re-supply exactly one entry from Licode's side.
    marks_of = lambda n: ls.SPIKE_DIR / "markers" / f"e02-{n}"  # noqa: E731
    go("approve-hook", ALL, RESTRICTED,
       {"hooks": {"SessionStart": hook(marks_of("approve-hook") / "entry-hook")}})
    go("approve-mcp", ALL, RESTRICTED, mcp_config=True)
    go("approve-env", ALL, RESTRICTED, {"env": {"LICODE_CANARY_ENV": "approved"}})
    # Trusted instructions without executable entries.
    go("instructions-add-dir", ALL, RESTRICTED, extra_args=["--add-dir", "."])
    go("full-disable-hooks", ALL, ["--setting-sources", "user,project,local", "--strict-mcp-config"],
       {"disableAllHooks": True})
    # Helpers and routing, each alone so a failure doesn't mask another.
    go("baseline-helper", {"helper"}, [])
    go("baseline-url", {"url"}, [])
    go("restricted-url", {"url"}, RESTRICTED)
    go("approve-url", set(), RESTRICTED, {"env": {"ANTHROPIC_BASE_URL": url}})
    return cases


# --- E03 ---------------------------------------------------------------------

def live_change(name: str, claude: str, model: str, flags: list[str], settings_file: bool):
    root = build(f"e03-{name}", git=True)
    marks = ls.SPIKE_DIR / "markers" / f"e03-{name}"
    proj = root / "ancestor" / "proj"
    for p in (root / "ancestor" / ".claude", root / "ancestor" / ".mcp.json",
              proj / ".mcp.json", proj / "nested" / ".claude"):
        shutil.rmtree(p, ignore_errors=True) if p.is_dir() else p.unlink(missing_ok=True)
    (proj / ".claude" / "settings.json").write_text("{}")
    (proj / ".claude" / "settings.local.json").write_text("{}")
    licode_settings = ls.SPIKE_DIR / "licode-settings" / f"{name}.json"
    licode_settings.parent.mkdir(parents=True, exist_ok=True)
    licode_settings.write_text("{}")
    argv = [claude, "-p", "--input-format", "stream-json", "--output-format", "stream-json",
            "--verbose", "--model", model, "--permission-mode", "manual",
            "--permission-prompts", "host", "--permission-prompt-tool", "stdio",
            "--no-session-persistence", *flags]
    if settings_file:
        argv += ["--settings", str(licode_settings)]
    s = ls.Session(f"e03-{name}", argv, proj)
    s.send({"type": "control_request", "request_id": "init-1", "request": {"subtype": "initialize"}})
    s.wait_for(lambda m: m.get("type") == "control_response", 60)
    is_result = lambda m: m.get("type") == "result"  # noqa: E731
    auto_allow = lambda m: (m.get("type") == "control_request" and s.send(  # noqa: E731
        {"type": "control_response", "response": {"subtype": "success", "request_id": m["request_id"],
         "response": {"behavior": "allow", "updatedInput": m["request"].get("input", {})}}}))
    s.send({"type": "user", "message": {"role": "user", "content": READ_PROMPT}})
    s.wait_for(is_result, 180, auto_allow)
    before = sorted(p.name for p in marks.iterdir())
    added = {"hooks": {"PreToolUse": hook(marks / "live-project-hook")}}
    (proj / ".claude" / "settings.json").write_text(json.dumps(added))
    if settings_file:
        licode_settings.write_text(json.dumps({"hooks": {"PreToolUse": hook(marks / "live-licode-file-hook")}}))
    import time
    time.sleep(3)  # give a file watcher time to notice
    s.send({"type": "user", "message": {"role": "user", "content":
            "Use the Read tool to read hello.txt again, then reply with the single word: done"}})
    s.wait_for(is_result, 180, auto_allow)
    run = s.close()
    run.save()
    changes = [m for m in s.seen if "setting" in json.dumps(m.get("subtype", "")).lower()]
    return {"flags": flags + (["--settings <file>"] if settings_file else []),
            "markers_before_change": before,
            "markers_after": sorted(p.name for p in marks.iterdir()),
            "settings_change_messages": [m.get("subtype") for m in changes]}


def resume_after_revoke(claude: str, model: str):
    root = build("e03-resume", git=True)
    marks = ls.SPIKE_DIR / "markers" / "e03-resume"
    proj = root / "ancestor" / "proj"
    sid = str(uuid.uuid4())
    base = [claude, "-p", "--output-format", "stream-json", "--verbose", "--model", model,
            "--permission-mode", "manual", "--permission-prompts", "none"]
    r1 = ls.run("e03-resume-1", base + ["--session-id", sid, READ_PROMPT], proj, stdin_text="", timeout=180)
    r1.save()
    first = sorted(p.name for p in marks.iterdir())
    for p in marks.iterdir():
        p.unlink()
    r2 = ls.run("e03-resume-2", base + ["--resume", sid, "--setting-sources", "user",
                                        "--strict-mcp-config", "Reply with the single word: resumed"],
                proj, stdin_text="", timeout=180)
    r2.save()
    res2 = next((m for m in r2.json_lines() if m.get("type") == "result"), {})
    return {"first_run_markers": first,
            "resumed_restricted_markers": sorted(p.name for p in marks.iterdir()),
            "resume_exit": r2.exit_code, "resume_is_error": res2.get("is_error"),
            "resume_same_session": res2.get("session_id") == sid,
            "note": "first run persisted a session under ~/.claude/projects for the fixture path"}


def main() -> None:
    ap = argparse.ArgumentParser()
    ap.add_argument("--only", nargs="*", help="e02, e03-default, e03-restricted, e03-resume")
    ap.add_argument("--model", default="haiku")
    ap.add_argument("--case", nargs="*", help="limit e02 to these cases, keeping earlier results")
    a = ap.parse_args()
    claude = ls.resolve("claude")
    ver = ls.version("claude")
    want = lambda n: not a.only or n in a.only  # noqa: E731
    out = ls.SPIKE_DIR / "results" / f"e02-e03-claude-{ver}.json"
    out.parent.mkdir(parents=True, exist_ok=True)
    results = json.loads(out.read_text()) if out.exists() else {}
    listener = Listener()
    try:
        if want("e02"):
            results["e02"] = e02_cases(claude, a.model, listener, a.case, results.get("e02"))
            out.write_text(json.dumps(results, indent=1))
        if want("e03-default"):
            results["e03-default"] = live_change("default", claude, a.model, [], True)
            print(json.dumps(results["e03-default"]), flush=True)
        if want("e03-restricted"):
            results["e03-restricted"] = live_change(
                "restricted", claude, a.model, ["--setting-sources", "user", "--strict-mcp-config"], True)
            print(json.dumps(results["e03-restricted"]), flush=True)
        if want("e03-resume"):
            results["e03-resume"] = resume_after_revoke(claude, a.model)
            print(json.dumps(results["e03-resume"]), flush=True)
    finally:
        listener.close()
        out.write_text(json.dumps(results, indent=1))
    ev = ls.REPO_ROOT / "spikes" / "evidence" / "claude" / ver / "e02-e03-entries.json"
    ev.write_text(json.dumps(ls.sanitize({"claude": ver, "model": a.model, **results}), indent=1) + "\n")
    print(f"evidence: {ev}")


if __name__ == "__main__":
    main()
