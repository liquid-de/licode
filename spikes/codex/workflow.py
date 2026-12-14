#!/usr/bin/env python3
"""Codex 0.2 workflow against a local mock model (no provider contacted).

Cases: command approval accepted and declined, untrusted approval policy,
interrupt during a running command and during a pending approval, per-turn
model and approval-policy overrides, resume in a new process, fork, ephemeral
history, account status, provider error and unexpected app-server exit.

Each case uses a fresh fixture, a synthetic CODEX_HOME, the mock Responses
endpoint and a synthetic ACCESS_TOKEN. Threads start read-only (see E04:
workspace-write at thread start persists folder trust). Sanitized protocol
fixtures go to protocol/codex/<version>/.

Usage: workflow.py [--only CASE ...]
"""

from __future__ import annotations

import argparse
import json
import os
import signal
import sys
import time
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "lib"))
import licode_spike as ls  # noqa: E402
from e01_e04_e06 import Case, TOKEN  # noqa: E402
from mock_responses import MockResponses  # noqa: E402

ESCALATED_WRITE = {"fn": "exec_command", "args": {
    "cmd": "echo approved > approved.txt", "sandbox_permissions": "require_escalated",
    "justification": "Write approved.txt in the project"}}
RO = {"approvalPolicy": "on-request", "sandbox": "read-only"}

is_req = lambda m: "method" in m and "id" in m  # noqa: E731
done = lambda m: m.get("method") == "turn/completed"  # noqa: E731


def turn_status(m):
    t = (m or {}).get("params", {}).get("turn", {})
    return {"status": t.get("status"), "error": (t.get("error") or {}).get("message") if t.get("error") else None}


def start_turn(c: Case, text: str, rid: int, **params):
    c.session.send({"id": rid, "method": "turn/start", "params": {
        "threadId": c.tid, "input": [{"type": "text", "text": text}], **params}})


def answer_all(c: Case, decision, log: list):
    def on(m):
        if is_req(m):
            log.append({"method": m["method"],
                        "keys": sorted(m.get("params", {}).keys()),
                        "reason": m.get("params", {}).get("reason")})
            c.session.send({"id": m["id"], "result": {"decision": decision}})
    return on


def approval_case(name, mock, decision, policy="on-request", script=None):
    c = Case(name, mock, hooks=False)
    c.start({"approvalPolicy": policy, "sandbox": "read-only"})
    mock.script = script or [ESCALATED_WRITE, {"say": "done"}]
    log = []
    start_turn(c, "Write the file.", 3)
    end = c.session.wait_for(done, 60, answer_all(c, decision, log))
    resolved = [m for m in c.session.seen if m.get("method") == "serverRequest/resolved"]
    items = [m["params"]["item"] for m in c.session.seen
             if m.get("method") == "item/completed" and m["params"]["item"].get("type") == "commandExecution"]
    out = c.finish()
    return c, {"requests": log, "resolved_notifications": len(resolved),
               "command_items": [{k: i.get(k) for k in ("status", "exitCode")} for i in items],
               "file_written": (c.proj / "approved.txt").exists(), "turn": turn_status(end),
               "trust_written": out["trust_written"]}


def case_interrupt_command(mock):
    c = Case("wf-interrupt-command", mock, hooks=False)
    c.start({"approvalPolicy": "never", "sandbox": "read-only"})
    mock.script = [{"fn": "exec_command", "args": {"cmd": "sleep 20", "yield_time_ms": 30000}}, {"say": "done"}]
    start_turn(c, "Wait.", 3)
    started = c.session.wait_for(lambda m: m.get("method") == "item/started"
                                 and m["params"]["item"].get("type") == "commandExecution", 30)
    turn_id = (started or {}).get("params", {}).get("turnId")
    t0 = time.monotonic()
    c.session.send({"id": 4, "method": "turn/interrupt", "params": {"threadId": c.tid, "turnId": turn_id}})
    resp = c.session.wait_for(lambda m: m.get("id") == 4, 30)
    end = c.session.wait_for(done, 30)
    elapsed = round(time.monotonic() - t0, 2)
    # The thread stays usable afterwards.
    mock.script = [{"say": "ready"}]
    start_turn(c, "Again.", 5)
    end2 = c.session.wait_for(done, 30)
    c.finish()
    return c, {"command_started": bool(started), "interrupt_response": "result" in (resp or {}),
               "turn": turn_status(end), "seconds_to_completion": elapsed, "next_turn": turn_status(end2)}


def case_interrupt_approval(mock):
    c = Case("wf-interrupt-approval", mock, hooks=False)
    c.start(RO)
    mock.script = [ESCALATED_WRITE, {"say": "done"}]
    start_turn(c, "Write the file.", 3)
    req = c.session.wait_for(is_req, 30)
    turn_id = (req or {}).get("params", {}).get("turnId")
    c.session.send({"id": 4, "method": "turn/interrupt", "params": {"threadId": c.tid, "turnId": turn_id}})
    end = c.session.wait_for(done, 30)
    resolved = [m for m in c.session.seen if m.get("method") == "serverRequest/resolved"]
    # Answer the stale request.
    if req:
        c.session.send({"id": req["id"], "result": {"decision": "accept"}})
    time.sleep(1)
    c.finish()
    return c, {"request_pending": bool(req), "turn": turn_status(end),
               "resolved_notifications": len(resolved),
               "file_written_after_late_accept": (c.proj / "approved.txt").exists()}


def case_overrides(mock):
    c = Case("wf-overrides", mock, hooks=False)
    c.start(RO)
    mock.script = [{"say": "one"}]
    start_turn(c, "First.", 3, model="mock-model-b")
    c.session.wait_for(done, 30)
    body1 = json.loads(mock.requests[-1]["text"])
    log = []
    mock.script = [ESCALATED_WRITE, {"say": "done"}]
    start_turn(c, "Write.", 4, approvalPolicy="never")
    end = c.session.wait_for(done, 30, answer_all(c, "accept", log))
    c.finish()
    return c, {"model_in_request_after_override": body1.get("model"),
               "approval_requests_with_never": len(log), "turn": turn_status(end),
               "file_written": (c.proj / "approved.txt").exists()}


def case_resume_fork(mock):
    c = Case("wf-resume", mock, hooks=False)
    c.start(RO)
    mock.script = [{"say": "first answer RESUME-CANARY-1A1"}]
    start_turn(c, "Remember RESUME-USER-2B2.", 3)
    c.session.wait_for(done, 30)
    tid = c.tid
    c.finish()
    # New process, same CODEX_HOME.
    c2 = Case.__new__(Case)
    c2.__dict__.update(c.__dict__)
    s = ls.Session("c-wf-resume-2", [ls.resolve("codex"), "app-server"], c.cwd, c.env)
    c2.session = s
    s.send({"id": 1, "method": "initialize", "params": {"clientInfo": {"name": "licode-spike", "version": "0"}}})
    s.wait_for(lambda m: m.get("id") == 1, 30)
    s.send({"method": "initialized"})
    s.send({"id": 2, "method": "thread/resume", "params": {"threadId": tid, **RO}})
    r = s.wait_for(lambda m: m.get("id") == 2, 30) or {}
    res = r.get("result", {})
    c2.tid = tid
    mock.script = [{"say": "resumed"}]
    start_turn(c2, "Continue.", 3)
    s.wait_for(done, 30)
    history_sent = "RESUME-USER-2B2" in mock.requests[-1]["text"]
    s.send({"id": 6, "method": "thread/fork", "params": {"threadId": tid, **RO}})
    f = s.wait_for(lambda m: m.get("id") == 6, 30) or {}
    fork_id = f.get("result", {}).get("thread", {}).get("id")
    c2.tid = fork_id
    mock.script = [{"say": "forked"}]
    start_turn(c2, "In the fork.", 7)
    s.wait_for(done, 30)
    fork_history = "RESUME-USER-2B2" in mock.requests[-1]["text"]
    sb = res.get("sandbox") or {}
    run = s.close()
    run.save()
    return c2, {"resume_error": str(r.get("error"))[:200] if r.get("error") else None,
                "resume_effective": {"approvalPolicy": res.get("approvalPolicy"),
                                     "sandbox": sb.get("type") if isinstance(sb, dict) else sb,
                                     "approvalsReviewer": res.get("approvalsReviewer")},
                "resume_sends_history": history_sent,
                "fork_new_id": bool(fork_id) and fork_id != tid,
                "fork_sends_history": fork_history,
                "trust_written": f'[projects."{c.proj}"]' in (c.home / "config.toml").read_text()}


def case_history(mock):
    out = {}
    for name, eph in (("wf-history-saved", False), ("wf-history-ephemeral", True)):
        c = Case(name, mock, hooks=False)
        c.start({**RO, "ephemeral": eph})
        mock.script = [{"say": "ok"}]
        start_turn(c, "Hello.", 3)
        c.session.wait_for(done, 30)
        c.finish()
        sessions = list((c.home / "sessions").rglob("*.jsonl")) if (c.home / "sessions").exists() else []
        out[name] = {"ephemeral": eph, "session_files": len(sessions),
                     "sqlite_files": sorted(p.name for p in c.home.glob("*.sqlite"))}
    return c, out


def case_account(mock):
    c = Case("wf-account", mock, hooks=False)
    c.start(RO)
    acc = c.call(20, "account/read", {})
    c.finish()
    return c, {"account_read": ls.sanitize(acc.get("result") or acc.get("error"))}


def case_provider_error(mock):
    c = Case("wf-provider-error", mock, hooks=False)
    c.start(RO)
    mock.script = [{"error": 500}, {"error": 500}, {"error": 500}]
    start_turn(c, "Hello.", 3)
    end = c.session.wait_for(done, 60)
    errors = [m.get("params", {}) for m in c.session.seen if m.get("method") == "error"]
    c.finish()
    return c, {"turn": turn_status(end), "error_notifications": len(errors),
               "error_will_retry": [e.get("willRetry") for e in errors]}


def case_runtime_exit(mock):
    c = Case("wf-runtime-exit", mock, hooks=False)
    c.start({"approvalPolicy": "never", "sandbox": "read-only"})
    mock.script = [{"fn": "exec_command", "args": {"cmd": "sleep 20", "yield_time_ms": 30000}}]
    start_turn(c, "Wait.", 3)
    c.session.wait_for(lambda m: m.get("method") == "item/started"
                       and m["params"]["item"].get("type") == "commandExecution", 30)
    os.killpg(c.session.proc.pid, signal.SIGKILL)
    end = c.session.wait_for(done, 10)
    run = c.session.close()
    run.save()
    return c, {"turn_completed_seen": bool(end), "exit_code": run.exit_code,
               "note": "the adapter sees end of output with no turn/completed"}


CASES = {
    "approval-accept": lambda m: approval_case("wf-approval-accept", m, "accept"),
    "approval-decline": lambda m: approval_case("wf-approval-decline", m, "decline"),
    "approval-untrusted-policy": lambda m: approval_case(
        "wf-approval-untrusted", m, "decline", policy="untrusted",
        script=[{"shell": "echo hi > plain.txt"}, {"say": "done"}]),
    "interrupt-command": case_interrupt_command,
    "interrupt-approval": case_interrupt_approval,
    "overrides": case_overrides,
    "resume-fork": case_resume_fork,
    "history": case_history,
    "account": case_account,
    "provider-error": case_provider_error,
    "runtime-exit": case_runtime_exit,
}


def scrub(msg: dict) -> dict:
    """Drop user-level skill inventories that leak in from ~/.agents/skills."""
    msg = json.loads(json.dumps(msg))
    res = msg.get("result")
    if isinstance(res, dict) and isinstance(res.get("data"), list):
        for d in res["data"]:
            if isinstance(d, dict) and isinstance(d.get("skills"), list):
                d["skills"] = [s for s in d["skills"] if s.get("scope") == "repo"]
    return msg


def main() -> None:
    ap = argparse.ArgumentParser()
    ap.add_argument("--only", nargs="*")
    a = ap.parse_args()
    ver = ls.version("codex")
    mock = MockResponses(TOKEN)
    out = ls.SPIKE_DIR / "results" / f"codex-workflow-{ver}.json"
    out.parent.mkdir(parents=True, exist_ok=True)
    results = json.loads(out.read_text()) if out.exists() else {}
    try:
        for name, fn in CASES.items():
            if a.only and name not in a.only:
                continue
            print(f"== {name}", flush=True)
            c, res = fn(mock)
            results[name] = res
            print(json.dumps(res)[:1200], flush=True)
            if c.session:
                ls.write_fixture(ls.REPO_ROOT / "protocol" / "codex" / ver / "fixtures" / f"{name}.jsonl",
                                 c.session.run, "codex", ver, note=f"local mock model; {name}",
                                 transform=scrub)
            out.write_text(json.dumps(results, indent=1))
    finally:
        mock.close()
    ev = ls.REPO_ROOT / "spikes" / "evidence" / "codex" / ver / "workflow.json"
    ev.write_text(json.dumps(ls.sanitize({"codex": ver, "model": "local mock", **results}), indent=1) + "\n")
    print(f"evidence: {ev}")


if __name__ == "__main__":
    main()
