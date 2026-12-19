# Licode design: Phase 0 decisions

**Status** · Reviewed; 0.1a implements the Claude headless subset (see [0.1a implementation notes](#01a-implementation-notes)). Written 2026-12-14 from the Phase 0 evidence.  
**Answers** · The five questions in [PLAN-PHASE-0.md §5](PLAN-PHASE-0.md#5-turn-evidence-into-decisions)  
**Evidence** · [capabilities.md](capabilities.md) (Claude Code 2.1.346, Codex 0.177.4 and 0.178.0), protocol fixtures in [`protocol/`](../protocol/)

This document turns the recorded checks into decisions. It does not restate the [product plan](PLAN.md). Where the plan already decides something and the evidence agrees, this document only names the mechanism.

Each decision is marked:

- **Verified:** backed by a recorded run;
- **Proposed:** a design choice that no check contradicts;
- **Open:** needs a check listed in [Open checks](#open-checks).

Codex behavior was observed against a local mock model, so it covers protocol and process behavior, not model quality.

## Decisions for 0.1a at a glance

| Area | Decision | Basis |
|---|---|---|
| Claude transport | `claude -p --input-format stream-json --output-format stream-json --verbose`, send `initialize` first, with `--permission-prompts host --permission-prompt-tool stdio`. Headless runs (0.1a) use the same host prompts and deny each `can_use_tool` request at once, so the denial is Licode's own and is recorded with its full input; `--permission-prompts none` stays an option. Always pass `--permission-mode` and `--strict-mcp-config` (part of every recorded restricted launch); `--model` when the user gives one; `--include-partial-messages` when text deltas are wanted (stream-json). Send the prompt only after the `initialize` response with `subtype: "success"`; an error response, or a `result` before the prompt, fails the handshake (exit `5`). | Verified (E05; 0.1a live) |
| Open restricted (Claude) | `--setting-sources user --strict-mcp-config`: no project or ancestor sources, and no personal MCP servers either. 0.1a always passes both. | Verified (E04, E02) |
| Trust project (Claude) | Controlled configuration: launch restricted and re-supply each approved entry through Licode's own `--settings` and `--mcp-config`. The project's own instructions reach Claude through Licode. Blocked until the instruction-delivery check passes; see [Trust](#trust-boundaries). | Proposed; partly verified (E02, E03) |
| Credential safety (Claude) | Never launch with project settings active while a project `env` or `apiKeyHelper` entry is unapproved. Project config alone can redirect the user's credential. | Verified risk (E02) |
| Canonical record | One ordered event log per session, built by the adapter's reader. Approvals are keyed by the runtime's request ID. | Proposed, built on verified message shapes |
| Headless exit codes | Map from structured results only, using `is_error` and `terminal_reason`, never `subtype` alone. | Verified, except code `3` |
| Terminal (0.1b) | Line-oriented, raw termios on Qt's event loop. No FTXUI. | Verified (E07) |

Codex decisions are recorded for 0.2, where its adapter lands.

## 1. The canonical session record

### Event model

The plan sets the event list. The adapter emits these versioned events, each with:

- `session_id`, `turn_id` and a per-session sequence number `seq`;
- `source`: runtime, version and the runtime's own ID for the item.

| Licode event | Claude 2.1.346 source | Codex 0.177.4 source |
|---|---|---|
| `TurnStarted` | Licode sends a `user` message | `turn/start` response (`turn.id`) |
| `TextDelta` | `stream_event` content deltas (`--include-partial-messages`); otherwise whole `assistant` text blocks | `item/agentMessage/delta`, then `item/completed` |
| `ToolCall` | `assistant` `tool_use` block (`id`) | `item/started` (`commandExecution`, `mcpToolCall`, `dynamicToolCall`, …) |
| `ToolResult` | `user` `tool_result` block (`tool_use_id`) | `item/completed` with `status`, `exitCode` or `success` |
| `ApprovalRequested` | `control_request` `can_use_tool` (`request_id`, `tool_use_id`, `input`, `permission_suggestions`) | Server requests `item/commandExecution/requestApproval`, `item/fileChange/requestApproval`, `mcpServer/elicitation/request` with `_meta.codex_approval_kind`, keyed by JSON-RPC `id` and `itemId` |
| `ApprovalResolved` | Licode's `control_response` | Licode's reply, confirmed by `serverRequest/resolved` |
| `ApprovalCancelled` | `control_cancel_request` | **Not sent.** On interrupt, the adapter cancels every open request of that turn itself. |
| `Usage` | `result.usage`, `result.total_cost_usd` | `thread/tokenUsage/updated` (tokens only, no cost) |
| `Error` | `result` with `is_error`, `system` errors | `error` notification (`willRetry`), failed `turn.error` |
| `TurnCompleted` | `result` (`subtype`, `is_error`, `terminal_reason`, `permission_denials`) | `turn/completed` (`completed`, `interrupted`, `failed`) |
| `RuntimeExited` | End of stdout with no `result` | End of stdout with no `turn/completed` |
| `RawEvent` | Anything else, sanitized, Developer mode only | Same |

### Ordering and correlation

- **One reader per runtime process assigns `seq` on receipt.** The runtime's stream is already ordered, and Licode never reorders it. Licode's own outgoing messages (user input, approval answers, interrupts) get a `seq` when sent. A reply's position in the log is the moment Licode sent it, not the moment the runtime acted on it.
- **Approvals are keyed by the runtime request ID** (Claude `request_id`, Codex JSON-RPC `id`) and linked to the tool call: Claude `tool_use_id`, Codex `itemId`. E05, the 0.2 workflow and E08 all showed these IDs match the later tool result.
- **A request belongs to one turn.** Interrupting, or receiving `TurnCompleted`, closes every open request of that turn as `ApprovalCancelled`. Late answers are dropped and never sent. Both runtimes ignored a late answer (Verified), but Codex gives no signal, so Licode must not leave a dead card on screen.
- **Delegation results** carry the parent's call ID through the bridge (E08). The child's own record is a separate session linked by `parent_id`.

### Cancellation

| Situation | Claude | Codex |
|---|---|---|
| Interrupt while streaming | `interrupt` control request → `result` `error_during_execution`, `terminal_reason: aborted_streaming` | `turn/interrupt` → `turn/completed` `interrupted` |
| Interrupt with an approval pending | Claude sends `control_cancel_request` | No notice; the adapter cancels the request |
| Interrupt during a running command | Not separately recorded | The command stops immediately |
| Next turn after an interrupt | Works | Works |

All rows are Verified. Exit code `130` is used only when Licode interrupted the turn because the user asked: Ctrl+C (SIGINT) or SIGTERM.

### Private reasoning

The adapters drop reasoning content before it enters the record: Claude `thinking` blocks and Codex `reasoning` items. The spike sanitizer already omits them. A `ReasoningSummary` is accepted only from an explicitly user-facing summary field. Neither runtime was seen sending one in these runs.

## 2. Permission modes and trust boundaries

### Mode mapping

| Licode mode | Claude 2.1.346 | Codex 0.177.4 (for 0.2) |
|---|---|---|
| Manual | `--permission-mode manual`; Claude reports it as `default`. Verified: edits ask, and a denial is recorded and recovered. | Read-only thread, `approvalPolicy: on-request`. Writes need escalation and ask. Verified with an escalated write. |
| Accept edits | `acceptEdits`. Verified: edits and routine filesystem commands run, other commands ask. | Per-turn `workspaceWrite` with `on-request` (headless `never`). Project edits and sandboxed commands run. |
| Auto | `auto`. Verified for one allowed action. A blocked action is not yet seen. | Per-turn `workspaceWrite`, `on-request`, and `approvalsReviewer: auto_review`. |
| Plan | `plan`. Verified interactively and headless. | Native experimental collaboration mode `plan`, with `readOnly` and `never`. |
| Bypass | `bypassPermissions`. Offered only behind **Allow bypass permissions**. | Per-turn `dangerFullAccess` with `never`, with the same opt-in. |
| Unattended denial | 0.1a: host prompts (`--permission-prompts host --permission-prompt-tool stdio`), each request denied by Licode at once. `--permission-prompts none` also Verified: immediate denial, mode kept, listed in `permission_denials`. | `approvalPolicy: never` outside Auto. Auto routes escalations through its reviewer and Licode denies remaining host requests. Headless Codex marks denial reporting incomplete. |

A mode marked unavailable makes the runtime reject it before launch, with exit code `6`. Licode never falls back to a weaker mode.

### Trust boundaries

**Desktop implementation:** `Trust project` now loads a bounded, fixed snapshot of the discovered project instruction files (`CLAUDE.md`, `CLAUDE.local.md`, `AGENTS.md` and `AGENTS.override.md`, as applicable). Claude receives them through `appendSystemPrompt` and Codex through `developerInstructions`. Both retain their restricted runtime launch flags. Project settings, hooks, MCP servers, skills and rules remain inactive. Switching trust restarts the conversation after confirmation. The selective configuration and full instruction-delivery work below remains open.

**Claude: what loads by default.** Claude shows no trust prompt in print mode. With the default sources it loads all of these in a never-trusted folder (Verified, E01):

- ancestor and nested `CLAUDE.md`, ancestor `.mcp.json`;
- the launch directory's shared settings, local settings, rules, skills, commands and subagents.

**Two verified risks** make default sources unsafe for an untrusted project:

- a project `apiKeyHelper` runs and takes over authentication;
- a project `env.ANTHROPIC_BASE_URL` sends the user's credential to a URL the project chooses (E02).

Project settings also reload mid-session and activate new hooks with no message (E03). Watching files can't prevent that.

**Decision for Claude:**

- **Open restricted** = `--setting-sources user --strict-mcp-config`. Verified to suppress every project and ancestor source and to keep Licode's flag settings. Personal `CLAUDE.md` retention is open.
- **Trust project** = the same restricted launch, plus controlled configuration:
  - each approved hook and `env` value goes into Licode's generated `--settings` file;
  - each approved MCP server goes into `--mcp-config`;
  - all three were Verified one at a time (E02).

  Licode's settings file is not reloaded mid-session (E03), so approvals stay fixed until Licode restarts the runtime. Unapproved and changed entries can't activate, because Claude never reads them.
- **Missing piece:** delivering the project's instructions, rules and skills under a restricted launch. `--add-dir` does not do it (Unsupported, E02). The proposed mechanism has Licode pass the trusted instruction files itself with `--append-system-prompt-file`. Nested `CLAUDE.md` files then load at start instead of lazily. That is acceptable, because trust covers them before launch anyway.
- **Until that check passes, Trust project for Claude is offered only for projects with no executable or routing entries.** In that case default sources carry no hook, helper, `env` or MCP risk. Licode stops the runtime and asks again if a watched project settings file changes. The plan accepts that this reaction is late; it is safe only because nothing executable was trusted.

**Decision for Codex (0.2):**

- **Licode-managed `CODEX_HOME`** stays the plan for Licode's own Sign in with ChatGPT, which is still blocked (E06). **Until then 0.2 uses Codex's own existing login**, so Codex runs with the user's own `CODEX_HOME`. What that implies, and how Licode keeps the user's trust from applying, is under [0.2 implementation notes](#02-implementation-notes).
- **Never request workspace-write at `thread/start`.** Doing so silently writes folder trust (Verified, E04). Threads start read-only, and writes are granted per turn.
- **Open restricted** = untrusted folder, read-only start, `project_doc_max_bytes: 0`. Project config, MCP servers and hooks stay off, and `AGENTS.md` is suppressed. Repository skills still load and have no switch (Verified), so Open restricted is **disabled for projects that contain `.codex/skills` or `.agents/skills`**, with that reason shown.
- **Trust project:** project hooks stay unavailable in 0.2, for two reasons:
  - trusting a single hook works only through an undocumented `hooks.state` key;
  - trusted hooks receive `ACCESS_TOKEN` (E06 fails).

  Project `model_provider`, `model_providers` and `notify` are ignored by Codex even when trusted (Verified), so routing can't be redirected from the project.
- **Credentials:** Licode pins `shell_environment_policy.exclude = ["ACCESS_TOKEN"]` on every `thread/start` (Verified). Sign in with ChatGPT stays disabled until hooks can be isolated.

### Live reload, version mismatch, timeout and lost connection

- **Live reload.** Claude: handled by controlled configuration (above). Codex: changes during a running session are open, and Licode-managed trust limits the risk in the meantime.
- **Version mismatch.** Each adapter reads the runtime version with `--version` from a neutral directory before launch and looks up its capability table:
  - **a tested version** enables the Verified rows;
  - **a newer patch in a verified major.minor version** runs with the same rows, shows a "not verified with this version" notice in `licode doctor` and on the status line, and sends unknown messages to `RawEvent`;
  - **an older untested patch, a different major or minor version, or an unreadable version**, makes the runtime unavailable (exit `5`).

  The same policy applies to both runtimes in all entry points. Doctor reports a runnable unverified version as a warning, and a refused version as an error.
- **Timeouts.**
  - Handshakes (`initialize`, `thread/start`) time out after 30 s, giving exit `5`.
  - Interactive approvals never time out.
  - Headless runs deny immediately, so they never wait.
  - Turns have no fixed timeout. Ctrl+C or `--timeout` (Proposed) interrupts them.
- **Lost connection.** If the runtime process exits or closes stdout without a terminal message, the adapter emits `RuntimeExited` with the exit status and cancels open approvals. Both runtimes behave this way (Verified for Codex; Claude's equivalent is the missing `result`). Headless exit is `1`, "missing terminal result". A cancelled Claude child exits `1` after an interrupted turn (E08), so an exit after Licode's own interrupt counts as cancelled, not failed.

## 3. Models, prompts, outcomes, usage and exit codes

| | Claude 2.1.346 | Codex 0.177.4 |
|---|---|---|
| Model at start | `--model` | `thread/start.model` |
| Model change | `set_model` control request (Verified) | Per-turn `turn/start.model` (Verified) |
| Mode change | `set_permission_mode` (Verified) | Per-turn `approvalPolicy` and `sandboxPolicy` (Verified) |
| Prompt routing | `user` message on stdin; headless uses the same path, with host prompts denied by Licode | `turn/start.input` |
| Structured outcome | `result` message | `turn/completed` status, plus `error` notifications |
| Usage | Tokens and `total_cost_usd` on every `result`, even with a subscription | Tokens per turn and per thread, no cost. `/cost` shows "not reported". |
| Login status | `claude auth status --json` from `/`; read only `loggedIn`, `authMethod`, `apiProvider` (Verified) | `account/read`, without reading the credential store (Verified) |
| Resume / fork | Resume Verified, and configuration follows the current launch. Fork open. | `thread/resume` in a new process and `thread/fork` Verified |

### Exit codes

| Code | Claude source | Codex source | Status |
|---|---|---|---|
| `0` | `result` with `is_error: false`, including recovered denials and a delivered plan | `turn/completed` `completed` | Verified |
| `1` | No `result`; or `is_error` with no specific cause | No `turn/completed`; or `failed` with no specific cause | Verified (missing result) |
| `2` | Licode argument parsing | Same | Licode-side |
| `3` | Not yet observed: every denial so far recovered | Not observed | **Open** |
| `4` | `is_error` with an auth failure ("Not logged in") | `codexErrorInfo: unauthorized` (from the 0.178.0 schema; not observed) | Verified for Claude |
| `5` | Executable missing, handshake failed, version policy | Same | Proposed |
| `6` | Requested mode unavailable for this runtime or version | Same | Proposed (capability table) |
| `7` | Trust unmet before launch; in 0.1a, `HOME`, an XDG folder or Licode's config folder relative or inside the project | Same | Licode-side |
| `8` | Provider or network error | `failed` turn with a provider-side `codexErrorInfo` (server, rate, usage, spend, policy, connection kinds). The text is generic ("high demand") even for an HTTP 500, so Licode classifies by `codexErrorInfo`, never by text. | Codex: field found (0.2); recorded provider error gives `8` |
| `130` | Licode-initiated interrupt from Ctrl+C or SIGTERM | Same | Verified mechanism |

**Rule:** a `subtype: "success"` with `is_error: true` is a failure (seen with `--bare`). Read `is_error`, `terminal_reason` and the error cause, not `subtype` alone.

## 4. Terminal and desktop, diffs, memory and retention

Phase 0 did not run the terminal and desktop together, so this section proposes how to build on the verified pieces.

- **0.1 and 0.2: separate sessions.** Each interface starts its own runtime process. Sessions are in memory, and the two interfaces share nothing beyond settings and trust decisions.
- **From 0.3: one session has one driver.**
  - A session lock (a file in `$XDG_RUNTIME_DIR/licode/` holding the driver's PID and interface) marks which interface drives.
  - Releasing control: interrupt any active turn, which cancels its approvals; stop the runtime process; save the record.
  - Continuing in the other interface resumes through the runtime session ID. Resume is Verified for Claude (E03) and for Codex in a new process (0.2 workflow).
  - Approvals always belong to the driving interface. The other interface can read the transcript and diffs but can't answer requests.
- **Diff baseline:** captured in `licode-core` before the first turn, as the plan specifies, and never by the runtime. From 0.3 it is saved with the session, so a resumed session in the other interface keeps the same baseline.
- **Memory limits:** per-file and total snapshot caps as in the plan. Each event's payload is capped too (0.1a keeps 64 KiB of tool output per `ToolResult` event and marks the rest truncated; the 1 MiB figure stays a proposal for the interactive clients), because Codex command output and Claude tool results are unbounded.
- **Redaction:** the shared redactor runs at the adapter boundary, before an event is stored, indexed, logged or shown in Developer mode. `spikes/lib/licode_spike.py` (`sanitize`) is the prototype for its rules: header and token patterns, account identifiers and home paths.
- **Temporary vs. saved sessions:**
  - **Claude:** pass `--no-session-persistence` for temporary/unsaved sessions. Verified live in 0.1a: no transcript is written, but Claude still creates an empty `~/.claude/projects/<folder>/memory/` directory. **Exception for saved sessions only:** `--no-session-persistence` is omitted (and resuming a saved session omits `--fork-session`) so Claude writes and resumes its own transcript under `~/.claude/projects/`.
  - **Codex:** start `ephemeral` threads for temporary/unsaved sessions. Verified to write no session file, and none of the probed conversation text appeared in its databases. Codex still writes logs and state databases into `CODEX_HOME`, so a temporary Codex session uses a throwaway `CODEX_HOME` under `$XDG_RUNTIME_DIR`, deleted when the session ends (Proposed). **Exception for saved sessions only:** `persistThread` is set, `ephemeral` is `false` on `thread/start` (omitted on `thread/resume`), and the `not_ephemeral` check is skipped so Codex persists and resumes its rollout under `~/.codex/sessions/`.
- **Runtime copies of saved history:**
  - Claude keeps its own transcripts under `~/.claude/projects/`, and Codex keeps them under its `CODEX_HOME`.
  - Resume needs these copies, so Licode can't avoid them for saved sessions.
  - **Delete session** and **Clear all history** must also delete the runtime copy for each session, or state clearly that they don't.

## 5. Terminal and delegation interfaces

### Terminal: line-oriented (Verified, E07)

Both prototypes passed every behavioral check, so the choice rests on cost and fit:

- **Line-oriented:** finished output stays in terminal scrollback, with no idle wakeups and no extra dependency. Stdin and `SIGWINCH` integrate with Qt's event loop as `QSocketNotifier`s.
- **FTXUI:** redraws a frame in place (5× the output for the same session), needs a 10 ms polling timer under Qt, and isn't packaged on Arch.

The 0.1b terminal builds on the prototype's structure. What it must add:

- UTF-8 and wide-character aware cursor movement and wrapping;
- history and multi-line input;
- bracketed paste;
- a pinned status line (project, runtime, model, mode);
- approval cards with the runtime's real choices;
- restoration on every signal, as the prototype does for `SIGTERM`, `SIGHUP`, `SIGQUIT`, `SIGSEGV` and `SIGABRT`.

An approval takes `y`/`n` immediately and keeps any typed draft (Verified behavior).

### Delegation (Verified, E08)

| Need | Interface | Runtimes |
|---|---|---|
| A parent asks Licode to run a task and gets a correlated result | **Private stdio MCP bridge**, given to that session only (`--mcp-config` with `--strict-mcp-config`; `thread/start.config.mcp_servers`) | Both, stable |
| Same, without a helper process | Claude in-process SDK MCP server (`initialize.sdkMcpServers`, `mcp_message`) | Claude, preferred there |
| Same, through host-registered tools | Codex `dynamicTools` / `item/tool/call` | Codex, **experimental API only**, so not used |
| A child session | A separate runtime process per child, cancelled with `interrupt` / `turn/interrupt` | Both |

Delegation tool calls go through the parent's normal approval path: Claude `can_use_tool`, Codex MCP-tool elicitation. The bridge binds each request to the parent session's ID and permissions. The bridge process doesn't receive `ACCESS_TOKEN` (Verified for Codex).

### Desktop app: Electron

**Decided 2026-12-16** (replaces "Qt 6 Widgets and KF6" for the desktop). The Claude desktop app is an Electron app (Electron 45.7, Chromium 156, with its interface as a web app in `resources/app.asar`), and Licode's desktop follows the same model.

- **Split.** `licode-desktop/` is an Electron app written in TypeScript. Its main process starts one `licode app-server` and speaks versioned JSON-RPC to it over stdio. Every rule that keeps a session safe stays in C++ (`licode-core`): trust and profile checks, the clean runtime environment, discovery, the restricted launch, approvals routing, redaction, diffs and the session record. The web UI only displays events and sends requests; it never starts a runtime, reads project files or holds a credential.
- **Protocol.** The app-server reuses the event schema `licode -p --output-format stream-json` already emits (`schema`, `seq`, `type`), adding a session ID per event. Requests cover sessions, turns, approval answers, interrupt, model and mode changes, diffs, trust and settings. Its tests replay the recorded fixtures through the fake `claude`, as the headless and terminal tests do.
- **Electron hardening.** `contextIsolation`, `sandbox` and no `nodeIntegration` in the renderer; a strict Content Security Policy; only the app's own bundled files are loaded (no remote content, navigation and new windows blocked, external links opened in the user's browser); one preload bridge exposing a fixed list of calls that the main process validates; no `webview`. Transcript Markdown and tool output are rendered as untrusted text, never as live HTML.
- **Platform.** Use Arch's `electron` package as the runtime rather than bundling Chromium. Run Wayland-native (`--ozone-platform=wayland`, as Claude desktop does) and follow the system light or dark preference.
- **Build and install.** npm builds the bundle; CMake drives it and installs a `licode-desktop` launcher. `lde/install.sh` must then provide Node.js, npm and `electron` and allow `npm ci` network access on a fresh machine. That change belongs in an `lde/` session.
- **Licenses.** Electron and the usual UI libraries are MIT or similar, compatible with GPL-3.0-or-later. Ship their notices with the bundle.
- **What this changes.**
  - The Qt Widgets prototype (`licode-desktop/` at `b2f9bd5`) is superseded. Logic in it that isn't UI moves into `licode-core` or the app-server.
  - The KF6 desktop pieces (KWallet via QtKeychain in 0.2, notifications in 0.3) move to the app-server or to Electron's own APIs.
  - The scouter glass chrome can't be reused.
- **Open checks** (before 0.1c is called done):
  1. Electron window behavior under KWin on Wayland: blur, transparency and the `liquidglass` effect.
  2. Process lifetime: the app-server and its runtimes stop when the window closes or Electron crashes. Covered by tests for a closed app, a killed server and a dead parent; an Electron crash on a live session is not yet checked.
  3. Start-up time and memory compared with the Qt prototype.
  4. Keyboard and screen-reader access in the web UI.

### Disabled or deferred

| Feature | Why | Unblock |
|---|---|---|
| Codex Sign in with ChatGPT, and any Codex launch with a credential in the environment plus trusted hooks | E06 fails: trusted hooks receive `ACCESS_TOKEN` | A hook environment control, or a credential path that never sits in the environment |
| Codex project hooks | Same, plus the per-hook trust key is undocumented | As above, plus a documented trust interface |
| Codex Open restricted with repository skills | Skills load untrusted with no switch | A switch, or an upstream change |
| Claude Trust project for projects with executable or routing entries | No selective loading. Project settings reload live and can redirect credentials. | The instruction-delivery check |
| Claude `--bare` | Fails with a subscription sign-in | API-key sign-in only, if ever needed |
| Codex Accept edits, Auto, Plan, Bypass | Implemented as described in Mode mapping | Verified with a local mock model; live reviewer decisions pending |
| Licode-managed `CODEX_HOME` | Only needed for Licode's own ChatGPT sign-in, which is blocked; 0.2 uses the user's home with a per-thread trust pin | With Sign in with ChatGPT |
| Importing "environments" | The term is ambiguous (Claude Code desktop environments, Codex cloud environments, environment settings) | The user's answer |
| Codex `dynamicTools` | Experimental API | Stable release |
| Runtime-native sub-agents (Claude Task, Codex `multi_agent_v1`) | They bypass Licode's supervision, approvals routing and usage accounting. Codex offers `multi_agent_v1` to the model by default. | Find a switch to turn them off, or surface them as children. Open. |

## 6. Proposed: Chat and Code, and context across providers

**Status: proposed 2026-12-19, not decided.** Discussed with the user; the shape below is agreed in outline, and the open points at the end need answers before it moves into a milestone.

### Two modes: Chat and Code

The desktop gets a Chat/Code switch at the top left of the window.

- **Chat** is for quick questions and conversations that aren't about a project. It has no folder, no file or shell tools, no project brief and no memory carried between chats. Chat history is kept in its own list, under the same storage and privacy rules as code sessions (0.3).
- **Code** works only inside a project environment, which the user creates first (see below). Everything Licode does today belongs here.
- The boundary is a safety line as much as a layout: nothing typed in Chat can reach files, and Code always starts from a trust decision.

**Running Chat before the native engine.** Through Claude Code or Codex, a chat runs in an empty temporary folder with tools turned off, and still carries the agent's large built-in system prompt, so each message costs more than on claude.ai or ChatGPT. With the 1.0 native engine Chat talks to the provider APIs and local models directly, which is cheaper and passes real message history. Whether Chat ships before 1.0 is open.

### Code environments

A project environment bundles what a code session needs, set up once through a first-run flow:

- folder or repository, with branch or worktree;
- trust state (restricted, or trusted with approved entries);
- default provider, model and permission mode;
- the project brief and memory (below);
- later: an environment profile, connectors, a remote or cloud host.

Setting up an environment can seed the project brief from existing `CLAUDE.md` or `AGENTS.md` files, only with the user's consent and through the trust rules.

### Shared project context in Code (cheap provider switching)

Switching provider inside a code session never replays the transcript. Instead:

1. **Project brief.** One short (about 1–2k tokens), user-editable brief per project (Git root or folder, plus branch or worktree): conventions, architecture notes, build and test commands, and decisions to keep. Every session in the project gets it as the same byte-stable prefix of its system prompt: Claude through `--append-system-prompt-file`, Codex through developer instructions. Identical bytes hit each provider's prompt cache after the first turn in a cache window. Delivering it uses the same mechanism as the open "instruction delivery for Trust project" check, which unblocks both.
2. **Handoff packet, computed by Licode at no model cost** from the canonical events: the goal, files changed with line counts from the Session diff (paths only, never contents), commands run with pass/fail, approvals and the current mode, and the user's last two or three messages verbatim. Typically 300–800 tokens. The new model re-reads files it needs with its own tools.
3. **Optional rolling notes:** a short state-of-work note updated at turn boundaries by a cheap model, so a switch carries the reasoning too and never depends on the outgoing provider (which may be out of quota). Off for temporary sessions.
4. **Depth chosen at switch time:** Light (brief + packet, the default), Notes (+ rolling notes), Full (transcript replay, rarely worth it).
5. **Within one provider**, Licode resumes the runtime's own session, which costs nothing extra; handoffs happen only across providers.

The brief and notes are stored by Licode (0600, redacted), never in `~/.claude` or `~/.codex`, and are viewable and editable in the side panel's Memory section. Temporary sessions write none of it. Usage events show what each switch cost.

### Switching model in a chat

Chats carry no project context, so a switch carries the conversation itself:

- **Only between turns.** A switch is never offered while an answer is streaming.
- **Always confirmed.** A dialog shows what carries over and its cost before anything is sent: "the whole chat (3.1k tokens)" or "a summary plus your last 3 messages (~700 tokens)". It notes when earlier details may be shortened, and which model writes the summary. Choices: **Switch**, **Switch and start fresh** (nothing carried) and **Cancel**.
- **Automatic choice, shown in the dialog and changeable there:** a chat under a threshold (about 4–8k tokens, to tune) is replayed verbatim; a longer one keeps its last few turns verbatim and replaces the rest with a summary.
- **Who summarises:** the outgoing model when it is available; otherwise, or when it is out of quota, a cheap model (Haiku, a GPT mini, later a local model). A rolling summary may be kept once a chat passes the threshold, so a switch is instant.
- **Through the runtimes**, the carried history arrives as one packed user message ("Earlier conversation: …"), because Claude Code and Codex accept no injected turns. With the native engine it is passed as real message history.

### Compact

**In Chat:** a **Compact** action shrinks a long chat without switching model. It reuses the switch's summary step: the last few messages stay verbatim and the rest becomes a summary, written by the current model or a cheap one. A preview shows the result and the tokens saved before anything changes. The chat list keeps the full original, so compacting changes only what is sent to the model from then on.

**In Code** the runtime owns the conversation, so Licode uses the runtime's own compaction where it is verified, and its handoff where it is not:

- **Runtime compaction.** Implemented in 0.2. Claude Code uses `/compact` over stream-json; Codex uses `thread/compact/start`. The desktop **Compact context** action and terminal `/compact` invoke the runtime between turns. Both runtime boundary messages produce a canonical `compaction` event (manual or auto, token counts where reported). Compaction runs as an interruptible turn; automatic boundary events preserve the ongoing turn. See [runtime evidence](capabilities.md#compaction-02).
- **Fresh session from a handoff.** When runtime compaction is unavailable or not wanted, Licode can start a new runtime session in the same environment, seeded with the project brief and the handoff packet. This costs no model tokens to produce: the same packet used to switch providers, used here to switch to a fresh context on the same model.
- **The Session diff and the transcript Licode shows are unaffected** by either: compaction changes only what the model keeps in context.

### Open points

1. Does Chat ship before 1.0 (through the runtimes, at their cost per message) or with the native engine?
2. The replay threshold and the number of verbatim turns kept, measured on real chats.

Decided 2026-12-19:

- **A chat can be turned into a code session:** the user attaches it to a project environment (or creates one), and the conversation carries over as a handoff through the same confirmed, previewed switch. From then on it is a code session with the environment's trust, tools and brief.
- **No Chat in the terminal:** `licode` stays code-only; Chat is a desktop feature.

## Open checks

### 0.1a implementation notes

- **Runtime environment** (`licode-core/runtimeenvironment.h`): probes and runs get the allowlist the Phase 0 evidence was recorded with (`spikes/lib/licode_spike.py`), so the verified isolation applies to the production launch. The one deliberate difference is `PATH`: the user's entries are kept, without empty, relative or project entries, because the runtime's tools need them. No credential or provider variable is preserved, so environment-based sign-in (API key, Bedrock, Vertex) and proxies don't work yet. Before this policy, live runs from a Claude Code host inherited its `ANTHROPIC_BASE_URL` and `CLAUDE_*` variables.
- **Results** must have `subtype` (string), `is_error` (boolean) and `permission_denials` (array), as every recorded result does; otherwise exit `1` (`invalid_result`) and denial reporting is incomplete.
- **Text deltas** past the redactor's 64 KiB hold limit (one line, or an unterminated private key block) are replaced by `[REDACTED]` and the rest of the span is withheld, never released in pieces. The final text and result are redacted whole.

- **Profile folders:** before Licode reads its own configuration or starts anything, `HOME`, every forwarded `XDG_*` folder and Licode's config folder must be absolute and resolve outside the project, following every symbolic link, dangling ones included. Otherwise exit `7` (`unsafe_runtime_environment`); `licode doctor` reads no configuration and runs no probe.
- **Home directory** comes from the password database, never `$HOME`, wherever it matters for trust: the project-root exclusion, the fallback search folders, the ancestor walk for ignored sources, and the runtime's `HOME` when none is set.
- **Project roots** for discovery are the launch folder and its Git root, but never the account's home or `/`: otherwise running in the home folder would reject `~/.local/bin`.
- **Ignored project sources:** the launch folder's `CLAUDE.md`, `CLAUDE.local.md`, `AGENTS.md`, `.claude/settings.json`; and, from the launch folder and every ancestor below the home folder, `CLAUDE.md`, `AGENTS.md`, `.mcp.json`, `.claude/settings.local.json` and `.claude/{rules,skills,commands,agents}`, which Claude still loads from the project when launched in a subfolder (E01).
- **Events (schema 1)** are a subset of the [event model](#event-model): `session_started`, `text`, `text_delta`, `tool_call`, `tool_result`, `approval_requested`, `approval_denied`, `approval_cancelled`, `usage`, `error`, `turn_completed`, `runtime_exited` and `raw`, each with `schema`, `seq` and `type`. A headless run is one turn of one session, so there is no `TurnStarted`, no `session_id`/`turn_id`/`source` envelope (the runtime session ID is in `session_started` and the result's `runtime`), and `ApprovalResolved` is always a denial (`approval_denied`). The full envelope arrives with the interactive clients.
- **Exit codes `3` and `8`** are never derived from a runtime result, for lack of evidence; such results exit `1`. `3` is used only for Licode's own `bypass` refusal.
- **A reported mode change** (`system/init` or a status `permissionMode` that differs from the requested one) stops the runtime at once and exits `6`.
- **Tests:** `tests/` runs a fake `claude` over the recorded E05 fixtures and the synthetic ones in `tests/fixtures/` (made by `make_synthetic.py`, each labelled synthetic). The suite passes with a temporary `HOME`.

### 0.1b implementation notes

- **Terminal** (`licode-cli/terminal/`, `interactive.cpp`): line-oriented as chosen in E07. Raw termios on Qt's event loop; stdin and a self-pipe for SIGINT, SIGTERM, SIGHUP, SIGWINCH, SIGTSTP and SIGCONT go through `QSocketNotifier`. Fatal signals (SIGQUIT, SIGSEGV, SIGBUS, SIGILL, SIGFPE, SIGABRT) restore the terminal with async-signal-safe writes and re-raise. Finished output goes to scrollback; the live area (partial streaming line, approval, input, inverse status line) is redrawn in place inside synchronized-output markers, at most width−1 columns per row, and a resize erases it counting rows the terminal re-wrapped. Widths are per grapheme cluster (wide CJK, emoji ZWJ sequences, flags and VS16 count 2; combining marks 0). Runtime text passes through `sanitizeForTerminal`, which shows control characters as visible symbols, so a runtime cannot move the cursor or change terminal modes.
- **Session** (`licode-core/claude/claudesession.cpp`): one long-lived `claude -p --input-format stream-json` process with the 0.1a restricted launch and `--include-partial-messages`; the prompt waits for a successful `initialize`, from whose response only `models` and `current_permission_mode` are read. Each turn's result is validated as in 0.1a; an invalid one stops the runtime. Approvals are answered with `allow` plus the original input (kept in memory only) or `deny`. A reported mode Licode did not choose stops the runtime (exit `6` before the first turn, otherwise an error with the terminal left open).
- **Mode changes** use `set_permission_mode` with Claude's mode names between turns, the only point verified. An approval's mode suggestion (`a`) and an approved plan's target mode are applied when the turn ends. After an approved `ExitPlanMode`, Claude may report `plan`, `default` or the target mode; anything else stops it. Rule suggestions that write Claude's settings files are shown as not offered. `updatedPermissions` in an allow is not used.
- **Interruption** sends `interrupt`, closes open approvals itself (Claude's later `control_cancel_request` is then ignored), and waits for the aborted result; with none within the grace period, or on a second Ctrl+C, the runtime is stopped.
- **Diffs** (`licode-core/diff/`): the Session baseline is captured before Claude starts. Git runs with `--no-optional-locks`, `core.fsmonitor=false`, `core.untrackedCache=false`, `core.hooksPath=/dev/null` and a clean environment, and only `ls-files`, `ls-tree`, `cat-file` and `rev-parse`. Licode hashes working files itself (SHA-1 or SHA-256 blob IDs), so filters, textconv and external diff never run. Both sides are redacted before a Myers line diff, capped at 4000 edits (beyond that the file is marked incomplete and its counts left out).

**Verified live** with Claude 2.1.346 and Haiku (scratch project): two turns in one session; a Write approved with `y` (file created) and one denied with `n` (Claude reported the denial); Ctrl+C mid-stream (aborted result, next prompt works); `/diff`, `/diff 1`, `/diff tree`; `/model` listing Claude's models. In Plan mode, `ExitPlanMode` approved with `a`: Claude reported `default`, continued and asked before a Bash command, and Licode set Accept edits when the turn ended. In Plan mode Claude also wrote its plan to `~/.claude/plans/` with Write **without** an approval request: plan text reaches disk outside Licode's control.

**Still needs live checks:** structured question responses in Claude and Codex, the Claude-side effect of `set_model` beyond the acknowledgement, a mode change requested mid-turn, Ctrl+C with an approval open against the real runtime (covered by synthetic fixtures only), and terminals other than the one the pty tests emulate (reflow on resize, synchronized output support).

### 0.1c implementation notes

- **App server** (`licode-cli/appserver.cpp`, [protocol](app-server.md)): one process per window, many sessions, each a `ClaudeSession` with the 0.1b launch. `session/start` calls the same `prepareClaudeLaunch` as `licode -p` and the terminal, so every refusal has the same kind and exit code. Approval options, mode titles and mode availability moved from the terminal into `licode-core/claude/claudechoices.*`, and diff views are serialised by `licode-core/diff/diffjson.*`, so both clients offer the same choices. Raw runtime lines are sent only in Developer mode. Runtimes and the server get `PR_SET_PDEATHSIG` (`licode-core/childprocess.*`).
- **Desktop** (`licode-desktop/`, TypeScript, esbuild): the main process starts `licode app-server` with Electron's own variables removed from its environment, validates every bridge call against a fixed schema (`src/main/validate.ts`) and allows `session/start` only for folders the user chose in the folder dialog or passed on the command line. The renderer loads from a private `licode://app/` scheme in an in-memory partition; every other request is cancelled. Profile data lives under `$XDG_RUNTIME_DIR/licode-desktop`, so nothing is kept between runs. Markdown is rendered by a small renderer that builds DOM nodes, never HTML strings. The light and dark themes follow the system.
- **Title bar** (`src/main/decoration.ts`, `src/renderer/titlebar.ts`): the window has no system frame. The main process reads `[org.kde.kdecoration2]` from `kwinrc` (button order, Button size, Aurorae theme), the title font from `kdeglobals` `[WM]`, and the theme's `<name>rc` (`[Layout]` and `[General]`, with Aurorae's defaults) and `close`, `minimize`, `maximize`, `restore` and `decoration` SVGs (at most 4 MiB each), with the theme's `-dark`/`-light` sibling for each colour scheme and LDE's LiquidGlass themes as the fallback. The renderer follows KWin's `aurorae.qml` and `AuroraeButton.qml`: buttons in `ButtonWidth × ButtonHeight` cells `ButtonSpacing` apart; the bar is 8 px taller than Aurorae's `TitleEdgeTop + max(TitleHeight, ButtonHeight) + TitleEdgeBottom`, with the buttons centred in it and the space above them also beside them at both ends (at least `TitleEdgeLeft`/`Right`; 12 px in a 40 px bar with LiquidGlass); each state element (`active-center`, `hover-center`, `pressed-center`, `inactive-center` and their `-inactive` forms, with Aurorae's fallbacks) stretched over its element bounds, hover per button; background `decoration-top` without its `PaddingTop` shadow over the `decoration-center` colour (inactive and maximized frames when present); caption between the groups in the theme's colours and alignment. Element bounds are measured on a canvas with everything forced opaque, as `QSvgRenderer::boundsOnElement` counts invisible frame rectangles, and over an area wider than the SVG's own size, because themes place parts outside it. Each part is shown through an `<img>` `data:` URL, so theme files never enter the document and never run script. Window controls go through a fixed bridge call (`close`, `minimize`, `toggleMaximize`). Dragging uses `app-region: drag`. On the development machine `kwinrc` names no theme (the library is `org.kde.kwin.aurorae.v2` with no `theme` key), so the LiquidGlass fallback is what shows there. The title bar also holds the app's own tools (sidebar toggle, session name, session actions, New chat and Controls) between the button groups, placed from CSS variables the title bar sets (`--tb-start`, `--tb-end`).
- **Colours, fonts, appearance**: the main process reads a KDE colour scheme for each mode (the `ColorScheme` of `kdeglobals` `[KDE] DefaultDarkLookAndFeel`/`DefaultLightLookAndFeel` packages' `contents/defaults`, else `[General] ColorScheme` and its `Dark`/`Light` sibling by name, else `kdeglobals`' own `[Colors:*]` for its mode) and maps it to CSS variables: View background, Window background (side panels), Button background, Selection, View foregrounds (text, inactive, link, negative, neutral, positive). Borders and hovers are mixed from these in CSS. The renderer applies the palette for `prefers-color-scheme` and re-applies on change. `settings.json` `desktopAppearance` (`system`, default; `light`; `dark`) sets Electron's `nativeTheme.themeSource`, which drives that media query, the Aurorae variant and the palette together. Font lists: SF Pro Text / SF Pro Display / SF Mono first, then KDE's general, title and fixed fonts as the system font, then `system-ui`/`ui-monospace` and common clean fonts.
- **Layout** (after Open WebUI's chat, reimplemented: no Open WebUI code, assets or branding; its license adds a branding clause, so nothing of it is vendored into this GPL project): sidebar 245 px, resizable 220–480 px and kept in `localStorage` (New chat, Open project…, Search, sessions grouped by folder with chats last, a Settings menu at the bottom); a centred column up to 880 px with user bubbles (24 px radius), one answer block per turn (model icon and name, text, tool lines that open to input and result, Copy with time and tokens), code blocks with a language and Copy header, approval card and composer (24 px radius, mode pill, round send/stop); the Controls panel on the right, hidden until toggled. An empty chat centres the greeting and composer until the first message; the welcome screen's composer starts a private chat with the typed prompt (sent once the session is idle). The composer holds model and reasoning effort dropdowns beside Send. The title bar holds the session name where the column starts, and the session's actions, New chat and Controls on the right. Copy uses a bridge call (`copyText`, at most 1 MiB, Electron's `clipboard` in the main process), because clipboard permissions are denied. The app allows microphone access only in its main frame for local dictation.
- **Model icons** (`src/renderer/modelicons.ts`): SVGs from Lobe Icons (`@lobehub/icons-static-svg`, MIT, pinned in `package-lock.json`), bundled by esbuild as `data:` URLs and shown only through `<img>`, like the theme parts. Claude models get Claude's icon, Claude Code its own; Gemini and OpenAI/Codex icons are mapped for later runtimes. The MIT notice is `licode-desktop/third-party/lobe-icons.LICENSE`, copied next to the bundle.
- **Electron** comes from Arch: `electron` if installed, else the newest `/usr/bin/electronNN`; the launcher records the path at build time, so a removed Electron version needs a rebuild. `npm ci --ignore-scripts` fetches the build tools and the Lobe Icons SVG package; only the four icons `modelicons.ts` imports ship in the bundle.
- **E18 tests**: see [REVIEW.md](REVIEW.md). They use `--ozone-platform=headless`, so they say nothing about Wayland or KWin.
- **Session panel** (`licode-core/sessioncontext.*`, `context/*` in the [protocol](app-server.md), `renderDetails` in `src/renderer/app.ts`): replaces the Controls panel with Environment, Instructions, Memory, Connectors and Outputs, followed by the old controls. The core lists files and reads them; the renderer names files only by the ids the server hands out, and the server looks each id up in a fresh listing before reading or writing, so no path from the window is ever opened. Writes need the SHA-256 the file was read with, go through `QSaveFile` with the old permissions, and refuse symbolic links and folders that resolve elsewhere; redacted, non-UTF-8 and over-512-KiB files are read-only. The user and memory files are read from the runtime's `HOME`, not the password database's, because that is what Claude Code reads. Memory is keyed like Claude Code (non-alphanumerics to `-`, a linked worktree under its main work tree). The branch comes from `HEAD`, watched with `QFileSystemWatcher` (its folder too, since git renames `HEAD` into place); changes arrive as `session/contextChanged`. MCP servers are listed by name and transport only. Status words: project files *inactive* under the restricted launch, user files and memory *unverified* until open check 2 below, every MCP server *inactive* (`--strict-mcp-config`). Nothing in the panel changes trust or the launch.

**Still needs live checks:** a turn, an approval and an interrupt in the window against Claude 2.1.346 (the sign-in on the development machine had expired; the app-server did start Claude and read its models), the four open checks above, `licode --desktop` from a terminal, the window's `app_id` matching `org.kde.licode.desktop` in the task manager, and the frameless window under KWin: moving by the title bar, resizing from the edges, double-click to maximize, shadow and rounded corners.

### 0.2 implementation notes

**Codex adapter** (`licode-core/codex/`): `codex app-server` over stdio, one process per session, `CodexSession` deriving from the runtime-neutral `AgentSession` (`licode-core/agentsession.h`) that `ClaudeSession` also implements, so the terminal, `licode -p`, the app server and the desktop drive both the same way and get the same canonical events.

- **Versions:** `codex --version` from `/` with the clean environment; 0.177.4 and 0.178.0 are verified; newer patches in either minor run marked not verified, and other versions exit `5` (`unverified_version`), as for Claude. Method and field names come from `codexprotocol.h`, which the tests check against both pinned schemas.
- **Start:** `initialize` (client `licode`) → `initialized` → `model/list` → `skills/extraRoots/set` → `thread/start` (or `thread/fork`, or `thread/resume` for a saved session) → `turn/start`, all handshakes 30 s (exit `5`). `thread/start` always sends `cwd`, `sandbox: "read-only"`, `approvalsReviewer: "user"`, `ephemeral: !persistThread` (true for all temporary sessions; omitted on `thread/resume`) and `config: {shell_environment_policy.exclude: ["ACCESS_TOKEN"], project_doc_max_bytes: 0, projects.<root>.trust_level: "untrusted", ...}`. A reply that is not ephemeral (exit `5`, skipped only when `persistThread` is set for a saved session) or whose sandbox is not `readOnly` (exit `6`) stops the runtime before any turn. Writes are granted per turn only, never at `thread/start`.
- **Modes:** all five modes are exposed using per-turn overrides. All five completed turns with the local mock model on 0.178.0. Project writes succeeded in Accept edits, Auto and Bypass and were blocked in Plan. Live reviewer decisions remain unverified.
- **Approvals:** command and file-change requests and MCP tool elicitations (`_meta.codex_approval_kind: mcp_tool_call`) become approval cards offering only Allow and Deny. User input requests (`item/tool/requestUserInput`) become question cards, as Claude's `AskUserQuestion` does; options with `isOther: false` accept only the listed options, and a malformed request can only be skipped. Every other server request (dynamic tools, permissions, token refresh, attestation) is declined or answered "method not found". Headless runs and requests outside a turn are declined at once. Interrupt closes the open approvals itself (Codex sends no `serverRequest/resolved`) and sends `turn/interrupt`; no answer within 10 s stops the runtime.
- **Events:** agent messages → `text`/`text_delta` (through the stream redactor); commands, file changes, MCP calls and web searches → `tool_call`/`tool_result` (output capped at 64 KiB); reasoning and the echoed user message are dropped; usage at turn end with `cost_source: "not reported by Codex"`.
- **Models and effort** are checked against `model/list` (hidden models and unknown efforts dropped) and apply from the next `turn/start`. `--model codex:<id>` and `--runtime codex` choose the runtime; in the desktop, picking the other runtime's model starts a new chat, because a session has one runtime.
- **Repository skills** (`.codex/skills`, `.agents/skills` from the launch folder up to the Git root) load in untrusted folders with no switch, so a Codex launch in such a project is refused with exit `7` (`restricted_unavailable`). Project hooks stay off (E06 still fails on 0.178.0).

**Codex's own login, and what it implies.** Licode has no ChatGPT sign-in of its own yet (blocked by E06). Codex therefore runs with the user's existing Codex login, as the Phase 0 spikes did against a synthetic home. Checked before building it (`spikes/codex/user_home.py`, [capabilities](capabilities.md#the-users-own-codex_home)):

- Codex runs with the user's own `~/.codex` (Licode never forwards `CODEX_HOME`, `OPENAI_*`, `ACCESS_TOKEN` or `RUST_LOG`; `licode doctor` lists them as not passed). Licode never reads, copies or writes `auth.json`, and never writes `~/.codex` itself.
- **The Codex process does write there:** its logs and state databases (`logs_*.sqlite`, `state_*.sqlite` and related), `installation_id`, `.tmp`, and `skills/.system` on first run. `licode doctor` and the desktop's runtime check start `codex app-server` for `account/read` and `model/list`, so they write these too. Temporary threads are ephemeral, so no session file, history line or rollout is written (Verified live: `~/.codex/sessions` and `session_index.jsonl` unchanged); saved sessions are the exception and persist a rollout under `~/.codex/sessions/` so they can be resumed.
- **The user's `config.toml` applies** (model defaults, their own MCP servers, profiles), except trust: the user's `[projects."<path>"]` trust would load project config, MCP servers and hooks in Licode's restricted launch, so Licode pins `trust_level = "untrusted"` per thread for the project root and every trusted ancestor of it (Verified; `config.toml` unchanged).
- `auth.json` stays readable to commands Codex runs in its read-only sandbox, exactly as in plain Codex. The token never sits in the environment, so the `ACCESS_TOKEN` exclusion is defence in depth here.
- Usage counts against the user's own ChatGPT plan, and Codex reports no cost.

**Import of existing Claude Code and Codex data** (`licode-core/import/runtimestores.*`, `licode import`, app-server `import/list` and `import/read`, the desktop's History section):

- **Sources:** Claude transcripts `~/.claude/projects/*/*.jsonl`; Codex rollouts `~/.codex/sessions/**/rollout-*.jsonl` plus titles from `session_index.jsonl`; user skills in `~/.claude/skills`, `~/.codex/skills` and `~/.agents/skills`. Projects are the folders those sessions ran in. Licode does not read `~/.claude.json`, `~/.claude/settings*.json`, `auth.json`, `config.toml` (except the trust headers above) or any credential store.
- **Read only, untrusted:** files are opened read-only, symbolic links are not followed, lines and files are capped, and only the record types Licode shows are parsed (Claude `user`, `assistant`, `custom-title`, `summary`; Codex `session_meta`, `turn_context`, `response_item` messages and tool calls). Thinking and reasoning are never read; Claude's `api-request*` lines (which carry a credential and an account) are dropped unread; sidechains, meta and wrapper text and Codex's injected context are skipped. Text loses control and bidi characters and passes the redactor before display, in every client. Tests check that no store file changes.
- **Resume** runs in the matching runtime, restricted as any launch: Claude `--resume <id> --fork-session`, Codex `thread/fork` with `ephemeral: true`, so the original session is never changed. The folder's project skills, hooks, MCP servers and settings stay inactive under the same trust rules.
- **User skills:** Claude loads `~/.claude/skills` itself (`--setting-sources user`). Codex loads its own `~/.codex/skills` and `~/.agents/skills`; Licode also passes `~/.claude/skills` as an extra root. That root is listed by `skills/list`, but whether the model is offered it is open (it was not seen in the mock request).
- **Environments** are not imported: what they should mean is still to be decided.
- **Performance:** listing reads only headers and is cached per file (size and modification time); a cold listing of about 500 MB of Claude transcripts takes about 2.4 s.

**Still needs live checks:** a Codex approval, interrupt and model change against the real model (only one live turn was run); resume of a real Codex session and of a Claude session (Claude 2.1.353 is installed and untested, so Licode refuses it); the desktop picker and History with real stores.

### Open before the 0.1 release (Claude)

Every Claude version besides 2.1.346, the headless Auto and Bypass guarantees, and:

1. **Instruction delivery for Trust project:** do project instruction files, rules and skills reach Claude under `--setting-sources user` through `--append-system-prompt-file`, with nothing executable loading? Check also how skills could be supplied.
2. **Personal `CLAUDE.md` under `--setting-sources user`.** This needs a user-level canary file that the user agrees to add and remove. The same check should cover Claude Code's auto memory (`~/.claude/projects/<folder>/memory/`); until then the session panel shows both as *Unverified*.
3. ~~Login status~~: resolved in 0.1a (see section 3).
4. ~~Temporary sessions~~: resolved in 0.1a; only an empty `memory/` folder is created.
5. **Invalid `--settings` JSON** is silently ignored (per `--help`), so Licode must validate its generated file before launch. Confirm the behavior.
6. **A terminal permission failure** to anchor exit code `3`, and a blocked action in Auto.
7. **Fork** (`--fork-session`). 0.2 uses it to resume imported sessions; covered by the fake runtime only.
8. **Plan files:** Claude writes plans to `~/.claude/plans/` without asking (seen in 0.1b). Find a launch option that keeps them in memory, or disclose it.

### Before 0.2 (Codex)

Status after the 0.2 adapter (2026-12-19):

1. **Live config change mid-session** (E03). Open.
2. **Permission mode verification:** exercise new Accept edits, Plan, Auto and Bypass mappings against a live model, including denial and transitions between modes.
3. **Denial reporting under `approvalPolicy: never`.** Open: headless Codex output keeps `denials_complete: false`.
4. ~~**The provider and auth error classification field**~~: closed. `turn.error.codexErrorInfo` (0.178.0 schema) maps `unauthorized` to `4` and provider-side kinds to `8`. `4` is not yet observed.
5. **File-change approvals** (`apply_patch`). Open: the adapter handles `item/fileChange/requestApproval`, but no run produced one.
6. **A switch for `multi_agent_v1`.** Open.
7. **E06 rerun** after any change in how hooks receive their environment. Rerun on 0.178.0: still fails. Live ChatGPT sign-in waits for it.
8. **Compaction, manual and automatic, in both runtimes** (manual verified; automatic boundary handling tested with fixtures, full-limit live trigger open): Claude's `/compact` over stream-json and its auto-compact; Codex's `thread/compact/start` and its automatic compaction. Record the events and boundary each emits, that sessions keep their mode, approvals, model and diff afterwards, that nothing is written outside the session, and failure and interrupt behaviour. See PLAN.md Phase 2.
9. **Codex extra skill roots:** does the model get skills set through `skills/extraRoots/set` (seen in `skills/list`, not in the request)?
10. **Untested Codex and Claude versions:** each new release needs its schema pinned and the spikes rerun before Licode marks it verified. Claude 2.1.353 runs marked not verified.
