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
| `config/write` | `allow_bypass_permissions?`, `diff_max_file_bytes?`, `diff_max_total_bytes?` (1024 to 2^40), `claude_path?` (absolute, or `""` to clear), `appearance?` (`system`, `light` or `dark`: the desktop app's mode) | the new settings; files are written `0600` in a `0700` folder |
| `runtime/check` | `claude_path?` | `found`, `path`, `source`, `override_error`, `version`, `version_error`, `tested`, `tested_versions`, `auth {logged_in, auth_method, api_provider, error}` |
| `developer/setEnabled` | `enabled` | `{developer_mode}` |
| `project/inspect` | `directory`, `mode` | `{ok: false, exit_code, kind, message}` or `{ok: true, project, sources, trust, runtime}` |
| `session/start` | `directory` or `scratch: true`, `mode`, `model?`, `effort?`, `trust?` | `{session}` (a snapshot) |
| `session/list` | | `{sessions}` |
| `session/close` | `session_id` | `{}`; stops the runtime, removes a scratch folder |
| `session/clear` | `session_id` | `{session}`: a new conversation in the same folder; refused during a turn |
| `session/events` | `session_id` | `{events}` kept for the session (raw lines only in Developer mode) |
| `session/setModel` | `session_id`, `model` | `{session}` |
| `session/setMode` | `session_id`, `mode` | `{session, applies}`: `now`, or `next_conversation` for an ended session |
| `session/setEffort` | `session_id`, `effort` | `{session}` |
| `session/requestUsage` | `session_id` | `{}`; the report arrives as `session/usage` |
| `turn/start` | `session_id`, `text` | `{turn}` |
| `turn/interrupt` | `session_id` | `{}`; open approvals close, `turn/finished` follows |
| `approval/answer` | `session_id`, `request_id`, `decision` (`allow`, `deny`, `allow_and_switch_mode`), `mode?` | `{}`; only the options listed in the approval are accepted |
| `diff/get` | `session_id`, `view` (`session` or `working_tree`) | a diff view: `available`, `files` with hunks, counts, notes |
| `context/get` | `session_id` | the session panel: `environment`, `instructions`, `can_add_user_instructions`, `memory`, `connectors` (see below) |
| `context/read` | `session_id`, `id` | `{file, content, sha256, redacted, editable, not_editable_reason}` |
| `context/preview` | `session_id`, `id`, `content`, `base_sha256?` | the diff a save would make: `{file, creates, unchanged, complete, added, removed, hunks, trust_unchanged}`; writes nothing |
| `context/write` | `session_id`, `id`, `content` (at most 512 KiB), `base_sha256` (`""` creates) | `{file, sha256}` |
| `context/delete` | `session_id`, `id` (a memory entry), `base_sha256` | `{deleted}` |

`session/start` with a folder that has project configuration Claude Code
would load is refused with `trust_required` (exit `7`) unless `trust` is
`open_restricted`. `trust_project` is refused with `trust_unavailable` until
the instruction-delivery check is done. A scratch session runs in a new
`0700` folder under the temporary directory, removed when the session
closes. The model must match `^[A-Za-z0-9][A-Za-z0-9._:/\[\]@-]*$`.

The server answers `session/start` before the runtime starts; start-up
failures arrive as `session/ended` with `during_startup: true`.

## Session panel (`context/*`)

`context/get` describes what a session works with. Everything in it is
redacted, and file text is the runtime's or the person's, never markup.

- `environment`: `runtime {name, title, version}` (the model and effort are
  in the session snapshot), `profile` (`null` until environment profiles exist), `launch`
  (`restricted`), `scratch`, `folder`, `folder_display` (with `~`) and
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
`unverified` (user files and memory, which Claude Code reads with its user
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
| `session/controlFailed` | a model, mode or effort change the runtime refused |
| `session/usage` | the `/usage` report (limits, extra usage), or why it is unavailable |
| `session/cleared` | `{session}` after `session/clear` |
| `session/contextChanged` | `{session_id, sections}`: `environment` when the Git branch changed, `memory` when the memory folder did; call `context/get` again |

Everything the server sends has passed through Licode's redaction, as in
the terminal and `licode -p`.
