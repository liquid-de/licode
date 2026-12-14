#!/usr/bin/env python3
"""Claude E08 delegation. Contacts Anthropic: three short sessions (Haiku).

Parent paths, each with a correlated mock task (spikes/lib/mcp_bridge.py):
- sdk-mcp: an MCP server hosted by Licode itself. It is named in
  `initialize.sdkMcpServers` and an `--mcp-config` entry of type "sdk"; Claude
  relays its JSON-RPC to the host as `mcp_message` control requests;
- stdio-bridge: a private stdio MCP server given only to this session through
  `--mcp-config` with `--strict-mcp-config`.

Child: while the sdk-mcp parent stays open, an independent session streams a
long answer and is interrupted; the parent then takes another turn.

Usage: e08_delegation.py [--only CASE ...] [--model haiku]
"""

from __future__ import annotations

import argparse
import json
import sys
import time
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "lib"))
import licode_spike as ls  # noqa: E402
from e05_workflow import (ctrl_resp, control, fresh, is_perm, is_result, user,  # noqa: E402
                          allow, scrub)
from mcp_bridge import handle, result_text  # noqa: E402

BRIDGE = Path(__file__).resolve().parents[1] / "lib" / "mcp_bridge.py"
ARGS = {"task": "licode-e08", "correlation_id": "corr-7f3a"}
EXPECT = result_text(ARGS)
BASE = ["--setting-sources", "user", "--strict-mcp-config", "--no-session-persistence"]


def prompt(tool: str) -> str:
    return (f"Call the {tool} tool exactly once with task \"licode-e08\" and correlation_id "
            "\"corr-7f3a\". Then reply with exactly the text the tool returned and nothing else.")


def argv(claude, model, mcp_config: dict, extra=()) -> list[str]:
    # --mcp-config is variadic: keep it before the single-value options.
    return [claude, "-p", "--mcp-config", json.dumps(mcp_config), "--input-format", "stream-json",
            "--output-format", "stream-json", "--verbose", "--model", model,
            "--permission-mode", "manual", "--permission-prompts", "host",
            "--permission-prompt-tool", "stdio", *BASE, *extra]


def mcp_reply(req: dict, calls: list) -> dict:
    msg = req["request"].get("message", {})
    resp = handle(msg, calls) or {"jsonrpc": "2.0", "id": 0, "result": {}}
    return {"type": "control_response", "response": {
        "subtype": "success", "request_id": req["request_id"], "response": {"mcp_response": resp}}}


def run_parent_turn(s: ls.Session, tool: str, calls: list) -> dict:
    perms, mcp_methods = [], []

    def on(m):
        if is_perm(m):
            perms.append({"tool": m["request"].get("tool_name"), "tool_use_id": m["request"].get("tool_use_id"),
                          "input": m["request"].get("input")})
            s.send(allow(m))
        elif m.get("type") == "control_request" and m["request"].get("subtype") == "mcp_message":
            mcp_methods.append(m["request"]["message"].get("method"))
            s.send(mcp_reply(m, calls))
    s.send(user(prompt(tool)))
    res = s.wait_for(is_result, 240, on) or {}
    tool_results = [c for m in s.seen if m.get("type") == "user"
                    for c in (m.get("message", {}).get("content") or []) if isinstance(c, dict)
                    and c.get("type") == "tool_result"]
    tr_text = json.dumps(tool_results)
    return {"permission_requests": perms, "mcp_message_methods": mcp_methods,
            "tool_result_has_answer": EXPECT in tr_text,
            "tool_use_id_matches": bool(perms) and perms[0]["tool_use_id"] in
            [t.get("tool_use_id") for t in tool_results],
            "final_text_has_answer": EXPECT in (res.get("result") or ""),
            "result": {k: res.get(k) for k in ("subtype", "is_error", "num_turns")}}


def start(name, a, proj, init_extra=None) -> tuple[ls.Session, dict]:
    s = ls.Session(f"e08-{name}", a, proj)
    s.send(control("initialize", "init-1", **(init_extra or {})))
    r = s.wait_for(ctrl_resp("init-1"), 60) or {}
    return s, r


def case_sdk_mcp_and_child(claude, model):
    proj = fresh("e08-sdk")
    calls: list = []
    a = argv(claude, model, {"mcpServers": {"licode": {"type": "sdk", "name": "licode"}}})
    s, init = start("sdk-mcp", a, proj, {"sdkMcpServers": ["licode"]})
    inited = next((m for m in s.seen if m.get("subtype") == "init"), None)
    parent = run_parent_turn(s, "mcp__licode__licode_delegate", calls)
    init_msg = next((m for m in s.seen if m.get("subtype") == "init"), inited) or {}
    parent["init_mcp_servers"] = init_msg.get("mcp_servers")
    parent["host_saw_call"] = calls

    # Independent child: stream a long answer, then interrupt it.
    cproj = fresh("e08-child")
    ca = [claude, "-p", "--input-format", "stream-json", "--output-format", "stream-json", "--verbose",
          "--model", model, "--permission-mode", "manual", "--permission-prompts", "host",
          "--permission-prompt-tool", "stdio", "--include-partial-messages", *BASE]
    c, _ = start("child", ca, cproj)
    c.send(user("Write a 600-word essay about tides. Use no tools."))
    first = c.wait_for(lambda m: m.get("type") == "stream_event", 120)
    t0 = time.monotonic()
    c.send(control("interrupt", "int-1"))
    cres = c.wait_for(is_result, 60) or {}
    child = {"streamed_before_cancel": bool(first), "cancel_seconds": round(time.monotonic() - t0, 2),
             "result": {k: cres.get(k) for k in ("subtype", "is_error", "stop_reason", "terminal_reason")}}
    crun = c.close()
    crun.save()
    child["process_exit"] = crun.exit_code
    ls.write_fixture(ls.REPO_ROOT / "protocol" / "claude" / ls.version("claude") / "e08-child-cancel.jsonl",
                     crun, "claude", ls.version("claude"), note="E08 child interrupted while streaming",
                     transform=scrub)

    # The parent continues after the child is gone.
    s.send(user("Reply with the single word OK."))
    after = s.wait_for(is_result, 120) or {}
    parent["turn_after_child"] = {k: after.get(k) for k in ("subtype", "is_error")}
    run = s.close()
    run.save()
    ls.write_fixture(ls.REPO_ROOT / "protocol" / "claude" / ls.version("claude") / "e08-sdk-mcp.jsonl",
                     run, "claude", ls.version("claude"), note="E08 host-served SDK MCP tool", transform=scrub)
    return {"sdk-mcp": parent, "child": child}


def case_stdio_bridge(claude, model):
    proj = fresh("e08-stdio")
    log = ls.SPIKE_DIR / "results" / "e08-claude-bridge-calls.jsonl"
    log.parent.mkdir(parents=True, exist_ok=True)
    log.unlink(missing_ok=True)
    cfg = {"mcpServers": {"licode_bridge": {"type": "stdio", "command": "python3",
                                            "args": [str(BRIDGE), str(log)]}}}
    s, _ = start("stdio-bridge", argv(claude, model, cfg), proj)
    r = run_parent_turn(s, "mcp__licode_bridge__licode_delegate", [])
    r["bridge_calls"] = [json.loads(x) for x in log.read_text().splitlines()] if log.exists() else []
    run = s.close()
    run.save()
    return {"stdio-bridge": r}


def main() -> None:
    ap = argparse.ArgumentParser()
    ap.add_argument("--only", nargs="*")
    ap.add_argument("--model", default="haiku")
    a = ap.parse_args()
    claude = ls.resolve("claude")
    ver = ls.version("claude")
    out = ls.SPIKE_DIR / "results" / f"claude-e08-{ver}.json"
    out.parent.mkdir(parents=True, exist_ok=True)
    results = json.loads(out.read_text()) if out.exists() else {}
    for name, fn in (("sdk-mcp", case_sdk_mcp_and_child), ("stdio-bridge", case_stdio_bridge)):
        if a.only and name not in a.only:
            continue
        print(f"== {name}", flush=True)
        res = fn(claude, a.model)
        results.update(res)
        print(json.dumps(res)[:2000], flush=True)
        out.write_text(json.dumps(results, indent=1))
    ev = ls.REPO_ROOT / "spikes" / "evidence" / "claude" / ver / "e08-delegation.json"
    ev.write_text(json.dumps(ls.sanitize({"claude": ver, "model": a.model, **results}), indent=1) + "\n")
    print(f"evidence: {ev.relative_to(ls.REPO_ROOT)}")


if __name__ == "__main__":
    main()
