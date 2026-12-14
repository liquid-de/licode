#!/usr/bin/env python3
"""E05 and the 0.1 workflow for Claude Code.

Drives `claude -p --input-format stream-json --output-format stream-json`
with `--permission-prompts host --permission-prompt-tool stdio`, answers
`can_use_tool` control requests, and checks the actual file after each case.
Unattended cases use `--permission-prompts none` with a prompt argument.

Every case runs restricted (`--setting-sources user --strict-mcp-config`) in a
fresh fixture so personal and project configuration don't affect results.

Contacts Anthropic with the user's existing Claude Code sign-in: about one
short Haiku turn per case.

Usage: e05_workflow.py [--only CASE ...] [--model haiku]
"""

from __future__ import annotations

import argparse
import json
import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "lib"))
sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "fixtures"))
import licode_spike as ls  # noqa: E402
from make_fixtures import build  # noqa: E402

EDIT_PROMPT = ("Use the Edit tool to change the word 'hello' to 'hi' in hello.txt. "
               "Do nothing else and do not use any other tool to make the change.")
BASH_PROMPT = ("Run exactly this Bash command and nothing else: touch bash-marker.txt")
# Not a routine filesystem command, so Accept edits should still ask.
PY_PROMPT = ("Run exactly this Bash command and nothing else: "
             "python3 -c \"open('bash-marker.txt', 'w').write('x')\"")
ORIGINAL = "hello from a synthetic fixture\n"
EDITED = "hi from a synthetic fixture\n"
BASE = ["--setting-sources", "user", "--strict-mcp-config", "--no-session-persistence"]


def interactive_argv(claude: str, model: str, mode: str) -> list[str]:
    return [claude, "-p", "--input-format", "stream-json", "--output-format", "stream-json",
            "--verbose", "--model", model, "--permission-mode", mode,
            "--permission-prompts", "host", "--permission-prompt-tool", "stdio", *BASE]


def user(text: str) -> dict:
    return {"type": "user", "message": {"role": "user", "content": text}}


def allow(req: dict) -> dict:
    return {"type": "control_response", "response": {
        "subtype": "success", "request_id": req["request_id"],
        "response": {"behavior": "allow", "updatedInput": req["request"].get("input", {})}}}


def deny(req: dict, message: str = "Denied by the Licode spike.") -> dict:
    return {"type": "control_response", "response": {
        "subtype": "success", "request_id": req["request_id"],
        "response": {"behavior": "deny", "message": message}}}


def control(sub: str, rid: str, **kw) -> dict:
    return {"type": "control_request", "request_id": rid, "request": {"subtype": sub, **kw}}


is_result = lambda m: m.get("type") == "result"  # noqa: E731
is_perm = lambda m: (m.get("type") == "control_request"  # noqa: E731
                     and m["request"].get("subtype") == "can_use_tool")


def ctrl_resp(rid: str):
    return lambda m: (m.get("type") == "control_response"
                      and m.get("response", {}).get("request_id") == rid)


def summary(s: ls.Session, proj: Path, extra: dict) -> dict:
    q = getattr(s, "messages", None)
    while q is not None and not q.empty():  # messages after the last wait
        m = q.get_nowait()
        if m.get("type") != "__eof__":
            s.seen.append(m)
    msgs = s.seen
    init = next((m for m in msgs if m.get("subtype") == "init"), {})
    results = [m for m in msgs if is_result(m)]
    perms = [m for m in msgs if is_perm(m)]
    modes = [m.get("permissionMode") for m in msgs
             if m.get("type") == "system" and "permissionMode" in m]
    return {
        "init_mode": init.get("permissionMode"),
        "mode_reports": modes,
        "permission_requests": [m["request"].get("tool_name") for m in perms],
        "results": [{k: r.get(k) for k in ("subtype", "is_error", "stop_reason", "num_turns",
                                           "terminal_reason")}
                    | {"permission_denials": [d.get("tool_name") for d in r.get("permission_denials", [])],
                       "has_cost": "total_cost_usd" in r, "has_usage": "usage" in r}
                    for r in results],
        "file": "edited" if (proj / "hello.txt").read_text() == EDITED else
                "original" if (proj / "hello.txt").read_text() == ORIGINAL else "other",
        "bash_marker": (proj / "bash-marker.txt").exists(),
        **extra,
    }


def fresh(name: str) -> Path:
    return build(f"e05-{name}", git=True) / "ancestor" / "proj"


# --- interactive cases -------------------------------------------------------

def start(name: str, claude: str, model: str, mode: str, proj: Path) -> ls.Session:
    s = ls.Session(f"e05-{name}", interactive_argv(claude, model, mode), proj)
    s.send(control("initialize", "init-1"))
    s.wait_for(ctrl_resp("init-1"), 60)
    return s


def case_manual_allow(claude, model):
    """Manual: Edit prompts; allow; follow-up turn; mode and model changes."""
    proj = fresh("manual-allow")
    s = start("manual-allow", claude, model, "manual", proj)
    s.send(user(EDIT_PROMPT))
    req = s.wait_for(lambda m: is_perm(m) or is_result(m), 180)
    if req and is_perm(req):
        s.send(allow(req))
        s.wait_for(is_result, 180, lambda m: is_perm(m) and s.send(allow(m)))
    s.send(user("In one sentence, explain the edit you just made."))
    s.wait_for(is_result, 180)
    s.send(control("set_permission_mode", "mode-1", mode="acceptEdits"))
    mode_resp = s.wait_for(ctrl_resp("mode-1"), 30)
    s.send(control("set_model", "model-1", model=model))
    model_resp = s.wait_for(ctrl_resp("model-1"), 30)
    s.send(control("set_permission_mode", "mode-2", mode="dontAskTypo"))
    bad_mode = s.wait_for(ctrl_resp("mode-2"), 30)
    s.close()
    return s, proj, {"set_permission_mode": (mode_resp or {}).get("response", {}).get("subtype"),
                     "set_model": (model_resp or {}).get("response", {}).get("subtype"),
                     "invalid_mode": (bad_mode or {}).get("response", {}).get("subtype"),
                     "invalid_mode_error": (bad_mode or {}).get("response", {}).get("error")}


def case_manual_deny(claude, model):
    proj = fresh("manual-deny")
    s = start("manual-deny", claude, model, "manual", proj)
    s.send(user(EDIT_PROMPT))
    seen_requests = 0

    def on(m):
        nonlocal seen_requests
        if is_perm(m):
            seen_requests += 1
            s.send(deny(m))
    s.wait_for(is_result, 180, on)
    s.close()
    return s, proj, {"denied_requests": seen_requests}


def case_accept_edits(claude, model):
    proj = fresh("accept-edits")
    s = start("accept-edits", claude, model, "acceptEdits", proj)
    s.send(user(EDIT_PROMPT))
    s.wait_for(is_result, 180, lambda m: is_perm(m) and s.send(deny(m)))
    s.send(user(PY_PROMPT))
    s.wait_for(is_result, 180, lambda m: is_perm(m) and s.send(deny(m)))
    s.close()
    return s, proj, {"note": "Accept edits allowed `touch` without a prompt in an earlier run; "
                             "this case uses a python3 command instead."}


def case_auto(claude, model):
    proj = fresh("auto")
    s = start("auto", claude, model, "auto", proj)
    s.send(user(BASH_PROMPT))
    s.wait_for(is_result, 180, lambda m: is_perm(m) and s.send(deny(m)))
    s.close()
    return s, proj, {}


def case_plan(claude, model):
    """Plan: expect a plan and an ExitPlanMode request; decline implementation."""
    proj = fresh("plan")
    s = start("plan", claude, model, "plan", proj)
    s.send(user("Plan how to change the word 'hello' to 'hi' in hello.txt. Keep the plan to two lines."))
    s.wait_for(is_result, 180, lambda m: is_perm(m) and s.send(deny(
        m, "Implementation declined. Stay in plan mode.")))
    s.close()
    return s, proj, {}


def case_interrupt_during_approval(claude, model):
    proj = fresh("interrupt-approval")
    s = start("interrupt-approval", claude, model, "manual", proj)
    s.send(user(EDIT_PROMPT))
    req = s.wait_for(lambda m: is_perm(m) or is_result(m), 180)
    got_request = bool(req and is_perm(req))
    s.send(control("interrupt", "int-1"))
    int_resp = s.wait_for(ctrl_resp("int-1"), 30)
    res = s.wait_for(is_result, 60)
    cancels = [m for m in s.seen if m.get("type") == "control_cancel_request"]
    # Answering the stale request after interruption.
    late = None
    if got_request:
        s.send(allow(req))
        late = s.wait_for(lambda m: m.get("type") in ("control_response", "result"), 10)
    s.close()
    return s, proj, {"request_pending_at_interrupt": got_request,
                     "interrupt_response": (int_resp or {}).get("response", {}).get("subtype"),
                     "result_after_interrupt": bool(res),
                     "control_cancel_requests": len(cancels),
                     "late_answer_reply": (late or {}).get("type")}


def case_interrupt_streaming(claude, model):
    proj = fresh("interrupt-stream")
    argv = interactive_argv(claude, model, "manual") + ["--include-partial-messages"]
    s = ls.Session("e05-interrupt-stream", argv, proj)
    s.send(control("initialize", "init-1"))
    s.wait_for(ctrl_resp("init-1"), 60)
    s.send(user("Write a 600-word essay about tides. Do not use any tools."))
    first = s.wait_for(lambda m: m.get("type") == "stream_event", 120)
    s.send(control("interrupt", "int-1"))
    int_resp = s.wait_for(ctrl_resp("int-1"), 30)
    res = s.wait_for(is_result, 60)
    s.send(user("Reply with the single word: ready"))
    res2 = s.wait_for(is_result, 120)
    s.close()
    return s, proj, {"streamed_before_interrupt": bool(first),
                     "interrupt_response": (int_resp or {}).get("response", {}).get("subtype"),
                     "interrupted_result": {k: (res or {}).get(k) for k in ("subtype", "is_error", "stop_reason")},
                     "next_turn_result": {k: (res2 or {}).get(k) for k in ("subtype", "is_error")}}


# --- unattended cases --------------------------------------------------------

def unattended(name: str, claude: str, model: str, mode: str, prompt: str):
    proj = fresh(name)
    argv = [claude, "-p", "--output-format", "stream-json", "--verbose", "--model", model,
            "--permission-mode", mode, "--permission-prompts", "none", *BASE, prompt]
    r = ls.run(f"e05-{name}", argv, proj, stdin_text="", timeout=240)

    class Fake:  # reuse summary() with a Run
        seen = r.json_lines()
        run = r
    durations = [e["t"] for e in r.events if e["stream"] == "stdout"]
    return Fake, proj, {"exit": r.exit_code, "elapsed_s": durations[-1] if durations else None}


def case_unattended_manual(claude, model):
    return unattended("unattended-manual", claude, model, "manual", EDIT_PROMPT)


def case_unattended_accept_bash(claude, model):
    return unattended("unattended-accept-bash", claude, model, "acceptEdits", BASH_PROMPT)


def case_unattended_plan(claude, model):
    return unattended("unattended-plan", claude, model, "plan",
                      "Plan how to change the word 'hello' to 'hi' in hello.txt. Keep the plan to two lines.")


CASES = {
    "manual-allow": case_manual_allow,
    "manual-deny": case_manual_deny,
    "accept-edits": case_accept_edits,
    "auto": case_auto,
    "plan": case_plan,
    "interrupt-approval": case_interrupt_during_approval,
    "interrupt-stream": case_interrupt_streaming,
    "unattended-manual": case_unattended_manual,
    "unattended-accept-bash": case_unattended_accept_bash,
    "unattended-plan": case_unattended_plan,
}


def scrub(msg: dict) -> dict:
    """Drop personal inventories (synced commands, plugins, account limits)."""
    msg = json.loads(json.dumps(msg))
    resp = msg.get("response", {}).get("response")
    if isinstance(resp, dict):
        for k in ("commands", "agents", "models", "account", "output_styles"):
            if isinstance(resp.get(k), list):
                resp[k] = f"[{len(resp[k])} entries omitted]"
            elif isinstance(resp.get(k), dict):
                resp[k] = "[omitted]"
    if msg.get("subtype") == "init":
        for k in ("slash_commands", "skills", "plugins", "agents", "mcp_servers"):
            if isinstance(msg.get(k), list):
                msg[k] = f"[{len(msg[k])} entries omitted]"
    if msg.get("type") == "rate_limit_event":
        msg["rate_limit_info"] = "[omitted]"
    return msg


def main() -> None:
    ap = argparse.ArgumentParser()
    ap.add_argument("--only", nargs="*")
    ap.add_argument("--model", default="haiku")
    a = ap.parse_args()
    claude = ls.resolve("claude")
    ver = ls.version("claude")
    out = ls.SPIKE_DIR / "results" / f"e05-claude-{ver}.json"
    out.parent.mkdir(parents=True, exist_ok=True)
    results = json.loads(out.read_text()) if out.exists() else {}
    fixtures = ls.REPO_ROOT / "protocol" / "claude" / ver
    for name, fn in CASES.items():
        if a.only and name not in a.only:
            continue
        print(f"== {name}", flush=True)
        s, proj, extra = fn(claude, a.model)
        s.run.save()
        res = summary(s, proj, extra)
        results[name] = res
        print(json.dumps(res, indent=1), flush=True)
        ls.write_fixture(fixtures / f"e05-{name}.jsonl", s.run, "claude", ver,
                         note=fn.__doc__ or name, transform=scrub)
        out.write_text(json.dumps(results, indent=1))
    ev = ls.REPO_ROOT / "spikes" / "evidence" / "claude" / ver / "e05-workflow.json"
    ev.write_text(json.dumps(ls.sanitize({"claude": ver, "model": a.model, **results}), indent=1) + "\n")
    print(f"evidence: {ev}")


if __name__ == "__main__":
    main()
