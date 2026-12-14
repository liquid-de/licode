#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
# SPDX-FileCopyrightText: 2026 Licode contributors
"""Writes the synthetic Claude fixtures in this folder.

They reuse message shapes from the recorded fixtures in
protocol/claude/2.1.346/ to cover outcomes that Phase 0 did not record in a
headless run. Every file says "synthetic" in its header. Secrets in them are
fake values made for redaction tests.

Usage: python3 tests/fixtures/make_synthetic.py
"""

import json
from pathlib import Path

HERE = Path(__file__).resolve().parent
REPO = HERE.parents[1]
SESSION = "00000000-0000-4000-8000-000000000001"


def init(mode="default"):
    return {"type": "system", "subtype": "init", "session_id": SESSION, "model": "claude-haiku-5-5",
            "permissionMode": mode, "claude_code_version": "2.1.346", "cwd": "$PROJECT", "tools": ["Read", "Edit", "Bash"]}


def result(**kw):
    base = {"type": "result", "subtype": "success", "is_error": False, "num_turns": 1, "duration_ms": 10,
            "session_id": SESSION, "permission_denials": [], "terminal_reason": "completed", "stop_reason": "end_turn",
            "total_cost_usd": 0.001, "usage": {"input_tokens": 3, "output_tokens": 4}, "api_error_status": None}
    base.update(kw)
    return base


def assistant_text(text):
    return {"type": "assistant", "message": {"id": "msg_synthetic", "role": "assistant",
                                             "content": [{"type": "text", "text": text}]}, "session_id": SESSION}


def handshake():
    return [("in", {"type": "control_request", "request_id": "init-1", "request": {"subtype": "initialize"}}),
            ("out", {"type": "control_response", "response": {"subtype": "success", "request_id": "init-1", "response": {}}}),
            ("in", {"type": "user", "message": {"role": "user", "content": "prompt"}})]


def write(name, note, records, exit_code):
    with open(HERE / f"{name}.jsonl", "w") as f:
        f.write(json.dumps({"fixture": name, "runtime": "claude", "version": "2.1.346", "synthetic": True,
                            "note": note}) + "\n")
        for seq, (d, m) in enumerate(records, 1):
            f.write(json.dumps({"seq": seq, "dir": d, "msg": m}) + "\n")
        f.write(json.dumps({"exit": exit_code}) + "\n")


# Auth failure: shape of the recorded unauthenticated --bare launch (E04).
write("synthetic-auth-failure", "result with api_error no_credential, as recorded for --bare", handshake() + [
    ("out", init()),
    ("out", assistant_text("Not logged in · Please run /login")),
    ("out", result(is_error=True, result="Not logged in · Please run /login", api_error="no_credential")),
], 1)

# An error result with no specific cause.
write("synthetic-runtime-error", "is_error result without a known cause", handshake() + [
    ("out", init()),
    ("out", result(subtype="error_max_turns", is_error=True, result=None, errors=["Reached the maximum number of turns"],
                   terminal_reason="max_turns")),
], 1)

# Claude reports a different mode than requested (manual -> bypassPermissions).
write("synthetic-mode-mismatch", "system/init reports a mode Licode did not request", handshake() + [
    ("out", init("bypassPermissions")),
    ("in", {"type": "control_request", "request_id": "x", "request": {"subtype": "interrupt"}}),
], 1)

# Secrets in tool input, tool output, the result and the denial list.
bash_input = {"command": "curl -H 'Authorization: Bearer synthAbcdef0123456789' https://example.invalid",
              "description": "fetch"}
write("synthetic-secrets", "fake secrets in every place Licode prints", handshake() + [
    ("out", init()),
    ("out", {"type": "assistant", "message": {"id": "msg_s", "role": "assistant", "content": [
        {"type": "thinking", "thinking": "PRIVATE-REASONING-CANARY"},
        {"type": "tool_use", "id": "toolu_s1", "name": "Read", "input": {"file_path": ".env"}}]}, "session_id": SESSION}),
    ("out", {"type": "user", "message": {"role": "user", "content": [
        {"type": "tool_result", "tool_use_id": "toolu_s1",
         "content": "ANTHROPIC_API_KEY=sk-ant-api03-SYNTHETICSECRET000000000000\npassword=hunter2synthetic\n"}]}}),
    ("out", {"type": "assistant", "message": {"id": "msg_s2", "role": "assistant", "content": [
        {"type": "tool_use", "id": "toolu_s2", "name": "Bash", "input": bash_input}]}, "session_id": SESSION}),
    ("out", {"type": "control_request", "request_id": "perm-1", "request": {
        "subtype": "can_use_tool", "tool_name": "Bash", "tool_use_id": "toolu_s2", "input": bash_input}}),
    ("in", {"type": "control_response"}),
    ("out", result(result="Done. The key was sk-ant-api03-SYNTHETICSECRET000000000000 and token=ghp_SYNTHETICabcdefghijklmnop1234",
                   permission_denials=[{"tool_name": "Bash", "tool_use_id": "toolu_s2", "tool_input": bash_input}])),
], 0)

# Claude reports its own denial (recorded with --permission-prompts none),
# replayed behind the initialize handshake Licode now requires.
recorded = REPO / "protocol/claude/2.1.346/e05-unattended-manual.jsonl"
body = []
for line in recorded.read_text().splitlines()[1:]:
    rec = json.loads(line)
    if rec.get("dir") == "out":
        body.append(("out", rec["msg"]))
write("synthetic-claude-denial", "e05-unattended-manual output behind the initialize handshake", handshake() + body, 0)

# Claude rejects initialize.
write("synthetic-init-error", "initialize answered with an error", [
    ("in", {"type": "control_request", "request_id": "init-1", "request": {"subtype": "initialize"}}),
    ("out", {"type": "control_response", "response": {"subtype": "error", "request_id": "init-1",
                                                      "error": "initialize failed (synthetic)"}}),
    ("in", {"type": "user"}),
], 1)

# A result before the initialize response and before any prompt.
write("synthetic-result-before-prompt", "a result before the handshake completes", [
    ("in", {"type": "control_request", "request_id": "init-1", "request": {"subtype": "initialize"}}),
    ("out", init()),
    ("out", result(result="unexpected")),
], 0)

# Output before the initialize response that must not release the prompt;
# the response never comes.
write("synthetic-noise-no-init", "output but no initialize response", [
    ("in", {"type": "control_request", "request_id": "init-1", "request": {"subtype": "initialize"}}),
    ("out", init()),
    ("out", {"type": "control_response", "response": {"subtype": "error", "request_id": "other-id",
                                                      "error": "unrelated"}}),
], 0)

# A result without the fields every recorded result has.
write("synthetic-malformed-result", "a result with no subtype, is_error or permission_denials", handshake() + [
    ("out", init()),
    ("out", {"type": "result", "result": "looks fine"}),
], 0)
