# `licode app-server` protocol (version 1)

`licode app-server` lets graphical clients (`licode-desktop`) run Licode
sessions. It is JSON-RPC 2.0, one JSON object per line on stdin (requests)
and stdout (responses and notifications); diagnostics go to stderr. A line
may be at most 16 MiB, a prompt at most 1 MiB. The server has no network
listener: only its parent process can talk to it.

The server runs on `licode-core` and applies exactly the checks `licode -p`
and the terminal apply: profile folders (exit `7`), Licode's settings (`1`),
the Bypass opt-in (`3`), runtime discovery, version and sign-in (`5`), mode
support (`6`), the restricted launch and project trust. The source of truth
is [`licode-cli/appserver.cpp`](../licode-cli/appserver.cpp); its tests are
[`tests/test_app_server.cpp`](../tests/test_app_server.cpp).

## Lifetime

The server exits, stopping every runtime it started (at most 3 seconds), when
stdin closes, on `shutdown`, on SIGTERM, SIGINT or SIGHUP, when writing to
stdout fails (exit `1`), or when its parent dies (`PR_SET_PDEATHSIG`). Each
runtime also gets `PR_SET_PDEATHSIG`, so a killed server takes its runtimes
with it.

## Errors

| Code | Meaning | `data` |
|---|---|---|
| -32700 | Parse error | |
| -32600 | Invalid request | |
| -32601 | Method not found | |
| -32602 | Invalid params (unknown session option, an approval option that was not offered, …) | |
| -32000 | Refused: a Licode check failed | `{exit_code, kind, message}`, the same exit code `licode -p` gives |
| -32001 | Launch refused | `{exit_code, kind, message}`, plus `sources` and `trust` for `trust_required` |
| -32002 | Not initialized | |
| -32003 | Wrong state | `{kind, message}`: `not_idle`, `session_ended`, `no_turn`, `approval_closed`, `turn_active`, … |
| -32004 | Unknown session | |

## Requests

Every request except `initialize` needs an initialized connection.

| Method | Params | Result |
|---|---|---|
| `initialize` | `protocol_version: 1`, `client`, `developer_mode?` | `protocol_version`, `event_schema`, `server {name, version}`, `runtimes`, `tested_versions`, `permission_modes`, `efforts`, `developer_mode` |
| `shutdown` | | `{}`; the server then exits |
| `config/read` | | Licode's settings and any problems reading them |
| `config/write` | `allow_bypass_permissions?`, `diff_max_file_bytes?`, `diff_max_total_bytes?` (1024 to 2^40), `claude_path?` and `codex_path?` (absolute, or `""` to clear), `appearance?` (`system`, `light` or `dark`), `share_system_prompt?` (boolean), `shared_system_prompt?`, `claude_system_prompt?`, `codex_system_prompt?` (strings, up to 32768 characters) | the new settings; files are written `0600` in a `0700` folder |
| `runtime/check` | `runtime?` (`claude`, default, or `codex`), `claude_path?`, `codex_path?` | `runtime`, `found`, `path`, `source`, `override_error`, `version`, `version_error`, `version_status` (verified, unverified or refused), `tested`, `tested_versions`, `auth {logged_in, auth_method, api_provider, error}`; for Codex also `models` and `models_reported` (from `model/list`; a refused Codex is not started, and only `account.type` is read) |
| `developer/setEnabled` | `enabled` | `{developer_mode}` |
| `runtime/requestUsage` | `runtime` (`claude` or `codex`) | `{report, models}` with live account quota windows and reset times, using a temporary restricted runtime independently of chat sessions |
| `project/inspect` | `directory`, `mode`, `runtime?` | `{ok: false, exit_code, kind, message}` or `{ok: true, project, sources, trust, runtime}` |
| `session/start` | `directory` or `scratch: true`, `mode`, `runtime?`, `model?` (`codex:<id>` also selects Codex), `effort?`, `trust?`, `always_trust?` (boolean), `resume?` (`RUNTIME:ID` from `import/list`), `parent_session_id?`, `prompt?` | `{session}` (a snapshot; `runtime {name, version, version_status, session_id}`, `resumed_from`) |
| `session/list` | | `{sessions}` |
| `session/close` | `session_id` | `{}`; stops the runtime, removes a scratch folder |
| `session/setTrust` | `session_id`, `trust` (`open_restricted` or `trust_project`) | `{session}` (starts a new conversation if the launch mode changes) |
| `session/clear` | `session_id` | `{session}`: a new conversation in the same folder; refused during a turn |
| `session/compact` | `session_id` | `{turn}`; starts context compaction between turns, with normal turn notifications and interruption |
| `session/events` | `session_id` | `{events}` kept for the session (raw lines only in Developer mode) |
| `session/setModel` | `session_id`, `model` (a `claude:`/`codex:` prefix must name the session's runtime: another runtime needs a new session) | `{requested}` |
| `session/setMode` | `session_id`, `mode` | `{session, applies}`: `now`, or `next_conversation` for an ended session |
| `session/setEffort` | `session_id`, `effort` | `{session}` |
| `session/requestUsage` | `session_id` | `{}`; the report arrives as `session/usage` |
| `turn/start` | `session_id`, `text`, `attachments?` | `{turn}`; `text` may be empty when there are attachments |
| `turn/interrupt` | `session_id` | `{}`; open approvals close, `turn/finished` follows |
| `approval/answer` | `session_id`, `request_id`, `decision` (`allow`, `deny`, `allow_and_switch_mode`), `mode?` | `{}`; only the options listed in the approval are accepted |
| `import/list` | `what?` (`sessions`, default; `projects`; `skills`), `runtime?`, `limit?` (1–5000, default 200) | `{sessions, total}`, `{projects}` or `{skills}` from the user's own Claude Code and Codex stores, read only and redacted |
| `import/read` | `ref` (`RUNTIME:ID`) | `{session, entries [{role, text, tool?, timestamp}], truncated}` |
| `diff/get` | `session_id`, `view` (`session` or `working_tree`) | a diff view: `available`, `files` with hunks, counts, notes |

`session/start` with a folder that has project configuration Claude Code
would load is refused with `trust_required` (exit `7`) unless `trust` is
`open_restricted` or `trust_project`, or the canonical folder has been saved as trusted.
Pass `always_trust: true` with `trust_project` to remember the folder across runtimes
and app restarts. Switching a trusted session to restricted removes that saved trust.
Trusted launches snapshot discovered project
instruction files and add them to the runtime system prompt. Project hooks, MCP
servers, skills, rules and settings stay inactive. The snapshot is retained across
conversation resets; changing trust mode rechecks the project and starts a new
conversation. A scratch session runs in a new
`0700` folder under the temporary directory, removed when the session
closes. With `resume`, the first conversation continues a copy of the
imported session in its own runtime (Claude `--resume --fork-session`, Codex
an ephemeral `thread/fork`); the original is never changed, and the folder's
trust rules apply as for any start. `initialize` reports `runtimes`
(`claude`, `codex`) and `tested_versions` for each. The model must match `^[A-Za-z0-9][A-Za-z0-9._:/\[\]@-]*$`.

The server answers `session/start` before the runtime starts; start-up
failures arrive as `session/ended` with `during_startup: true`.

`turn/start` `attachments` is a list of at most 10 pasted pictures and text
files, sent to the runtime before the prompt text:

- `{"type":"image","name":"screenshot.png","media_type":"image/png","data":"<base64>"}`:
  `media_type` is `image/png`, `image/jpeg`, `image/gif` or `image/webp` and must
  match the decoded bytes; `data` is at most 5 MiB of base64 (Claude's limit for
  one picture). Claude receives an `image` content block, Codex an `image`
  input with a `data:` URL.
- `{"type":"text","name":"notes.txt","text":"…"}`: at most 512 KiB characters, no
  NUL. Both runtimes receive it as text inside
  `<attached_file name="…">…</attached_file>`.

`name` (at most 255 characters) is optional; control characters, `"`, `<` and
`>` become `_`. All attachments together are at most 8 MiB of `data` and
`text`. The server reads no files: only what the client sends. The
`turn_started` event lists `attachments: [{type, name, media_type?, bytes}]`,
never their contents.

## Notifications

| Method | Params |
|---|---|
| `session/event` | an event from the stream-json schema (`schema`, `seq`, `type`, …) plus `session_id`; `raw` events only in Developer mode |
| `session/updated` | `{session}`: state (`starting`, `idle`, `busy`, `interrupting`, `ended`), mode, available modes with reasons, model, models, effort, open approvals, turn count, diff availability |
| `approval/requested` | `{session_id, approval}`: `request_id`, `tool`, `description`, `decision_reason`, redacted `input`, `options [{key, label, decision, mode}]`, `other_suggestions` |
| `approval/closed` | `{session_id, request_id, reason}` |
| `turn/finished` | `{session_id, status, denials, usage, error_kind?, error_message?}` |
| `session/ended` | `{session_id, exit_code, message, during_startup, stderr_tail}` (an exit before the runtime was ready reports `5`) |
| `session/controlFailed` | a model, mode or effort change the runtime refused |
| `session/usage` | the `/usage` report (limits, extra usage), or why it is unavailable |
| `session/cleared` | `{session_id, conversation}` after `session/clear` or a change through `session/setTrust` |

A `compaction` event contains `trigger: "manual" | "auto"`, with numeric `tokens_before` and `tokens_after` when the runtime reports them. Automatic compaction may occur during an ordinary turn. Only the normal turn outcome ends it.

Everything the server sends has passed through Licode's redaction, as in
the terminal and `licode -p`.

### Agent-launched sessions

During an active desktop session turn, Claude and Codex can invoke the local
`licode session` command. It accepts a single JSON object and returns JSON.

```sh
licode session '{"action":"start","prompt":"Review the current changes"}'
licode session '{"action":"start","directory":"/home/me/another-project","runtime":"codex","parent_session_id":"","prompt":"Investigate the tests"}'
licode session '{"action":"list"}'
licode session '{"action":"status","session_id":"s2"}'
licode session '{"action":"send","session_id":"s2","text":"Check the edge cases too"}'
licode session '{"action":"receive"}'
```

Workers run concurrently. By default they are nested under the requesting
session, in its project and runtime. `parent_session_id` can identify another
existing session or be empty for a top-level session. `scratch: true` creates
a private chat. A worker has its own conversation, approvals and diff baseline.
The creating session and direct parent can read the latest completed turn result.
Any active session can send a message to any live session in the same app server,
including its parent, siblings, nested workers and unrelated sessions. The server
identifies the sender. An idle recipient starts a new turn immediately; a busy
or starting recipient queues the message. During a turn `receive` returns and
removes the oldest queued message (or `null`). Unread messages start subsequent
turns in order. Each inbox holds up to 16 messages and is cleared when its
conversation is reset. `list` marks the calling session with `self: true`.
Runtime-native subagents can register a separate mailbox using the inherited
session connection. Register with `{"action":"register","label":"reviewer"}`;
use the returned `agent_id` in `send` and `receive` requests to identify yourself.
To address a subagent, use its owning `session_id` and `recipient_agent_id`
(from `list`'s `subagents` array). Subagent messages are polled with `receive`;
they do not start a session turn. Registered subagents can also exchange
messages while their enclosing session is idle. Unregister with `{"action":"unregister","agent_id":"…"}`
when done. Registrations last until unregistered or the enclosing conversation resets.
Locally installed runtimes and local project directories are supported. Workers use Manual mode and restricted project configuration.

The app server announces agent-created sessions with `session/updated` before
their runtime starts. Snapshots expose `parent_session_id` and
`creator_session_id`. Workers are independent of their parent's lifetime.
