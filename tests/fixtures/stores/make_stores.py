#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
# SPDX-FileCopyrightText: 2026 Licode contributors
"""Writes the synthetic Claude Code and Codex stores in tests/fixtures/stores/.

Everything here is made up: no real user's sessions, projects or skills.
The files copy the shapes Claude Code 2.1 and Codex 0.178 write
(~/.claude/projects/<key>/<uuid>.jsonl, ~/.codex/sessions/YYYY/MM/DD/
rollout-*.jsonl, ~/.codex/session_index.jsonl, */skills/<name>/SKILL.md),
including the record types Licode must never read out: Claude's
api-request lines with credential and account fields, thinking blocks and
sidechains; Codex reasoning items and injected context.
"""
import json, os, pathlib

HERE = pathlib.Path(__file__).resolve().parent
SECRET = "sk-ant-api03-SYNTHETICSTORESECRET0000"
OPENAI_SECRET = "sk-proj-SYNTHETICCODEXSECRET000000000"
PROJECT = "/synthetic/projects/alpha"
CLAUDE_ID = "11111111-2222-4333-8444-555555555555"
CLAUDE_ID2 = "66666666-7777-4888-9999-000000000000"
CODEX_ID = "01a2b3c4-0000-7000-8000-00000000c0de"

def write(path, lines):
    p = HERE / path
    p.parent.mkdir(parents=True, exist_ok=True)
    with open(p, "w") as f:
        for l in lines:
            f.write((json.dumps(l) if not isinstance(l, str) else l) + "\n")

def claude_user(text, ts, **extra):
    d = {"type": "user", "sessionId": CLAUDE_ID, "cwd": PROJECT, "timestamp": ts, "version": "2.1.346",
         "gitBranch": "main", "isSidechain": False, "message": {"role": "user", "content": text}}
    d.update(extra)
    return d

def claude_assistant(blocks, ts, **extra):
    d = {"type": "assistant", "sessionId": CLAUDE_ID, "cwd": PROJECT, "timestamp": ts, "version": "2.1.346",
         "isSidechain": False, "message": {"role": "assistant", "model": "claude-synthetic-5", "content": blocks}}
    d.update(extra)
    return d

key = "-synthetic-projects-alpha"
write(f"claude/projects/{key}/{CLAUDE_ID}.jsonl", [
    {"type": "api-request-route", "credential": {"kind": "oauth", "token": SECRET}, "timestamp": "2026-11-01T10:00:00.000Z"},
    {"type": "api-request", "account": {"email": "synthetic.person@example.invalid", "organization": "Synthetic Org"}},
    claude_user("<command-name>/init</command-name>", "2026-11-01T10:00:01.000Z"),
    claude_user(f"Fix the login bug. My key is {SECRET}", "2026-11-01T10:00:02.000Z"),
    claude_assistant([{"type": "thinking", "thinking": "PRIVATE-REASONING-MARKER"},
                      {"type": "text", "text": "Looking at the login code."},
                      {"type": "tool_use", "id": "toolu_1", "name": "Read",
                       "input": {"file_path": PROJECT + "/login.py", "api_key": "LABELLEDSECRET123"}}],
                     "2026-11-01T10:00:03.000Z"),
    claude_user([{"type": "tool_result", "tool_use_id": "toolu_1", "content": "TOOL-RESULT-MARKER"}], "2026-11-01T10:00:04.000Z"),
    claude_assistant([{"type": "text", "text": "Fixed: the session cookie was not \u001b[31mrenewed\u001b[0m."}],
                     "2026-11-01T10:00:05.000Z"),
    claude_user("Sidechain prompt SIDECHAIN-MARKER", "2026-11-01T10:00:06.000Z", isSidechain=True),
    {"type": "custom-title", "customTitle": "Login bug", "sessionId": CLAUDE_ID},
    "this line is not JSON",
    {"type": "file-history-snapshot", "snapshot": {"FILE-HISTORY-MARKER": True}},
])
write(f"claude/projects/{key}/{CLAUDE_ID2}.jsonl", [
    {"type": "user", "sessionId": CLAUDE_ID2, "cwd": "/synthetic/projects/beta", "timestamp": "2026-10-01T09:00:00.000Z",
     "version": "2.1.300", "message": {"role": "user", "content": "Add a README"}},
    {"type": "assistant", "sessionId": CLAUDE_ID2, "cwd": "/synthetic/projects/beta", "timestamp": "2026-10-01T09:00:05.000Z",
     "message": {"role": "assistant", "model": "claude-synthetic-4", "content": [{"type": "text", "text": "Done."}]}},
])
# A file whose name is not a session id: ignored.
write(f"claude/projects/{key}/not a session.jsonl", [claude_user("IGNORED-MARKER", "2026-11-02T00:00:00.000Z")])

write("codex/sessions/2026/11/03/rollout-2026-11-03T08-00-00-" + CODEX_ID + ".jsonl", [
    {"timestamp": "2026-11-03T08:00:00.000Z", "type": "session_meta",
     "payload": {"id": CODEX_ID, "cwd": PROJECT, "cli_version": "0.178.0", "timestamp": "2026-11-03T08:00:00.000Z",
                 "model_provider": "openai", "originator": "codex_cli_rs"}},
    {"timestamp": "2026-11-03T08:00:00.100Z", "type": "turn_context", "payload": {"model": "gpt-synthetic-6", "cwd": PROJECT}},
    {"timestamp": "2026-11-03T08:00:00.200Z", "type": "response_item",
     "payload": {"type": "message", "role": "developer", "content": [{"type": "input_text", "text": "DEVELOPER-MARKER"}]}},
    {"timestamp": "2026-11-03T08:00:00.300Z", "type": "response_item",
     "payload": {"type": "message", "role": "user",
                 "content": [{"type": "input_text", "text": "<environment_context>ENVCTX-MARKER</environment_context>"}]}},
    {"timestamp": "2026-11-03T08:00:01.000Z", "type": "response_item",
     "payload": {"type": "message", "role": "user",
                 "content": [{"type": "input_text", "text": f"Rename the config loader. Token {OPENAI_SECRET}"}]}},
    {"timestamp": "2026-11-03T08:00:02.000Z", "type": "response_item",
     "payload": {"type": "reasoning", "summary": [{"type": "summary_text", "text": "PRIVATE-REASONING-MARKER"}],
                 "encrypted_content": "ENCRYPTED-MARKER"}},
    {"timestamp": "2026-11-03T08:00:03.000Z", "type": "response_item",
     "payload": {"type": "function_call", "name": "shell", "call_id": "call_1",
                 "arguments": json.dumps({"command": ["rg", "load_config"], "password": "LABELLEDSECRET456"})}},
    {"timestamp": "2026-11-03T08:00:04.000Z", "type": "response_item",
     "payload": {"type": "function_call_output", "call_id": "call_1", "output": "FUNCTION-OUTPUT-MARKER"}},
    {"timestamp": "2026-11-03T08:00:05.000Z", "type": "event_msg",
     "payload": {"type": "token_count", "info": {"EVENT-MARKER": 1}}},
    {"timestamp": "2026-11-03T08:00:06.000Z", "type": "response_item",
     "payload": {"type": "message", "role": "assistant",
                 "content": [{"type": "output_text", "text": "Renamed load_config to read_config."}]}},
])
write("codex/session_index.jsonl", [
    {"id": CODEX_ID, "thread_name": "Config loader rename", "updated_at": "2026-11-03T08:00:06Z"},
    {"id": "../../etc/passwd", "thread_name": "BAD-ID-MARKER"},
])
# Not a rollout (no session_meta first): ignored.
write("codex/sessions/2026/11/04/rollout-2026-11-04T00-00-00-bad.jsonl", [{"type": "response_item", "payload": {}}])

for base, name, desc in [("claude/skills", "release-notes", "Write release notes from merged PRs"),
                         ("codex/skills", "lint-fix", "Fix lint errors"),
                         ("agents/skills", "db-migrate", f"Run migrations. password={SECRET}")]:
    p = HERE / base / name / "SKILL.md"
    p.parent.mkdir(parents=True, exist_ok=True)
    p.write_text(f"---\nname: {name}\ndescription: {desc}\n---\n\nBody of {name}.\n")
print("written to", HERE)
