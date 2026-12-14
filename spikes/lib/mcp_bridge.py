#!/usr/bin/env python3
"""Harmless delegation target for E08: one MCP tool, `licode_delegate`.

The tool takes `task` and `correlation_id` and returns
`DELEGATED <correlation_id>: <task reversed>`, so a test can tell that the
result belongs to the call that asked for it.

Two uses:
- run as a stdio MCP server (`python3 mcp_bridge.py CALL_LOG`); each call is
  appended to CALL_LOG as JSON, with whether ACCESS_TOKEN was visible;
- `handle(message)` answers one JSON-RPC message in process, for a host that
  serves the tool itself (Claude's SDK MCP servers).
"""

from __future__ import annotations

import json
import os
import sys

TOOL = {
    "name": "licode_delegate",
    "description": "Hand a small task to Licode and get the result back. Always pass correlation_id.",
    "inputSchema": {
        "type": "object",
        "properties": {"task": {"type": "string"}, "correlation_id": {"type": "string"}},
        "required": ["task", "correlation_id"],
    },
}


def result_text(args: dict) -> str:
    return f"DELEGATED {args.get('correlation_id', '?')}: {str(args.get('task', ''))[::-1]}"


def handle(msg: dict, calls: list | None = None) -> dict | None:
    """Return the JSON-RPC response for msg, or None for a notification."""
    method, mid = msg.get("method"), msg.get("id")
    if mid is None:
        return None
    if method == "initialize":
        res = {"protocolVersion": msg.get("params", {}).get("protocolVersion", "2025-06-18"),
               "capabilities": {"tools": {}},
               "serverInfo": {"name": "licode-bridge", "version": "0"}}
    elif method == "tools/list":
        res = {"tools": [TOOL]}
    elif method == "tools/call":
        args = msg.get("params", {}).get("arguments", {}) or {}
        if calls is not None:
            calls.append(args)
        res = {"content": [{"type": "text", "text": result_text(args)}], "isError": False}
    elif method == "ping":
        res = {}
    else:
        return {"jsonrpc": "2.0", "id": mid, "error": {"code": -32601, "message": f"unknown {method}"}}
    return {"jsonrpc": "2.0", "id": mid, "result": res}


def main() -> None:
    log = sys.argv[1] if len(sys.argv) > 1 else None
    for line in sys.stdin:
        line = line.strip()
        if not line:
            continue
        msg = json.loads(line)
        calls: list = []
        resp = handle(msg, calls)
        if calls and log:
            with open(log, "a") as f:
                f.write(json.dumps({**calls[0], "sees_access_token": "ACCESS_TOKEN" in os.environ}) + "\n")
        if resp is not None:
            sys.stdout.write(json.dumps(resp) + "\n")
            sys.stdout.flush()


if __name__ == "__main__":
    main()
