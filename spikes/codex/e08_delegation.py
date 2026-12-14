#!/usr/bin/env python3
"""Codex E08 delegation against a local mock model (no provider contacted).

Parent paths, each with a correlated mock task (spikes/lib/mcp_bridge.py):
- host-tool: a host-registered dynamic tool (`thread/start.dynamicTools`,
  experimental API) answered through the `item/tool/call` server request;
- host-tool-stable: the same registration without `experimentalApi`;
- mcp-bridge: a private stdio MCP server given only to this thread through
  `thread/start.config.mcp_servers`, in an untrusted folder.

Child: an independent app-server process runs a long command while the parent
keeps working; the child's turn is interrupted, then its process is closed.

Usage: e08_delegation.py [--only CASE ...]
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
from e01_e04_e06 import Case, TOKEN  # noqa: E402
from mcp_bridge import TOOL, result_text  # noqa: E402
from mock_responses import MockResponses  # noqa: E402

BRIDGE = Path(__file__).resolve().parents[1] / "lib" / "mcp_bridge.py"
RO = {"approvalPolicy": "on-request", "sandbox": "read-only"}
ARGS = {"task": "licode-e08", "correlation_id": "corr-7f3a"}
EXPECT = result_text(ARGS)
HOST_TOOL = {"type": "function", "name": "licode_delegate", "description": TOOL["description"],
             "inputSchema": TOOL["inputSchema"]}

done = lambda m: m.get("method") == "turn/completed"  # noqa: E731
is_req = lambda m: "method" in m and "id" in m  # noqa: E731


def turn(c: Case, text: str, rid: int):
    c.session.send({"id": rid, "method": "turn/start", "params": {
        "threadId": c.tid, "input": [{"type": "text", "text": text}]}})


def output_reached_model(mock: MockResponses, call_id_prefix="call_") -> dict:
    """Find the function_call_output the model received after the tool call."""
    for req in mock.requests[::-1]:
        body = json.loads(req["text"] or "{}")
        for item in body.get("input", []):
            if item.get("type") == "function_call_output":
                out = item.get("output")
                text = out if isinstance(out, str) else json.dumps(out)
                return {"call_id": item.get("call_id"), "has_result": EXPECT in text}
    return {}


def case_host_tool(mock, experimental=True):
    name = "e08-host-tool" if experimental else "e08-host-tool-stable"
    c = Case(name, mock, hooks=False)
    r = c.start({**RO, "dynamicTools": [HOST_TOOL]},
                capabilities={"experimentalApi": True} if experimental else None)
    if r.get("error"):
        c.finish()
        return c, {"start_error": str(r["error"].get("message"))[:300]}
    mock.script = [{"fn": "licode_delegate", "args": ARGS}, {"say": "delegation finished"}]
    calls = []

    def on(m):
        if is_req(m):
            p = m.get("params", {})
            calls.append({"method": m["method"], "tool": p.get("tool"), "callId": p.get("callId"),
                          "arguments": p.get("arguments"), "same_thread": p.get("threadId") == c.tid})
            if m["method"] == "item/tool/call":
                c.session.send({"id": m["id"], "result": {
                    "success": True,
                    "contentItems": [{"type": "inputText", "text": result_text(p.get("arguments") or {})}]}})
            else:
                c.session.send({"id": m["id"], "result": {"decision": "decline"}})
    turn(c, "Delegate the task.", 3)
    end = c.session.wait_for(done, 60, on)
    items = [m["params"]["item"] for m in c.session.seen if m.get("method") == "item/completed"
             and m["params"]["item"].get("type") not in ("userMessage", "agentMessage", "reasoning")]
    out = output_reached_model(mock)
    c.finish()
    tools_seen = mock.requests[-1]["tools"] if mock.requests else []
    return c, {"start_error": None, "tool_offered_to_model": "licode_delegate" in tools_seen,
               "server_requests": calls, "tool_items": [{k: i.get(k) for k in ("type", "status", "tool", "success")}
                                                        for i in items],
               "output_reached_model": out,
               "correlated": bool(calls) and calls[0]["callId"] == out.get("call_id") and out.get("has_result"),
               "turn": (end or {}).get("params", {}).get("turn", {}).get("status")}


def case_mcp_bridge(mock):
    c = Case("e08-mcp-bridge", mock, hooks=False)
    log = ls.SPIKE_DIR / "results" / "e08-codex-bridge-calls.jsonl"
    log.parent.mkdir(parents=True, exist_ok=True)
    log.unlink(missing_ok=True)
    c.start({**RO, "config": {"mcp_servers": {"licode_bridge": {
        "command": "python3", "args": [str(BRIDGE), str(log)]}}}})
    mock.script = [{"fn": "licode_delegate", "namespace": "mcp__licode_bridge", "args": ARGS},
                   {"say": "delegation finished"}]
    reqs = []

    def on(m):
        if is_req(m):
            reqs.append({"method": m["method"], "keys": sorted(m.get("params", {}).keys())})
            if m["method"] == "mcpServer/elicitation/request":
                c.session.send({"id": m["id"], "result": {"action": "accept", "content": {}}})
            else:
                c.session.send({"id": m["id"], "result": {"decision": "accept"}})
    turn(c, "Delegate the task.", 3)
    end = c.session.wait_for(done, 60, on)
    items = [m["params"]["item"] for m in c.session.seen if m.get("method") == "item/completed"
             and m["params"]["item"].get("type") == "mcpToolCall"]
    out = output_reached_model(mock)
    calls = [json.loads(x) for x in log.read_text().splitlines()] if log.exists() else []
    res = c.finish()
    return c, {"server_requests": reqs,
               "mcp_items": [{k: i.get(k) for k in ("server", "tool", "status")} for i in items],
               "bridge_calls": calls, "output_reached_model": out,
               "correlated": bool(calls) and calls[0].get("correlation_id") == ARGS["correlation_id"]
               and bool(out.get("has_result")),
               "trust_written": res["trust_written"],
               "turn": (end or {}).get("params", {}).get("turn", {}).get("status")}


def case_child(mock):
    parent = Case("e08-parent", mock, hooks=False)
    parent.start(RO)
    child = Case("e08-child", mock, hooks=False)
    child.start({"approvalPolicy": "never", "sandbox": "read-only"})
    mock.script = [{"fn": "exec_command", "args": {"cmd": "sleep 30", "yield_time_ms": 60000}},
                   {"say": "parent works while the child runs"}, {"say": "parent still fine"}]
    turn(child, "Long task.", 3)
    started = child.session.wait_for(lambda m: m.get("method") == "item/started"
                                     and m["params"]["item"].get("type") == "commandExecution", 30)
    child_turn = (started or {}).get("params", {}).get("turnId")
    turn(parent, "Meanwhile.", 3)
    p1 = parent.session.wait_for(done, 30)
    t0 = time.monotonic()
    child.session.send({"id": 4, "method": "turn/interrupt",
                        "params": {"threadId": child.tid, "turnId": child_turn}})
    cend = child.session.wait_for(done, 30)
    cancel_s = round(time.monotonic() - t0, 2)
    crun = child.session.close()
    crun.save()
    turn(parent, "After the child.", 4)
    p2 = parent.session.wait_for(done, 30)
    parent.finish()
    st = lambda m: (m or {}).get("params", {}).get("turn", {}).get("status")  # noqa: E731
    return parent, {"child_command_started": bool(started),
                    "parent_turn_while_child_runs": st(p1),
                    "child_turn_after_interrupt": st(cend), "child_cancel_seconds": cancel_s,
                    "child_process_exit": crun.exit_code,
                    "parent_turn_after_child_closed": st(p2)}


CASES = {
    "host-tool": lambda m: case_host_tool(m, True),
    "host-tool-stable": lambda m: case_host_tool(m, False),
    "mcp-bridge": case_mcp_bridge,
    "child": case_child,
}


def main() -> None:
    ap = argparse.ArgumentParser()
    ap.add_argument("--only", nargs="*")
    a = ap.parse_args()
    ver = ls.version("codex")
    mock = MockResponses(TOKEN)
    out = ls.SPIKE_DIR / "results" / f"codex-e08-{ver}.json"
    out.parent.mkdir(parents=True, exist_ok=True)
    results = json.loads(out.read_text()) if out.exists() else {}
    try:
        for name, fn in CASES.items():
            if a.only and name not in a.only:
                continue
            print(f"== {name}", flush=True)
            _, res = fn(mock)
            results[name] = res
            print(json.dumps(res)[:1500], flush=True)
            out.write_text(json.dumps(results, indent=1))
    finally:
        mock.close()
    ev = ls.REPO_ROOT / "spikes" / "evidence" / "codex" / ver / "e08-delegation.json"
    ev.write_text(json.dumps(ls.sanitize({"codex": ver, "model": "local mock", **results}), indent=1) + "\n")
    print(f"evidence: {ev.relative_to(ls.REPO_ROOT)}")


if __name__ == "__main__":
    main()
