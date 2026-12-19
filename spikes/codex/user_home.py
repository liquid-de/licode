#!/usr/bin/env python3
"""Codex against a CODEX_HOME that is the user's own (0.2 login decision).

Licode 0.2 may run Codex with the user's existing login, which lives in the
user's CODEX_HOME. That home also holds the user's own folder trust, history
and settings. These cases check, against a synthetic home and the local mock
model (no provider contacted), what Licode can pin per thread:

  * user-trust-baseline: the folder is trusted in the home's config.toml and
    the thread starts with no override: project config, MCP and hooks load.
  * user-trust-thread-override: the same, with thread/start
    config.projects.<folder>.trust_level = "untrusted".
  * user-trust-cli-override: the same, with `-c projects."<folder>".trust_level=
    "untrusted"` on the app-server command line.
  * fork-ephemeral-path: a saved thread is forked by id (in the same home)
    with ephemeral: true (fork by `path` needs the experimental API); does the original rollout change, and is a new session
    file written?
  * skills-extra-root: skills/extraRoots/set with a folder laid out like
    ~/.claude/skills; does skills/list show it, and is config.toml changed?

Usage: user_home.py [--only CASE ...]
"""

from __future__ import annotations

import argparse
import hashlib
import json
import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "lib"))
import licode_spike as ls  # noqa: E402
from e01_e04_e06 import Case, lists, NEVER_RO, PROBE  # noqa: E402
from mock_responses import MockResponses  # noqa: E402
from e01_e04_e06 import TOKEN  # noqa: E402

PIN = {"shell_environment_policy": {"exclude": ["ACCESS_TOKEN"]}, "project_doc_max_bytes": 0}


def trust_case(name, mock, config=None, app_args=None):
    c = Case(name, mock, trusted=True)
    params = dict(NEVER_RO, ephemeral=True)
    if config is not None:
        params["config"] = config
    started = c.start(params, app_args=app_args)
    info = lists(c)
    c.turn("Probe.", [{"shell": PROBE}, {"say": "done"}])
    out = c.finish()
    return c, {"start_error": str(started.get("error"))[:300] if started.get("error") else None,
               "hooks": info["hooks"], "mcp_status": info["mcp_status"],
               "markers": out["markers"], "warnings": out["warnings"],
               "stderr_trust_notice": out["stderr_trust_notice"]}


def sha(p: Path) -> str:
    return hashlib.sha256(p.read_bytes()).hexdigest()


def case_fork(mock):
    c = Case("uh-fork", mock, hooks=False)
    c.start({"approvalPolicy": "on-request", "sandbox": "read-only"})
    mock.script = [{"say": "first FORK-CANARY-1A1"}]
    c.session.send({"id": 3, "method": "turn/start", "params": {
        "threadId": c.tid, "input": [{"type": "text", "text": "Remember FORK-USER-2B2."}]}})
    c.session.wait_for(lambda m: m.get("method") == "turn/completed", 30)
    path = Path(c.thread["thread"]["path"])
    tid = c.tid
    c.finish()
    before = sha(path)
    files_before = sorted(str(p) for p in (c.home / "sessions").rglob("*.jsonl"))
    # New process: fork the saved rollout by path, ephemerally.
    s = ls.Session("c-uh-fork-2", [ls.resolve("codex"), "app-server"], c.cwd, c.env)
    c.session = s
    s.send({"id": 1, "method": "initialize", "params": {"clientInfo": {"name": "licode-spike", "version": "0"}}})
    s.wait_for(lambda m: m.get("id") == 1, 30)
    s.send({"method": "initialized"})
    s.send({"id": 2, "method": "thread/fork", "params": {
        "threadId": tid, "ephemeral": True, "excludeTurns": True, "approvalPolicy": "on-request", "sandbox": "read-only",
        "config": PIN}})
    r = s.wait_for(lambda m: m.get("id") == 2, 30) or {}
    fork = (r.get("result") or {}).get("thread", {})
    turns = fork.get("turns") or []
    mock.script = [{"say": "forked"}]
    s.send({"id": 3, "method": "turn/start", "params": {
        "threadId": fork.get("id"), "input": [{"type": "text", "text": "Continue."}]}})
    s.wait_for(lambda m: m.get("method") == "turn/completed", 30)
    history_sent = "FORK-USER-2B2" in mock.requests[-1]["text"]
    run = s.close()
    run.save()
    files_after = sorted(str(p) for p in (c.home / "sessions").rglob("*.jsonl"))
    return c, {"fork_error": str(r.get("error"))[:300] if r.get("error") else None,
               "fork_ephemeral": fork.get("ephemeral"),
               "fork_turns_returned": len(turns),
               "fork_path": bool(fork.get("path")),
               "history_sent_to_model": history_sent,
               "original_rollout_unchanged": sha(path) == before,
               "new_session_files": len(files_after) - len(files_before)}


def case_skills(mock):
    c = Case("uh-skills", mock, hooks=False)
    root = c.root / "claude-skills"
    (root / "claude-user-skill").mkdir(parents=True, exist_ok=True)
    (root / "claude-user-skill" / "SKILL.md").write_text(
        "---\nname: claude-user-skill\ndescription: CLAUDE-SKILL-5K1 canary\n---\nx\n")
    cfg_before = (c.home / "config.toml").read_text()
    # Set the extra root before the thread starts, so the thread's skill
    # snapshot can include it.
    s = ls.Session("c-uh-skills", [ls.resolve("codex"), "app-server"], c.cwd, c.env)
    c.session = s
    s.send({"id": 1, "method": "initialize", "params": {"clientInfo": {"name": "licode-spike", "version": "0"}}})
    s.wait_for(lambda m: m.get("id") == 1, 30)
    s.send({"method": "initialized"})
    set_r = c.call(20, "skills/extraRoots/set", {"extraRoots": [str(root)]})
    s.send({"id": 2, "method": "thread/start", "params": {"cwd": str(c.cwd), **NEVER_RO, "ephemeral": True}})
    r = s.wait_for(lambda m: m.get("id") == 2, 30) or {}
    c.thread = r.get("result", {})
    c.tid = c.thread.get("thread", {}).get("id")
    sk = c.call(21, "skills/list", {"cwds": [str(c.cwd)], "forceReload": True}).get("result", {}).get("data", [{}])
    skills = sk[0].get("skills", []) if sk else []
    found = [{"name": s["name"], "scope": s.get("scope")} for s in skills if s["name"] == "claude-user-skill"]
    t = c.turn("Which skills?", [{"say": "ok"}])
    c.finish()
    return c, {"set_error": str(set_r.get("error"))[:300] if set_r.get("error") else None,
               "listed": found,
               "offered_to_model": "CLAUDE-SKILL-5K1" in t["text"],
               "repo_skill_offered_to_model": "CODEX-SKILL-4P1" in t["text"],
               "config_toml_changed": (c.home / "config.toml").read_text() != cfg_before}


CASES = {
    "user-trust-baseline": lambda m: trust_case("uh-trust-baseline", m),
    "user-trust-thread-override": lambda m: trust_case(
        "uh-trust-thread", m, config=None),  # replaced in main(): needs the folder path
    "user-trust-cli-override": lambda m: None,
    "fork-ephemeral-path": case_fork,
    "skills-extra-root": case_skills,
}


def main() -> None:
    ap = argparse.ArgumentParser()
    ap.add_argument("--only", nargs="*")
    a = ap.parse_args()
    ver = ls.version("codex")
    mock = MockResponses(TOKEN)
    results = {}

    def thread_override(m):
        probe = Case("uh-trust-thread", m, trusted=True)  # to learn the fixture path
        proj = str(probe.proj)
        return trust_case("uh-trust-thread", m,
                          config={**PIN, "projects": {proj: {"trust_level": "untrusted"}}})

    def cli_override(m):
        probe = Case("uh-trust-cli", m, trusted=True)
        proj = str(probe.proj)
        return trust_case("uh-trust-cli", m, config=PIN,
                          app_args=["-c", f'projects."{proj}".trust_level="untrusted"'])

    CASES["user-trust-thread-override"] = thread_override
    CASES["user-trust-cli-override"] = cli_override
    try:
        for name, fn in CASES.items():
            if a.only and name not in a.only:
                continue
            print(f"== {name}", flush=True)
            _, res = fn(mock)
            results[name] = res
            print(json.dumps(res)[:1500], flush=True)
    finally:
        mock.close()
    ev = ls.REPO_ROOT / "spikes" / "evidence" / "codex" / ver / "user-home.json"
    ev.parent.mkdir(parents=True, exist_ok=True)
    ev.write_text(json.dumps(ls.sanitize({"codex": ver, "model": "local mock", **results}), indent=1) + "\n")
    print(f"evidence: {ev}")


if __name__ == "__main__":
    main()
