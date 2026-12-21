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
| `config/write` | `allow_bypass_permissions?`, `diff_max_file_bytes?`, `diff_max_total_bytes?` (1024 to 2^40), `claude_path?` and `codex_path?` (absolute, or `""` to clear), `appearance?` (`system`, `light` or `dark`), `share_system_prompt?` (boolean), `shared_system_prompt?`, `claude_system_prompt?`, `codex_system_prompt?` (strings, up to 32768 characters), `session_naming?` (boolean), `session_naming_prompt?` (string, up to 4096 characters) | the new settings; files are written `0600` in a `0700` folder |
| `runtime/check` | `runtime?` (`claude`, default, or `codex`), `claude_path?`, `codex_path?` | `runtime`, `found`, `path`, `source`, `override_error`, `version`, `version_error`, `version_status` (verified, unverified or refused), `tested`, `tested_versions`, `auth {logged_in, auth_method, api_provider, error}`; for Codex also `models` and `models_reported` (from `model/list`; a refused Codex is not started, and only `account.type` is read) |
| `developer/setEnabled` | `enabled` | `{developer_mode}` |
| `runtime/requestUsage` | `runtime` (`claude` or `codex`) | `{report, models}` with live account quota windows and reset times, using a temporary restricted runtime independently of chat sessions |
| `project/inspect` | `directory`, `mode`, `runtime?` | `{ok: false, exit_code, kind, message}` or `{ok: true, project, sources, trust, runtime}` |
| `session/start` | `directory` or `scratch: true`, `save?` (boolean), `mode?`, `runtime?`, `model?` (`codex:<id>` also selects Codex), `effort?`, `trust?`, `always_trust?` (boolean), `resume?` (`RUNTIME:ID` from `import/list` or `saved:ID` from `saved/list`), `parent_session_id?`, `prompt?` | `{session}` (a snapshot; `runtime {name, version, version_status, session_id}`, `resumed_from`, `saved_id`) |
| `session/list` | | `{sessions}` |
| `session/close` | `session_id` | `{closed: true}`; stops the runtime, removes a scratch folder |
| `session/rename` | `session_id` (live) or `id` (saved), `title?` (up to 200 characters) | `{title}`; without `title` the session's provider generates a name from the first prompt and reply, and the reply waits for it (`naming_failed`, `nothing_to_name`). An open saved session is renamed through its live session; `session/updated` and `saved/changed` follow |
| `session/answerConfirmation` | `request_id`, `approved` | `{approved: false}` for a declined or expired request, or `{approved: true, …}` with the close or delete result |
| `session/setTrust` | `session_id`, `trust` (`open_restricted` or `trust_project`) | `{session}` (starts a new conversation if the launch mode changes) |
| `session/clear` | `session_id` | `{session}`: a new conversation in the same folder; refused during a turn |
| `session/compact` | `session_id` | `{turn}`; starts context compaction between turns, with normal turn notifications and interruption |
| `session/editPrompt` | `session_id`, `turn`, `text`, `attachments?`, `conversation?` | `{session}` after rewind and submission of the replacement prompt |
| `session/events` | `session_id` | `{events}` kept for the session (raw lines only in Developer mode) |
| `session/setModel` | `session_id`, `model` (a `claude:`/`codex:` prefix must name the session's runtime: another runtime needs a new session) | `{requested}` |
| `session/setMode` | `session_id`, `mode` | `{session, applies}`: `now`, or `next_conversation` for an ended session |
| `session/setEffort` | `session_id`, `effort` | `{session}` |
| `session/requestUsage` | `session_id` | `{}`; the report arrives as `session/usage` |
| `session/sideQuestion` | `session_id`, `text` (at most 32768 characters), `history?` (at most 50 `{question, response}` string pairs, responses at most 262144 characters) | `{request_id}`; the answer arrives as `session/sideAnswer`. Idle or busy sessions; one at a time (`-32003` `side_question_unavailable`, also for Codex) |
| `turn/start` | `session_id`, `text`, `attachments?` | `{turn}`; `text` may be empty when there are attachments |
| `turn/interrupt` | `session_id`, optional `turn` (current turn count) | `{state}`; open approvals close and `turn/finished` follows. Supplying `turn` targets that turn and makes repeat requests while interrupting safe. |
| `approval/answer` | `session_id`, `request_id`, `decision` (`allow`, `deny`, `allow_and_switch_mode`), `mode?`, `answers?`, `message?` | Only the options listed in the approval are accepted. For question requests, `allow` requires one answer array per question, containing zero-based option indices or custom text strings. `message` (with `deny` only) is passed to the runtime as feedback, e.g. how to revise a plan (Claude and Codex). |
| `import/list` | `what?` (`sessions`, default; `projects`; `skills`), `runtime?`, `limit?` (1–5000, default 200), `hide_archived?` (boolean, sessions only) | `{sessions, total}`, `{projects}` or `{skills}` from the user's own Claude Code and Codex stores, read only and redacted. `hide_archived` filters runtime transcripts linked to archived Licode sessions. |
| `import/read` | `ref` (`RUNTIME:ID`) | `{session, entries [{role, text, tool?, timestamp}], truncated}` |
| `saved/list` | `archived?` (boolean, default false) | `{sessions}` saved in `$XDG_DATA_HOME/licode/sessions/`, newest first (`id`, `title`, `directory`, `directory_exists`, `runtime`, `runtime_session_id`, `model`, `effort`, `mode`, `trusted`, `created`, `updated`, `turns`, `session_id`, `archived`) |
| `saved/read` | `id` | `{session, events, truncated}`: the saved record and its redacted event log |
| `saved/archive` | `id` | `{session}` with `archived: true`. Closes an idle or ended live session after saving the archive state. Rejects active work. |
| `saved/restore` | `id` | `{session}` with `archived: false`. Restores the session to the regular list and allows it to resume. |
| `saved/delete` | `id` | `{deleted, closed, runtime_copy_removed, runtime_files_removed, error}`: closes any live session using `id`, removes Licode's record and events, and deletes the runtime's own transcript |
| `recent/list` | | `{folders}` (`path`, `display`, `exists`, `last_used`), most recent first, up to 20 |
| `recent/remove` | `path` | `{folders}`: the updated recent-folders list |
| `diff/get` | `session_id`, `view` (`session` or `working_tree`) | a diff view: `available`, `files` with hunks, counts, notes |
| `context/get` | `session_id` | the session panel: `environment`, `instructions`, `can_add_user_instructions`, `memory`, `connectors` (see below) |
| `context/read` | `session_id`, `id` | `{file, content, sha256, redacted, editable, not_editable_reason}` |
| `context/preview` | `session_id`, `id`, `content`, `base_sha256?` | the diff a save would make: `{file, creates, unchanged, complete, added, removed, hunks, trust_unchanged}`; writes nothing |
| `context/write` | `session_id`, `id`, `content` (at most 512 KiB), `base_sha256` (`""` creates) | `{file, sha256}` |
| `context/delete` | `session_id`, `id` (a memory entry), `base_sha256` | `{deleted}` |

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
closes. With `resume: "RUNTIME:ID"`, the first conversation continues a copy of the
imported session in its own runtime (Claude `--resume --fork-session`, Codex
an ephemeral `thread/fork`); the original is never changed, and the folder's
trust rules apply as for any start. With `save: true` (or `resume: "saved:ID"`),
the session is persisted under `$XDG_DATA_HOME/licode/sessions/` (`0700`/`0600`)
and exposed as `saved_id` in session snapshots (`null` when unsaved), with its
`title`: the first prompt line, replaced by a generated name after the first turn
when `session_naming` is on (`session/updated` and `saved/changed` follow). `resume: "saved:ID"`
continues a saved session in place (Claude without `--no-session-persistence` or
`--fork-session`; Codex with `thread/resume` and persistent threads). `initialize` reports `runtimes`
(`claude`, `codex`) and `tested_versions` for each. The model must match `^[A-Za-z0-9][A-Za-z0-9._:/\[\]@-]*$`.

When `mode` is omitted, a child inherits its parent’s current mode. Other project sessions reuse the last selected mode saved for their canonical launch folder. New folders and private chats default to Manual.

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

## Editing sent prompts

Snapshots expose `can_rewind` and `rewind_turns`, the editable `turn_started.turn`
numbers while idle. Supply the snapshot's `conversation` to reject stale
requests even when a new conversation reuses a turn number. Edits use the
same text and attachment rules as `turn/start`. Clients must resend attachments.

`session/editPrompt` removes the target prompt and everything after it from
runtime context and recorded history. Files changed after this message are not
reverted. The replacement reuses the turn number. The server sends
`session/rewound` before the new `turn_started`. A running turn or compaction
returns `-32003` with kind `turn_active`. A stale conversation, unsupported
session, or missing checkpoint (including prompts before the last compaction)
returns `rewind_unavailable`. Runtime refusal returns `rewind_failed`.

Claude and Codex require persisted sessions. Claude uses the preceding
assistant UUID (a fresh session for turn one), Codex the target turn ID.
Gemini and Local checkpoints exist only for prompts sent in the live session.
`session/events` includes the retained saved history on resume.

## Session panel (`context/*`)

`context/get` describes what a session works with. Everything in it is
redacted, and file text is the runtime's or the person's, never markup.

- `environment`: `runtime {name, title, version}` (the model and effort are
  in the session snapshot), `profile` (`null` until environment profiles exist), `launch`
  (`restricted` or `trusted`), `scratch`, `folder`, `folder_display` (with `~`) and
  `git`: `null` outside Git, else `{root_display, state, branch,
  detached_at}` with `state` `branch`, `detached` or `unknown`. The branch is
  read from `HEAD` without running git.
- `instructions`: every instruction file that applies. User level:
  `~/.claude/CLAUDE.md` (listed as `missing` when absent),
  `~/.claude/rules/**/*.md` and, for Codex, `~/.codex/AGENTS.md`. Project
  level: `CLAUDE.md`, `CLAUDE.local.md`, `AGENTS.md` and `.claude/rules/**/*.md`
  in the folder and its ancestors, as the trust inspection finds them.
- `memory`: `{folder_display, exists, status, reason, entries}`: the `*.md`
  files in `~/.claude/projects/<key>/memory/`, `MEMORY.md` first, where
  `<key>` is the project path with every character other than `A-Za-z0-9`
  replaced by `-` (a linked Git worktree uses its main work tree).
  Entries carry the front matter's `title` and `description`.
- `connectors`: `{servers, notes}`: MCP servers from `~/.claude.json`
  (`user`, and `local` for this folder's entry) and the project's
  `.mcp.json` (`project`), with `name`, `transport`, `scope`, `source`,
  `status` and `reason`. Commands, URLs, headers and environment values are
  never read out. All are `inactive`: Licode starts Claude Code with
  `--strict-mcp-config`, and project servers also wait for Trust project.
  Nothing in the protocol turns one on.

A file entry has `id`, `section`, `scope` (`user` or `project`), `runtime`,
`kind` (`instructions`, `rules` or `memory`), `display`, `exists`, `size`,
`deletable` and `status` with a `reason`: `active`, `inactive` (project
files under the restricted launch; Codex files in a Claude session),
`unverified` (trusted project instructions, user files and memory, which Claude Code reads with its user
settings but Licode has not verified under the restricted launch) or
`missing`.

Requests name files only by `id`, and the server looks each `id` up in a
fresh listing: a path, or any file not listed (settings, credentials, other
files in `~/.claude` or `~/.codex`), is refused with `-32003`
`unknown_file`. Symbolic links are never listed, and a file whose folder
resolves elsewhere is not written. `context/write` and `context/delete`
need the `sha256` that `context/read` returned; if the file changed since,
they fail with `changed_on_disk`. A file whose text Licode redacted, that
is not UTF-8 or that is over 512 KiB is shown but `editable: false`, so a
save never writes `[REDACTED]` over a secret (`not_editable`). Only
`user/CLAUDE.md` can be created (with `base_sha256: ""`, mode `0600`, and
`~/.claude` `0700` if missing); only memory entries can be deleted.
Writing a project file changes nothing about trust: it stays `inactive`
and the runtime keeps its restricted launch.

## Notifications

| Method | Params |
|---|---|
| `session/event` | an event from the stream-json schema (`schema`, `seq`, `type`, …) plus `session_id`; `raw` events only in Developer mode |
| `session/updated` | `{session}`: state (`starting`, `idle`, `busy`, `interrupting`, `ended`), mode, available modes with reasons, model, models, effort, open approvals, turn count, diff availability |
| `approval/requested` | `{session_id, approval}`: `request_id`, `tool`, `description`, `decision_reason`, redacted `input`, `options [{key, label, decision, mode}]`, `other_suggestions` |
| `approval/closed` | `{session_id, request_id, reason}` |
| `turn/finished` | `{session_id, status, denials, usage, error_kind?, error_message?}` |
| `session/ended` | `{session_id, exit_code, message, during_startup, stderr_tail}` (an exit before the runtime was ready reports `5`) |
| `session/closed` | `{session_id}` when a live session is removed |
| `session/confirmationRequested` | `{request_id, action, source_id, target_id, title, directory}` for an agent-requested delete |
| `session/confirmationCancelled` | `{request_id}` when the requesting turn or connection ends |
| `saved/changed` | `{}` after a saved session is archived, restored or deleted |
| `session/controlFailed` | a model, mode or effort change the runtime refused |
| `session/usage` | the `/usage` report (limits, extra usage), or why it is unavailable |
| `session/sideAnswer` | `{session_id, request_id, text}` or `{session_id, request_id, error}` for a `session/sideQuestion` |
| `session/rewound` | `{session_id, turn, conversation}` removes the given turn and all following events |
| `session/cleared` | `{session_id, conversation}` after `session/clear` or a change through `session/setTrust` |
| `session/contextChanged` | `{session_id, sections}`: `environment` when the Git branch changed, `memory` when the memory folder did; call `context/get` again |

`session/sideQuestion` (`/btw`) asks about the conversation without joining it:
no tools run, no event is recorded and nothing is saved. The client keeps the
earlier side questions and sends them back as `history`. Claude Code gets a
`side_question` control request, which it answers from the session's context,
during a turn too (Verified, 2.1.353; a version without it refuses the
request, and the refusal comes back as `error`). Gemini and local models get a separate request
with no tools: the system prompt, the conversation with tool calls and results
as text, the history and the question. If the runtime stops first, the answer is an
`error`.

A `compaction` event contains `trigger: "manual" | "auto"`, with numeric `tokens_before` and `tokens_after` when the runtime reports them. Automatic compaction may occur during an ordinary turn. Only the normal turn outcome ends it.

Everything the server sends has passed through Licode's redaction, as in
the terminal and `licode -p`.

### Agent-launched sessions

During an active desktop session turn, Claude and Codex can invoke the local
`licode session` command. It accepts a single JSON object and returns JSON.

```sh
licode session '{"action":"models","runtime":"codex"}'
licode session '{"action":"start","prompt":"Review the current changes"}'
licode session '{"action":"start","directory":"/home/me/another-project","runtime":"codex","parent_session_id":"","prompt":"Investigate the tests"}'
licode session '{"action":"list"}'
licode session '{"action":"list","directory":"/home/me/another-project"}'
licode session '{"action":"list_saved","directory":"/home/me/another-project"}'
licode session '{"action":"rename","session_id":"s2","title":"Dock blur fix"}'
licode session '{"action":"rename","session_id":"s2"}'
licode session '{"action":"close","session_id":"s2"}'
licode session '{"action":"delete","id":"saved-record-id"}'
licode session '{"action":"status","session_id":"s2"}'
licode session '{"action":"send","session_id":"s2","text":"Check the edge cases too"}'
licode session '{"action":"receive"}'
```

The `models` action returns the runtime and its advertised model entries, including
the `value` to pass as `model` and any supported reasoning efforts. Use
`runtime: "claude"` or `runtime: "codex"`. If omitted, Licode queries the
calling session's runtime. Omit `model` on `start` to use the runtime default.
Requests made while one is running share its answer, and a successful list is
reused for five minutes (until the settings change).
Licode checks explicit Codex worker model IDs before starting a thread.
`status` returns the worker's `state`, the last turn's `status` and `result`, and,
when that turn ended with an error, `error_kind` and `error_message` (for example
`tool_loop_limit` after 25 tool rounds, `repeated_tool_call` when a local model
repeats the same tool call three times in a row, `context_full` when a local
model's step used 80% of `num_ctx`, or `verify_failed`). For local models it
also returns `context_tokens` (prompt plus completion tokens of the last step)
and `context_limit` (`num_ctx`, when set).

`start` accepts an optional `verify` (a shell command, at most 4096
characters). After each turn of the worker that was not interrupted, Licode
runs it with `/bin/sh -c` in the worker's folder and environment, without an
approval prompt, for at most 10 minutes. If it exits non-zero, its output
(capped at 6000 characters, start and end kept, redacted) is sent to the
worker as its next prompt, at most twice per task (never after `context_full`);
a prompt from anyone else resets the count. After the last failed retry the session's `status` becomes
`error` with `error_kind: verify_failed`, unless the turn itself already ended
with an error. While the command runs, `status` reports `state: verifying` and
queued messages wait. `status` includes `verify: {status, retries, exit_code?,
output?}`, where `status` is `running`, `retrying`, `passed` or `failed`.

`list` returns the live sessions, including their current model and a
`saved_id` when they have saved history. `list_saved` returns saved records
for an exact absolute launch directory, even if the directory no longer exists.
`rename` sets the `title` of a live session (`session_id`) or a saved record
(`id`); without `title` it generates one from the first prompt and reply, as
`session/rename` does. Use `close` with a live session ID to stop it and retain its saved history.
Use `delete` with a saved record ID to delete its saved history and runtime
transcript and close any live session using that record. `close` acts at once;
`delete` waits for desktop confirmation and returns `approved: false` on decline. In Plan mode these three are
unavailable. Close or delete the calling session last because that stops its turn.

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
Locally installed runtimes and local project directories are supported. Workers inherit the launching session’s permission mode, except that Bypass becomes Accept edits, and use restricted project configuration. Local-model workers get no session-command instructions, skills or image tools in their system prompt.

The app server announces agent-created sessions with `session/updated` before
their runtime starts. Snapshots expose `parent_session_id` and
`creator_session_id`. Workers are independent of their parent's lifetime.
