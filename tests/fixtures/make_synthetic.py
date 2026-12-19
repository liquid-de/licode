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

# ---------------------------------------------------------------------------
# Interactive sessions (0.1b). Shapes from e05-manual-allow (approval with
# permission_suggestions, follow-up turn, set_model, set_permission_mode) and
# e05-interrupt-stream (stream_event text deltas); the models list has the
# shape of a live 2.1.346 initialize response (value, displayName,
# description), cut to three entries.

MODELS = [
    {"value": "default", "displayName": "Default (recommended)", "description": "Opus 5.5 · For complex work"},
    {"value": "haiku", "displayName": "Haiku 5.5", "description": "Fastest for quick answers"},
    {"value": "sonnet", "displayName": "Sonnet 5.5", "description": "Most efficient for simpler tasks"},
]


def init_response(mode="default", models=None, commands=None):
    return {"type": "control_response", "response": {"subtype": "success", "request_id": "init-1", "response": {
        "models": MODELS if models is None else models, "current_permission_mode": mode,
        "claude_code_version": "2.1.346", "account": "[ACCOUNT]",
        **({"commands": commands} if commands is not None else {})}}}


def delta(text):
    return {"type": "stream_event", "event": {"type": "content_block_delta", "index": 0,
                                              "delta": {"type": "text_delta", "text": text}}, "session_id": SESSION}


def tool_use(tid, name, inp):
    return {"type": "assistant", "message": {"id": "msg_t_" + tid, "role": "assistant", "content": [
        {"type": "tool_use", "id": tid, "name": name, "input": inp}]}, "session_id": SESSION}


def tool_result(tid, content, is_error=False):
    return {"type": "user", "message": {"role": "user", "content": [
        {"type": "tool_result", "tool_use_id": tid, "content": content, "is_error": is_error}]}}


def can_use_tool(rid, tid, name, inp, suggestions=None, **extra):
    req = {"subtype": "can_use_tool", "tool_name": name, "display_name": name, "input": inp,
           "description": extra.pop("description", name), "tool_use_id": tid}
    if suggestions is not None:
        req["permission_suggestions"] = suggestions
    req.update(extra)
    return {"type": "control_request", "request_id": rid, "request": req}


USER = ("in", {"type": "user"})
edit_input = {"file_path": "$PROJECT/hello.txt", "old_string": "hello", "new_string": "hi", "replace_all": False}
SUGGESTIONS = [{"type": "setMode", "mode": "acceptEdits", "destination": "session"},
               {"type": "addRules", "rules": [{"toolName": "Edit", "ruleContent": "hello.txt"}], "behavior": "allow",
                "destination": "localSettings"}]

write("synthetic-interactive", "two turns: streamed wide text, an Edit approval, then set_model and set_permission_mode", [
    ("in", {"type": "control_request", "request_id": "init-1", "request": {"subtype": "initialize"}}),
    ("out", init_response(commands=[{"name": "review", "description": "Review changes", "argumentHint": "[path]"}])),
    USER,
    ("out", init()),
    ("out", delta("Hello 世界, ")),
    ("out", delta("wide text works.\nSecond line")),
    ("out", delta(" ends here.")),
    ("out", assistant_text("Hello 世界, wide text works.\nSecond line ends here.")),
    ("out", tool_use("toolu_e1", "Edit", edit_input)),
    ("out", can_use_tool("perm-1", "toolu_e1", "Edit", edit_input, SUGGESTIONS, description="hello.txt")),
    ("in", {"type": "control_response"}),
    ("out", tool_result("toolu_e1", "The file hello.txt has been updated successfully.")),
    ("out", assistant_text("Done editing.")),
    ("out", result(result="Done editing.")),
    USER,
    ("out", init()),
    ("out", assistant_text("Second turn answer.")),
    ("out", result(result="Second turn answer.")),
    ("in", {"type": "control_request", "request": {"subtype": "set_model"}}),
    ("out", {"type": "control_response", "response": {"subtype": "success", "request_id": "model-1",
                                                      "response": {"model": "claude-sonnet-5-5"}}}),
    ("in", {"type": "control_request", "request": {"subtype": "set_permission_mode"}}),
    ("out", {"type": "system", "subtype": "status", "status": None, "permissionMode": "acceptEdits", "session_id": SESSION}),
    ("out", {"type": "control_response", "response": {"subtype": "success", "request_id": "mode-1",
                                                      "response": {"mode": "acceptEdits"}}}),
], 0)

# Auto mode can change only after the active turn completes.
write("synthetic-auto-between-turns", "switch to Auto after a turn", handshake() + [
    ("out", init()),
    ("out", tool_use("toolu_auto", "Edit", edit_input)),
    ("out", can_use_tool("perm-auto", "toolu_auto", "Edit", edit_input, SUGGESTIONS)),
    ("in", {"type": "control_response"}),
    ("out", tool_result("toolu_auto", "Done.")),
    ("out", result(result="Done.")),
    ("in", {"type": "control_request", "request": {"subtype": "set_permission_mode", "mode": "auto"}}),
    ("out", {"type": "system", "subtype": "status", "status": None, "permissionMode": "auto", "session_id": SESSION}),
    ("out", {"type": "control_response", "response": {"subtype": "success", "request_id": "mode-1", "response": {"mode": "auto"}}}),
], 0)

# An approval whose "allow, then Accept edits" choice switches the mode when
# the turn ends; then the second turn runs in Accept edits.
write("synthetic-approval-switch", "allow with the setMode suggestion: set_permission_mode follows the result", [
    ("in", {"type": "control_request", "request_id": "init-1", "request": {"subtype": "initialize"}}),
    ("out", init_response()),
    USER,
    ("out", init()),
    ("out", tool_use("toolu_e2", "Edit", edit_input)),
    ("out", can_use_tool("perm-2", "toolu_e2", "Edit", edit_input, SUGGESTIONS)),
    ("in", {"type": "control_response"}),
    ("out", tool_result("toolu_e2", "updated")),
    ("out", result(result="ok")),
    ("in", {"type": "control_request", "request": {"subtype": "set_permission_mode"}}),
    ("out", {"type": "control_response", "response": {"subtype": "success", "request_id": "mode-1",
                                                      "response": {"mode": "acceptEdits"}}}),
    USER,
    ("out", init("acceptEdits")),
    ("out", assistant_text("Now in accept edits.")),
    ("out", result(result="Now in accept edits.")),
], 0)

# Claude switches mode on its own mid-session: Licode must stop it.
write("synthetic-interactive-mode-drift", "a status message reports bypassPermissions during a turn", [
    ("in", {"type": "control_request", "request_id": "init-1", "request": {"subtype": "initialize"}}),
    ("out", init_response()),
    USER,
    ("out", init()),
    ("out", {"type": "system", "subtype": "status", "status": None, "permissionMode": "bypassPermissions",
             "session_id": SESSION}),
    ("in", {"type": "control_request", "request": {"subtype": "interrupt"}}),
], 1)

# A malformed result in an interactive turn.
write("synthetic-interactive-malformed", "the first turn ends with a result missing required fields", [
    ("in", {"type": "control_request", "request_id": "init-1", "request": {"subtype": "initialize"}}),
    ("out", init_response()),
    USER,
    ("out", init()),
    ("out", {"type": "result", "result": "looks fine"}),
], 0)

# A plan delivered through ExitPlanMode, approved with "continue in Accept
# edits"; Claude reports Manual (default) on its own, then Licode switches.
plan_input = {"plan": "# Plan\n1. Change hello to hi in hello.txt\n2. Check the file"}
write("synthetic-plan-approve", "plan mode: ExitPlanMode approved, Claude leaves plan mode, Licode sets acceptEdits", [
    ("in", {"type": "control_request", "request_id": "init-1", "request": {"subtype": "initialize"}}),
    ("out", init_response("plan")),
    USER,
    ("out", init("plan")),
    ("out", tool_use("toolu_p1", "ExitPlanMode", plan_input)),
    ("out", can_use_tool("perm-p", "toolu_p1", "ExitPlanMode", plan_input, None, requires_user_interaction=True)),
    ("in", {"type": "control_response"}),
    ("out", {"type": "system", "subtype": "status", "status": None, "permissionMode": "default", "session_id": SESSION}),
    ("out", tool_result("toolu_p1", "User has approved your plan.")),
    ("out", result(result="Plan approved.")),
    ("in", {"type": "control_request", "request": {"subtype": "set_permission_mode"}}),
    ("out", {"type": "control_response", "response": {"subtype": "success", "request_id": "mode-1",
                                                      "response": {"mode": "acceptEdits"}}}),
], 0)

# A long streamed answer: the turn stays open until Licode interrupts it.
long_text = [delta("Streaming line %d of a long answer.\n" % i) for i in range(1, 4)]
write("synthetic-interactive-interrupt", "streaming, then interrupt: cancel response and an aborted result", [
    ("in", {"type": "control_request", "request_id": "init-1", "request": {"subtype": "initialize"}}),
    ("out", init_response()),
    USER,
    ("out", init()),
] + [("out", d) for d in long_text] + [
    ("out", tool_use("toolu_b1", "Bash", {"command": "make test", "description": "run tests"})),
    ("out", can_use_tool("perm-b", "toolu_b1", "Bash", {"command": "make test"}, decision_reason="This command requires approval")),
    ("in", {"type": "control_request", "request": {"subtype": "interrupt"}}),
    ("out", {"type": "control_cancel_request", "request_id": "perm-b"}),
    ("out", {"type": "control_response", "response": {"subtype": "success", "request_id": "int-1",
                                                      "response": {"still_queued": []}}}),
    ("out", result(subtype="error_during_execution", is_error=True, terminal_reason="aborted_streaming",
                   stop_reason=None)),
    USER,
    ("out", init()),
    ("out", assistant_text("After the interrupt.")),
    ("out", result(result="After the interrupt.")),
], 0)

# Per-model reasoning effort capabilities (from live 2.1.346 initialize) and
# mid-session effort changes via apply_flag_settings.
EFFORT_MODELS = [
    {"value": "haiku", "resolvedModel": "claude-haiku-5-5", "displayName": "Haiku 5.5",
     "description": "Fastest", "supportsEffort": True,
     "supportedEffortLevels": ["low", "medium", "high", "xhigh", "max"]},
    {"value": "claude-sonnet-4-6", "resolvedModel": "claude-sonnet-4-6", "displayName": "Sonnet 4.6",
     "description": "Four levels", "supportsEffort": True,
     "supportedEffortLevels": ["low", "medium", "high", "max"]},
    {"value": "claude-haiku-4-5-20251001", "resolvedModel": "claude-haiku-4-5-20251001",
     "displayName": "Haiku 4.5", "description": "No effort support"},
]
write("synthetic-effort", "per-model effort capabilities and apply_flag_settings changes", [
    ("in", {"type": "control_request", "request_id": "init-1", "request": {"subtype": "initialize"}}),
    ("out", init_response(models=EFFORT_MODELS)),
    ("in", {"type": "control_request", "request": {"subtype": "apply_flag_settings"}}),
    ("out", {"type": "control_response", "response": {"subtype": "success", "request_id": "eff-1"}}),
    ("in", {"type": "control_request", "request": {"subtype": "apply_flag_settings"}}),
    ("out", {"type": "control_response", "response": {"subtype": "success", "request_id": "eff-2"}}),
    ("in", {"type": "control_request", "request": {"subtype": "set_model"}}),
    ("out", {"type": "control_response", "response": {"subtype": "success", "request_id": "m-1",
                                                      "response": {"model": "claude-sonnet-4-6"}}}),
    ("in", {"type": "control_request", "request": {"subtype": "set_model"}}),
    ("out", {"type": "control_response", "response": {"subtype": "success", "request_id": "m-2",
                                                      "response": {"model": "claude-haiku-4-5-20251001"}}}),
], 0)

# A prompt with a pasted picture and text file: the user line carries content
# blocks (the test reads them from the fake's stdin log).
write("synthetic-attachments", "one turn whose prompt has image and text attachments", handshake() + [
    ("out", init()),
    ("out", assistant_text("I see a picture and a file.")),
    ("out", result(result="I see a picture and a file.")),
], 0)
