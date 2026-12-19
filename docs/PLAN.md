# Licode: a portable coding harness native to LDE

## Product direction

Licode is an LDE desktop app and interactive terminal coding agent with a headless mode for coding with Claude, Codex/OpenAI, Gemini, OpenRouter, and local models. Its long-term center is Licode's own portable harness: Licode owns the session record, tools, permission modes, and extensibility.

The first releases run the installed Claude Code and Codex binaries. Claude Code manages its own sign-in. Licode uses the official open-source Sign in with ChatGPT flow for Codex and leaves both CLIs' credential stores untouched. In 1.0 the native engine adds direct Gemini and OpenRouter access and can run entirely with a local model. Expose adapter features only when verified for the runtime and version.

- Product: **Licode**
- Executables: `licode` (interactive and headless CLI) and `licode-desktop` (GUI)
- Repository: `liquid-de/licode`, `~/liquid-de/licode`, branch `main`
- Run `licode` for interactive work, `licode -p "…"` for automation or `licode-desktop` for the Electron desktop app ([decision](design.md#desktop-app-electron)).

A parent session can plan work and spawn child sessions using different models, providers and runtimes. For example, an Astra session can delegate two independent tasks to Claude Opus agents and review their results in the original conversation. Throughout this plan, Astra is an illustrative name for the user's chosen planning model. Its provider, runtime and model ID come from the active connection.

## Repository layout

Keep the two products in distinct top-level folders, with shared agent behavior in a common library so the products do not fork session, permission, or backend logic:

```text
licode/
  licode-core/       shared events, sessions, capabilities, permissions, backends, storage
    orchestration/   parent and child sessions, task dispatch, context and results
  licode-cli/        interactive terminal UI, headless output and `licode app-server` for `licode`
  licode-desktop/    Electron `licode-desktop` app (TypeScript): main process, preload and web UI
  protocol/          pinned backend protocol schemas and fixtures
  tests/             shared/core and product-level tests
  data/              desktop metadata, icons, and model catalog
  docs/
```

The root CMake project builds the C++ side: `licode-core` and `licode-cli`, which links the core with `QCoreApplication`. The desktop is an Electron app in `licode-desktop/`, built with npm and the distribution's `electron` package; CMake drives that build and installs the bundle with a `licode-desktop` launcher, as a separate install target. The desktop holds no agent logic: its main process starts `licode app-server` and talks to it over a private stdio JSON-RPC connection, so sessions, trust, permissions, redaction, discovery and the runtime environment stay in `licode-core`, shared with the terminal. The CLI command remains `licode`; the desktop executable is `licode-desktop`.

Use **GPL-3.0-or-later** for Licode's core, CLI and desktop. Include the GPLv3 text in the root `LICENSE`, declare the license choice in the README and source headers, and preserve third-party licenses and notices, including those for reused LDE code. The README lists the current milestone, supported runtimes and known limitations.

## Milestones

| Version | Delivers | Explicitly deferred |
|---|---|---|
| **0.1 Claude client** | Desktop, interactive terminal and headless mode using Claude Code, saved project trust, streaming, approvals, interruption and diffs | Other runtimes, session history after restart, Licode-owned tools |
| **0.2 Claude + Codex client** | Codex app-server, Sign in with ChatGPT, KWallet, version checks, model and login status | Saved sessions and Licode-owned tools |
| **0.3 Projects** | Shared desktop and terminal history, projects, resume/fork, worktrees, linked handoff | Licode-owned agent loop |
| **1.0 Licode engine core** | Native loop, Gemini API, OpenRouter, offline local models via Ollama and LM Studio, coding tools and permissions | Dedicated provider protocols and extensions |
| **1.1 proposed** | Parent agents delegate tasks to child sessions across providers, collect results and review changes | Recursive delegation |
| **Other 1.x releases** | Native provider adapters and extensions, each introduced with its own capability and security checks | Feature parity with every external harness |

## Phase 0: protocol spikes and design decisions

Before building the desktop and terminal interfaces, make small scripts against the installed Claude Code 2.1.346 and Codex 0.177.4 binaries. Verify streaming, approval callbacks, interrupt, model and permission changes, resume/fork, headless output, authentication status, and whether project settings can be kept inactive for an untrusted folder. Capture exact command lines, sample messages, version, and unsupported cases.

For Claude, exercise the actual `-p` invocation under subscription sign-in. Start restricted-mode checks with `--setting-sources user` and verify whether `--strict-mcp-config` with an explicit `--mcp-config` and `--settings` are needed. Check `--safe-mode` as a broader fallback and record which user customizations it disables. Check `--bare` separately, including authentication and any settings still loaded. For Codex, check project `.codex/` configuration and `AGENTS.md`. Cover inherited files, restricted launch, individual approvals and changes during a running session.

Verify Claude's prompt routing for Manual, Accept edits, Auto and Plan where available. In interactive sessions test `--permission-prompts host` with the SDK control channel or `--permission-prompt-tool stdio`. Confirm that a request reaches Licode and that both acceptance and denial reach Claude. For headless runs verify `--permission-prompts none` immediately denies remaining prompts while preserving the selected mode. Capture structured success, denied calls, plan delivery, cancellation and terminal failure. Verify `--no-session-persistence` for temporary sessions.

Use a synthetic credential to check Codex process isolation before any live sign-in. Verify that shell commands, tools, hooks and MCP servers cannot inherit the token even when project settings change. Record which controls enforce this per version. Check parent delegation and child execution capabilities separately, including tool registration or an internal MCP bridge.

Evaluate FTXUI against a small line-oriented terminal prototype. Compare input preservation during streaming, resizing, inline approvals, Ctrl+C and terminal restoration. Record the choice in `docs/design.md` and keep the CLI independent of Qt Widgets.

For Codex, generate and retain the app-server schema under `protocol/codex/<tested-version>/`. The generated schema must be treated as version-specific. For Claude, retain representative stream-json and control-protocol fixtures. Write:

- `docs/capabilities.md`: supported capabilities by runtime and tested version.
- `docs/design.md` covers canonical events, permission modes and mappings, project trust, session records, diffs, usage and transcript retention. Document how each adapter preserves the selected mode, maps outcomes to the headless exit codes below and handles its own history during temporary sessions. Cover interactive terminal input, interruption, approvals and the session handoff between terminal and desktop.

Before 0.1 ships, include the root license and review Anthropic's Commercial Terms for the product integration and the applicable Consumer Terms for individual subscriptions. Check trademark and logo rules, preserve the unmodified binary and all built-in authentication methods, and document who authenticates and pays for usage. Before 0.2 ships, verify OpenAI registration, eligibility, token renewal and sign-out. Record findings and limitations in the release documentation.

**Phase 0 exit gate.** Verify each capability or mark it unsupported. Demonstrate the 0.1 and 0.2 workflows with the Claude and Codex process-control spikes. Review `docs/design.md` with the user before phase 1.

## Provider setup and diagnostics

| Release | Provider | Connection |
|---|---|---|
| 0.1 | Claude Code | User signs in through the unmodified official binary with their chosen supported authentication method. |
| 0.2 | Codex | Licode registers its own open-source OAuth client for eligible ChatGPT plan usage through Codex app-server. |
| 1.0 | Google Gemini | Use a Gemini API key directly with Google's OpenAI-compatible endpoint. |
| 1.0 | OpenRouter | Use an OpenRouter API key and a selected model. |
| 1.0 | Ollama, LM Studio and compatible local servers | Connect to a user-selected endpoint with a locally installed model. Credentials are optional for servers that allow anonymous access. |
| 1.x | Anthropic Messages, OpenAI Responses and the native Gemini API | Use the corresponding provider's API key for dedicated protocol support. |

**Executable discovery.** Both products resolve `claude` and `codex` through `licode-core/` before invoking even a version or login check. Prefer an explicit absolute path from user settings. Otherwise search a filtered `PATH` using `QStandardPaths::findExecutable()`, then `~/.local/bin`, `~/.npm-global/bin`, `/usr/local/bin` and `/usr/bin` in order. Skip empty and relative entries. Exclude directories and binaries inside the project root, checking both the original and symlink-resolved paths. Apply the same exclusions to overrides. Reject project-supplied overrides and report an invalid user override so the user can correct or clear it. A missing backend disables only that backend.

**Settings → Providers** shows each provider's status, executable path and version or endpoint URL, authentication state and available models. Offer path or URL overrides, a connection check and setup guidance. Share these settings with the CLI. `licode doctor` reports discovery results, versions, compatibility, authentication status and configuration problems with secrets redacted. It works before sign-in and without an active project.

`licode doctor` exits with `0` when diagnostics complete with at least one usable backend and no critical configuration error, `1` for a failed diagnostic run, critical configuration error or no usable backend, and `2` for invalid arguments. Missing optional backends appear as individual findings.

**Credentials.** Preserve Claude Code's built-in login choices and let the user authenticate directly with Anthropic. Keep Claude subscription access within that binary. From 0.2, store Licode's own OAuth credentials and subsequent provider keys in KWallet via QtKeychain. Scope each credential to its provider and endpoint. Keep secrets out of command arguments, project files, diagnostics and tool environments. A locked wallet affects only connections that need stored credentials. The Codex adapter passes `ACCESS_TOKEN` only to its app-server process via a dedicated environment. Pin the downstream environment and provider destination outside project control. Disable this authentication path if the runtime cannot prevent credentials from reaching tools, shells, hooks or MCP servers.

See [Anthropic's integration conditions](https://code.claude.com/docs/en/legal-and-compliance), [OpenAI's sign-in options](https://developers.openai.com/siwc/quickstart) and [Codex app-server authentication](https://developers.openai.com/siwc/token-sharing-open-source/codex-app-server).

## Core design rules

### Licode owns the canonical record

Define a versioned Licode event schema for user messages, text deltas, tool calls/results, approval requests, usage, errors, and turn completion. Accept a `ReasoningSummary` only when a runtime explicitly supplies a user-facing summary. Exclude private model reasoning from history and diagnostics.

Route unknown runtime messages to `RawEvent` for Developer mode inspection. Include the runtime name, version and sanitized payload. Keep raw payloads out of normal session history and search. Persist parser and event-schema versions with saved sessions so future releases can migrate or display old logs.

Each backend declares capabilities such as streaming input, interrupt, model change, permission-mode change, per-tool approval, resume/fork, MCP injection, reported token usage, and reported cost. The UI disables unsupported controls and explains why. It never simulates a backend feature.

### Licode owns the permission mode definitions

Licode defines what each permission mode guarantees. The desktop and CLI share those definitions through `licode-core/`, and the initial interface uses Claude Code's mode names.

- **Auto:** the runtime assesses lower-risk actions, allows those it judges safe, and blocks riskier actions. In Claude a classifier model does the review, and some actions still prompt (explicit ask rules, protected paths, certain removals), so approval cards remain active in Auto.
- **Manual:** ask before edits and most commands.
- **Accept edits:** allow project-file edits and the runtime's documented routine filesystem actions without asking; retain approval for other commands.
- **Plan:** explore and present a plan before editing; treat as read-only while planning.
- **Bypass permissions:** a separate, opt-in mode, not a normal picker default. Add an **Allow bypass permissions** setting that is off by default. When enabled, show this mode only for runtimes where bypass behavior is supported and explain the execution boundary.

Adapters delegate to the runtime's implementation when it satisfies Licode's definition. Phase 0 documents the verified mappings, including Codex's approval policy and sandbox combination. A mode is available only when the runtime can meet its guarantees. Explain any limits due to runtime version, account, provider, or administrator settings. Approval cards reflect the choices and decision source reported by the runtime.

Licode's native engine implements the same definitions for its own tools. Native Auto remains unavailable until Licode defines its reviewer, review policy, and behavior when review fails or is unavailable.

Licode always passes the selected mode explicitly. Since Claude Code 2.1.302, `claude -p` and Agent SDK runs start in Manual (`default`) when no permission mode is configured. Claude's `dontAsk` is a distinct mode. Keep it out of the desktop picker and preserve the user's selected mode during unattended runs. See [Claude's startup defaults](https://code.claude.com/docs/en/permission-modes) and [permission settings](https://code.claude.com/docs/en/permissions).

The native engine has its own documented rule format. A later importer accepts only a documented subset of Claude-style rules (`Tool`, Bash prefix rules in both the documented `Bash(npm run test *)` form and the equivalent `Bash(npm run test:*)` form, with Claude's word-boundary semantics, and path globs for Read/Edit). Unsupported rules are reported and ignored, never guessed. Permission approval is not described as an OS sandbox; document the actual filesystem and shell execution boundary.

### Interactive terminal

Running `licode` in a terminal opens a conversation in the current folder. Show the project, runtime, model and permission mode. Keep the prompt available for follow-up turns after each response. The terminal runs independently of the desktop app and uses the same `licode-core/` session, trust checks, permissions and tool events.

| Invocation | Behavior |
|---|---|
| `licode` | Start an interactive session in the current directory. |
| `licode ~/my-project` | Open an existing directory as the project. |
| `licode "Fix the sidebar"` | Send the initial prompt after trust checks and keep the session open. |
| `licode -C ~/my-project "Fix the sidebar"` | Select a project explicitly and supply a prompt. |
| `licode --model <model>` | Start with the requested model when supported. |
| `licode --resume` or `licode --resume <id>` | From 0.3, select a saved session or reopen one by ID. |
| `licode --desktop` | Launch `licode-desktop` for the selected project. |
| `licode --help` | Print usage and exit. |
| `licode doctor` | Diagnose provider setup and exit. |

Parse options before interpreting positional text. The value of `-p` is always a prompt. For interactive use, resolve a reserved subcommand first, then an explicit `-C` directory, then an existing directory, then a natural-language prompt. With `-C`, the remaining argument is a prompt. Use `licode -C ./doctor` for a folder named `doctor`. An invalid `-C` directory or missing path beginning with `/`, `./`, `../` or `~/` returns `2` before agent launch. If an interactive invocation lacks a terminal, print guidance to use `-p` on stderr and exit with code `2`.

Stream assistant text and tool progress while preserving input. Show pending approvals inline with the proposed action and the choices the runtime supports. Ctrl+C interrupts an active turn and returns to the prompt. Cancel any pending approval for that turn. Restore terminal settings on exit.

- **0.1** supports `/help`, `/model` (where supported), `/permissions`, `/plan`, `/diff`, `/clear` and `/exit`. `/clear` starts a fresh conversation and preserves saved history. `/diff` opens the Session view with access to Working tree.
- **0.2** adds `/cost` for available usage figures and improved terminal rendering.
- **0.3** adds `/resume` and shared saved sessions. Either interface can inspect the transcript and diffs. Only one interface drives a session at a time. Release control before continuing in the other interface, reusing the existing session and diff baseline.
- **1.0** brings the native engine to the terminal and adds richer input editing and transcript navigation.

### Headless CLI behavior

`licode -p "…"` defaults to **Manual** on every invocation, including resume. Pass `--permission-mode` to select another mode. In every mode, immediately deny any approval request that still requires a person. Headless runs never wait for a dialog or terminal response. If the adapter cannot preserve the requested mode during unattended use, reject the run before starting work.

| `--permission-mode` | Behavior |
|---|---|
| `manual` (default) | Run actions already permitted by the active rules and runtime. |
| `accept-edits` | Automatically accept project edits and permitted routine filesystem operations. |
| `auto` | Let the supported runtime reviewer decide which actions can proceed. |
| `plan` | Explore the project and produce a plan without editing project files. |
| `bypass` | Skip ordinary approval prompts within the runtime's remaining restrictions. |

Bypass requires **Allow bypass permissions** in the user's Licode settings and an explicit `--permission-mode bypass` on this invocation. Project configuration and prior sessions cannot grant it. Project trust checks always apply.

`--output-format` selects `text` (default, human-readable response), `json` (one structured final result) or `stream-json` (one JSON event per line as work progresses). Reserve stdout for the selected format. Send diagnostics to stderr.

Map the runtime's structured terminal outcome to the exit codes below. Use the specific cause of failure when reported. A denied tool call alone never determines the exit code. Include every reported denial in a redacted `denials` array in JSON and emit corresponding events in stream JSON, including on successful runs. Mark incomplete denial reporting when the runtime lacks visibility. Never infer completion from assistant prose.

For Plan mode, a successfully delivered plan ends the task. Return `0` when a structured result confirms plan delivery and only the subsequent request to begin implementation was denied. Stay in Plan mode. Preserve any independent cancellation or failure.

| Exit code | Outcome |
|---|---|
| `0` | Structured success, including recovery after a denied action or successful plan delivery |
| `1` | Unclassified failure or missing terminal result |
| `2` | Invalid arguments, including unknown flag values |
| `3` | Explicit terminal permission failure or missing Bypass opt-in |
| `4` | Authentication failed |
| `5` | Backend unavailable or incompatible |
| `6` | Backend cannot support the requested permission mode |
| `7` | Project trust requirements unmet |
| `8` | Provider or network error |
| `130` | Interrupted by Ctrl+C |

### Project trust before agent startup

`licode-core/` checks trust before either product starts or resumes an agent in a project. This includes the desktop's use of `claude -p`, which can run project hooks and connect MCP servers before the user sees an approval card. Tool permission modes, including Bypass, cannot override project trust. Licode leaves any runtime trust prompts to the user.

For an unfamiliar folder, both interactive interfaces show its resolved path and list detected project configuration before launching the runtime. Inspect `CLAUDE.md`, `CLAUDE.local.md`, `AGENTS.md`, project settings and permission rules, `.codex/`, `.mcp.json`, hooks, skills, custom commands, subagents and plugins without executing them. Include ancestor files up to each runtime's discovery boundary, inherited settings and nested sources loaded as the agent enters subdirectories. Show each source path and distinguish project entries from user and managed settings. Offer three choices.

- **Cancel** leaves the agent stopped.
- **Open restricted** allows chat while suppressing project and inherited workspace configuration, including automatic instructions. Preserve personal configuration where isolation is verified. Explain any broader fallback that disables personal customizations. Disable this choice if the adapter cannot enforce the boundary.
- **Trust project** enables project instructions and ordinary settings, rules and skills. Require separate approval for each hook, MCP server, command or credential helper, notification command, environment override, provider URL change and other executable or routing entry, including entries inside skills or plugins. Show the source and effective action with secrets masked. Project settings cannot override Licode's credential isolation or grant Bypass.

Starting in 0.1, save trust per resolved project root. Bind each approval to the source, entry and effective definition. Revoking trust clears associated approvals. Recheck before launch, resume and activation of changed or newly discovered configuration. Invalidate changed entries and require fresh approval. Prevent unapproved changes taking effect by using controlled configuration or disabling runtime reload. A file watcher alone can react too late. Block launch or stop the affected runtime if the boundary cannot be maintained.

The headless CLI uses the same saved decisions. For an untrusted folder, `licode -p` uses restricted startup when verified. If the selected runtime cannot enforce the required restrictions, exit before launch with code `7` and a clear diagnostic on stderr.

### Session and handoff behavior

At 0.3, a saved session stores Licode's event log, runtime and runtime version, runtime session ID, models used, project/worktree, and schema version. Resume uses the runtime session ID. If resume fails after an update, show the transcript read-only and offer a handoff.

Switching runtimes creates a linked session with a visible, editable handoff summary. State in the UI that tool history and runtime state do not carry over. Do not silently convert a transcript into a prompt.

### Child sessions across models and providers

`licode-core/` coordinates delegation. The parent keeps its model, conversation and project while each child gets its own session ID, parent ID, task, runtime, provider, model, transcript and execution status. Several children may use the same model or different ones. Resolve model names from the user's available connections.

In `licode-core/orchestration/`, the agent manager owns child lifecycles, the task dispatcher schedules work, the context builder scopes input, and the result collector returns outcomes. A delegation bridge exposes these actions through runtime-supported tools or a private, session-scoped MCP server. This server can ship independently of the general MCP client. Register it only for verified parent runtimes and bind requests to the parent session and its permissions.

**Example workflow.** Ask Astra to plan a sidebar redesign, assign the layout and keyboard navigation to separate Claude Opus sessions, then review the combined changes. Astra can delegate read-only research while in Plan mode. After the user approves implementation and selects an editing mode, Astra starts the two coding sessions in parallel. Each returns a summary, proposed changes, checks performed and outstanding issues. Astra reviews the results and reports any conflicts or incomplete work in the parent conversation.

- **Delegation.** Let the user choose a worker model per task or let the parent select from an approved set. The parent can start, inspect, await and cancel children through structured actions. Verify these capabilities independently for each runtime. An adapter that only supports running a child can still receive tasks. If a requested model is unavailable, identify the blocked task and let the user choose another model.
- **Context and access.** Send a scoped task brief and selected context. Show the destination provider and project access before the first transfer outside the approved provider set. Each child authenticates through its own provider connection. Keep offline sessions local and propagate temporary history settings. Apply project trust and the parent's permission limits to every child. Require the child runtime to enforce those limits. Headless runs can use only preauthorized destinations and actions.
- **Editing.** Give parallel writers separate Git worktrees based on the same agreed starting revision. Identify any uncommitted changes missing from that revision before dispatch. If isolation is unavailable, serialize edits. Show each child's diff and let the parent propose integration under the active approval rules. Preserve existing edits and surface overlapping changes for review.
- **Supervision.** Show children under the parent in the desktop sidebar and through `/agents` in the terminal. Display task, model, provider, progress, pending approvals, diff and usage. Route each approval to its originating session. Allow individual cancellation and propagate parent cancellation to outstanding children. Report partial failures and retain completed results. Aggregate usage once per child, preserving its source and estimate labels.

### Workspace changes and diffs

In 0.1, run Claude in the opened working tree. Establish the baseline before the first turn and keep it fixed across turns. Use existing Git object IDs for clean tracked files and in-memory snapshots for modified, staged or untracked text. Compare working file contents and record index state separately so pre-existing edits stay distinguishable. Include tracked files even when ignore patterns match. Exclude ignored untracked files, Git internals and untracked build or dependency directories such as `build/` and `node_modules/`. Leave Git's object store, index and working files untouched during capture.

Outside Git, use a filesystem snapshot with the same build and dependency exclusions and applicable ignore patterns. Offer Session only and explain why Working tree is unavailable. For all folders, apply configurable per-file and total memory caps. Show metadata and a reason for binary, oversized or budget-excluded files. Mark incomplete comparisons explicitly and omit unavailable line counts. Keep snapshots in memory in 0.1, 0.2 and temporary sessions. From 0.3 persist permitted baseline data with saved diffs under the same privacy and deletion rules. If the original baseline is unavailable on resume, mark the comparison unavailable.

In Git projects, the desktop and interactive terminal offer two views.

- **Session** (default) shows net changes since session start, including edits from other processes. If a file already had changes when the session began, only subsequent differences appear. Restoring a file to its starting contents removes it from this view.
- **Working tree** shows current Git changes across the checkout, including pre-existing staged, unstaged and untracked work. Show staged and unstaged changes separately when both affect the same file.

Both views support an overview of all changes and individual files, with expandable sections, before-and-after comparisons and added/removed line counts for text files. Switching views preserves the working files, Git index and session baseline. Add isolated worktree sessions in 0.3.

In a later release, label changes **Agent** for confirmed agent edits, **External** for confirmed outside edits and **Mixed** for overlapping or uncertain attribution. Enable reversal of an individual change only when Licode can verify that the operation preserves pre-existing work and subsequent edits. Otherwise leave the change in place and explain the conflict.

### Privacy, storage and deletion

Both products use the same policy in `licode-core/`. Follow the user's XDG directories with these default locations. Create private directories with mode `0700` and files with mode `0600`, including SQLite and its WAL files.

| First release | Location | Contents |
|---|---|---|
| 0.1 | `~/.config/licode/settings.json` | User preferences, including Bypass opt-in and diff limits |
| 0.1 | `~/.config/licode/providers.json` | Executable paths, endpoint settings and later non-secret registration IDs |
| 0.1 | `~/.config/licode/trust.json` | Resolved roots and approval fingerprints |
| 0.2 | KWallet via QtKeychain | Licode-managed OAuth credentials and subsequent provider keys |
| 0.3 | `~/.local/share/licode/` | `sessions/`, `attachments/` and `index.sqlite` |
| 1.0 | `~/.local/state/licode/diagnostics/` | Optional sanitized diagnostic logs |

Licode keeps conversation content and diffs in memory in 0.1 and 0.2. Persistent configuration contains no transcript content or secret values.

**Settings → Privacy & Storage** starts with these defaults as each feature ships.

| Setting | Default |
|---|---|
| Save conversation history | On |
| Save tool output | On |
| Save file diffs | On |
| Redact sensitive information | On |
| Save raw backend events | Off |
| Automatically delete old sessions | Never |
| Show storage usage | On |

Saved history includes prompts, assistant responses, tool calls, permission decisions, model and usage data, costs, and project and session metadata. Honor the tool output and diff preferences in the transcript, attachments and search index. Keep saved sessions until the user deletes them.

**Redaction.** Before storage, indexing, diagnostic logging or debug display, replace detected API keys, authentication tokens, passwords and authorization header values with `[REDACTED]`. Apply this to tool arguments, output, diffs and event payloads, including values split across stream chunks. Exclude environment dumps and private reasoning. Omit diagnostic fields that cannot be safely sanitized. Explain the limits of automatic detection. Add user-defined redaction patterns in 1.0.

**Temporary sessions.** When history is disabled or the user selects **Temporary session**, keep Licode session data in memory only. Skip transcript files, saved attachments, index entries and disk diagnostics for that session, even in Developer mode. Discard session data on close. For the Claude adapter, pass `--no-session-persistence` in print mode where verified. Disable equivalent runtime persistence when supported. Disclose any remaining independent history the selected runtime may retain before the session starts.

**Developer mode.** Inspect sanitized backend events in memory by default. From 1.0, allow explicit opt-in to disk logging for saved sessions. Automatically delete diagnostic logs after seven days, independently of transcript retention.

**Deletion controls.** Offer **Delete session**, **Delete project history**, **Clear all history** and **Clear diagnostic logs**. For each deleted session, remove its JSONL log, Licode-managed attachments, stored diffs, tool output, associated diagnostics and SQLite metadata and search entries. Preserve project files and Git worktrees. Explain the scope of local deletion, including separate runtime history and the possibility of residual SQLite or WAL data. Describe deletion as logical removal.

### Usage and cost

Show three separate usage figures: tokens reported by the runtime; cost reported by a named runtime; and Licode's own estimate, only for native API-key providers using a timestamped, editable price table. Don't assign a dollar cost to subscription usage unless a runtime reports one, and label that number by its source. Runtime-reported cost may itself be an estimate: Claude's `total_cost_usd` is a client-side estimate that can differ from the actual bill, so label it "estimated by Claude Code", not as a charge.

## Phase 1: 0.1 Claude client

Use C++20, Qt 6 Core, ECM, CMake and Ninja for `licode-core` and `licode-cli`. The desktop is an Electron app (TypeScript, a web UI in a sandboxed renderer) driving `licode app-server`; see [the decision](design.md#desktop-app-electron). Follow the system light or dark preference first; LDE styling comes later.

| Internal stage | Deliverable |
|---|---|
| 0.1a | Shared core, Claude adapter, trust enforcement, redaction, discovery, `doctor` and headless output. **Implemented** for Claude 2.1.346 with restricted launch only; project trust waits for the instruction-delivery check ([open checks](design.md#open-checks)). |
| 0.1b | Interactive terminal with streaming, inline approvals, interruption, slash commands and diffs. **Implemented** for Claude 2.1.346, restricted launch only: line-oriented terminal on Qt's event loop, follow-up turns, single-key approvals, Ctrl+C interruption, `/model`, `/permissions`, `/plan`, the Session and Working tree diffs, and E12/E13 tests ([notes](design.md#01b-implementation-notes)). |
| 0.1c | `licode app-server` (JSON-RPC over stdio on `licode-core`), then the Electron desktop: session list, transcript, approval cards, trust controls and both diff views. **Implemented**, live checks open: [protocol](app-server.md), [notes](design.md#01c-implementation-notes), E18 tests. The Qt Widgets prototype from `b2f9bd5` is removed. |
| 0.1 release | Integrated verification of both products against the same contracts |

- `licode-core/`: versioned events, capabilities, permission modes, in-memory session, shared redaction, backend interface, and Claude adapter.
- `licode-cli/` also provides `licode app-server`: one versioned JSON-RPC protocol (requests for sessions, turns, approvals, interrupts, model and mode changes, diffs, trust and settings; notifications carrying the canonical events) that every graphical client uses. It applies exactly the checks the terminal applies.
- `licode-desktop/` (Electron): session list, transcript cards, composer, model/permission-mode pickers, approval and diff cards, trust prompt, and sanitized in-memory debug view in Developer mode. The renderer is sandboxed and reaches `licode app-server` only through a narrow preload bridge.
- `licode-cli/` runs the interactive terminal by default and supports unattended `licode -p` with stable `text`, `json` and `stream-json` formats.

**0.1 exit criteria:**

1. Start Claude in the desktop and with bare `licode` in a terminal. Stream text and tool activity and send a follow-up in the same conversation.
2. Approve or deny through desktop cards and inline terminal prompts matching the runtime's actual request.
3. Interrupt a turn and change model/permission mode only where the capability map permits it.
4. Open the default Session diff and switch to Working tree. Verify per-file and overall comparisons, expandable sections and line counts without changing files or staging.
5. Verify inherited configuration, per-entry approval, live changes and revocation in both products. Verify that saved trust survives a restart and changed entries stay inactive until reapproved.
6. Developer mode shows sanitized unknown events in memory. Confirm that Licode writes no session content or raw event payloads to disk.
7. Verify the headless Manual default, explicit modes, both Bypass requirements, and immediate denial of unanswered approvals. Check recoverable and blocking denials, stable exit codes, versioned JSON output and separation of stdout and stderr.
8. Parser fixtures cover partial messages, malformed/unknown messages, stderr noise, and process termination. The README describes 0.1 honestly.
9. Verify Claude Code discovery, manual path overrides and `licode doctor` from both a configured and an unconfigured environment. The desktop can open provider settings with no backend installed.

## Phase 2: 0.2 Codex adapter

Add the Codex adapter in `licode-core/`, using `codex app-server` JSON-RPC over stdio and types generated from the schema captured for the tested version. Detect runtime versions at startup: tested versions run normally; newer patches in a tested major.minor run with a not-verified notice and use only previously verified capabilities; older untested patches, different major or minor versions and unreadable versions disable the adapter with an explanation. Apply the same policy to Claude.

**Status (2026-12-19, uncommitted work).** The adapter is in: `licode-core/codex/` (`CodexSession` over the runtime-neutral `AgentSession`), Codex 0.177.4 and 0.178.0 verified, newer same-minor patches runnable with a notice, all five permission modes (exercised with a local mock model), Codex models in the terminal, `licode -p` and the desktop picker. It runs with **Codex's own existing login** in the user's `CODEX_HOME`, with a per-thread trust pin, until Licode's own sign-in below is unblocked; see [design.md, 0.2 implementation notes](design.md#02-implementation-notes). Read-only import of the user's Claude Code and Codex sessions, projects and user skills, with resume as a fork in the matching runtime, is in too (`licode import`, `--resume`, the desktop's History). Not done: KWallet, Licode's Sign in with ChatGPT (E06 still fails on 0.178.0), live verification of Codex's automatic reviewer, full-limit live automatic compaction verification, and importing "environments" (meaning still to be decided).

Add KWallet integration and the official open-source Sign in with ChatGPT flow. Licode registers its own client so users can authorize and manage its access separately. Explain that an existing Codex login may still require a separate Licode authorization.

Before first sign-in persist a stable, opaque `ext_agent_host_id` for this host. Prefer an RFC 9278 JWK thumbprint URI, with a UUID as a supported alternative. Store the issued `client_id` against the relevant account and workspace. Use the same stable Licode identifier in registration's `agent_name_hint` and app-server initialization's `clientInfo.name`. Follow [OpenAI's registration guidance](https://developers.openai.com/siwc/token-sharing-open-source).

Use the dedicated app-server environment described under [provider setup](#provider-setup-and-diagnostics). Keep refresh credentials in KWallet. On renewal restart app-server with the fresh access token, initialize it again and resume the saved thread where supported. On sign-out close the authenticated connection and remove Licode's stored credentials. Verify renewal, expiry and sign-out in both products, including headless authentication failure.

The model picker reports Claude Code's own login status and Licode's ChatGPT connection separately. Verify model availability for the active account before treating a catalog entry as usable.

**Compaction in both runtimes.** Verify, then support, each runtime's own context compaction, for Claude and Codex alike:

- **Manual:** a **Compact** action in the desktop and `/compact` in the terminal. Claude through `/compact` sent over stream-json; Codex through `thread/compact/start`.
- **Automatic:** each runtime compacts on its own near the context limit (Claude's auto-compact; Codex's automatic compaction). Licode must recognise it, keep the session working through it, and show it in the transcript; it never turns it off silently.
- **What to record per runtime and version:** that the request works under Licode's restricted launch (`--no-session-persistence`, ephemeral Codex threads); the events and boundary marker each one emits, mapped to one canonical `compaction` event with the trigger (manual or auto) and tokens before and after where reported; that approvals, the permission mode, the model, the Session diff and interrupt still behave after it; that it writes nothing outside the session (no transcript files, no `~/.claude` or `~/.codex` changes); and what happens when compaction itself fails or is interrupted.
- Where a check fails, Licode doesn't offer that action for that runtime and version, and says why.

**Implementation status:** Manual compaction and automatic boundary handling are implemented for both runtimes. Manual requests were exercised live on all tested versions and Claude 2.1.353. Automatic events are covered by fixtures; full-context live triggering remains open. See [runtime capabilities](capabilities.md#compaction-02).

Compaction in Chat, and starting a fresh session from a handoff packet, stay with the Chat proposal below.

## Phase 3: 0.3 projects

Add SQLite session index and JSONL event logs, project sidebar, resume/fork, git worktree sessions, linked cross-runtime handoff, and KNotifications for approvals and completion. Add Privacy & Storage settings, storage usage, temporary sessions and deletion controls. Verify file permissions, check that temporary sessions leave no Licode history, and confirm deleted content disappears from search after restart.

### Chat mode and cross-provider context (proposed)

Proposed, not yet scheduled; the full proposal is in [design.md §6](design.md#6-proposed-chat-and-code-and-context-across-providers). It depends on 0.3 session storage:

- a Chat/Code switch in the desktop. Chat has no folder and no tools, keeps its own history, and switches model only between turns, after a confirmation that previews what carries over and its token cost. Code requires a project environment (folder, branch, trust, default provider and model, project brief);
- a chat can be turned into a code session by attaching it to an environment. The terminal stays code-only, with no chat mode;
- a Compact action in chats (summary plus recent messages, previewed) and in Code (the runtime's own compaction once verified, or a fresh session seeded from the handoff packet);
- in Code, provider switches carry a cached project brief plus a handoff packet Licode builds from its own event record, instead of replaying transcripts.

## Phase 4: 1.0 native engine core

Extend shared redaction with custom patterns and add optional Developer mode disk diagnostics. Verify seven-day expiry, manual clearing and the temporary-session override.

Use one OpenAI-compatible Chat Completions client with provider-specific configuration. Ship direct [Gemini API](https://ai.google.dev/gemini-api/docs/openai) access at `https://generativelanguage.googleapis.com/v1beta/openai/` and an OpenRouter profile. Verify streaming, tool arguments and a complete multi-turn tool call with each supported provider. Preserve provider-required metadata across turns.

### Local models

Offer [Ollama](https://docs.ollama.com/api/openai-compatibility) at `http://localhost:11434/v1` and [LM Studio](https://lmstudio.ai/docs/developer/openai-compat) at `http://localhost:1234/v1` as editable presets. Support a custom compatible server. Allow HTTP on loopback and use HTTPS for remote endpoints. List installed models through the server's model catalog, with manual model ID entry when listing is unavailable.

Use the same provider and model selection in Settings, the desktop picker, `/model` and `--model <provider>:<model-id>`. Split only at the first colon to preserve local model tags. For example, `licode --model ollama:<model-id>` selects an installed Ollama model. Check streaming and tool support per model. Offer chat for models without verified tool calling and explain why coding actions are unavailable.

Local sessions must work offline with a running local server and a downloaded model. Skip cloud login, remote catalog lookups and cloud inference fallback. If the server stops, report the connection failure and let the user retry or explicitly select another provider.

**1.0 acceptance.** With external networking disabled and no cloud credentials or vendor CLIs, select a local tool-capable model, read a file, approve an edit and review its diff in both interactive products. Run a headless local prompt and confirm valid JSON output. Repeat with each preset and check that stopping the server never sends the prompt elsewhere. Separately verify direct Gemini sign-in by API key, streaming and tool use without an OpenRouter account.

### Shared coding tools

Implement the agent loop, Read/Write/Edit/Glob/Grep/Bash tools, Licode permission engine and rules, instruction files, and Licode-estimated API pricing. Reuse the 0.2 credential store. Keep the tool execution boundary explicit. Support selecting a verified adapter or the native engine in both interactive and headless runs.

## Phase 5: cross-provider delegation (proposed 1.1)

In Phase 0, record which adapters can expose a delegation action to the parent model and which can run a child independently. In 0.3, reserve parent and task IDs in session storage. In 1.1, expose delegation to the native agent loop and verified parent adapters. Start with one level of children and a configurable concurrency limit.

**Acceptance.** Use mock providers to verify that one parent can dispatch two tasks to a different provider, collect results in either order and continue its original conversation. Repeat with available live models, recording the actual parent and worker model IDs. Check cancellation, a failed child, overlapping edits, Plan mode restrictions, offline operation and blocked transfers. Verify desktop and terminal visibility and include parent, child and task IDs in headless delegation events.

## Further extensions and polish

Add dedicated Anthropic Messages, OpenAI Responses and Gemini protocols as separate steps. The Gemini adapter extends the compatible API access delivered in 1.0. Other steps include context compaction, the Claude-rule importer, MCP (stdio, then streamable HTTP), skills, hooks and native Plan mode. Give each step its own tests and trust rules.

After the interaction and safety model settles, give the desktop LDE styling in CSS (matching the colours and spacing of the Liquid Glass theme) and check whether KWin's blur or the `liquidglass` effect can apply to an Electron window on Wayland. The Qt pieces planned earlier (glass chrome from `scouter/src/glass`, smooth scrolling from `liquid-settings`, a KonsolePart pane) don't carry over to Electron; an embedded terminal would use xterm.js on a pty owned by `licode app-server`. LDE packaging and the website mention happen in a separate `lde/` session. `lde/install.sh` must continue to work on a fresh machine.

## Verification

Build from the build tree, without install or sudo:

```sh
cmake -B build -G Ninja -DCMAKE_INSTALL_PREFIX=/usr \
  -DCMAKE_BUILD_TYPE=RelWithDebInfo -DBUILD_TESTING=ON
cmake --build build
ctest --test-dir build
```

QtTest coverage includes adapter parsers against recorded fixtures (including unknown events becoming `RawEvent`), permission-mode availability with no weaker fallback, trust gating, event schema serialization, and headless exit codes. Later, test the native engine against a mock provider on `QTcpServer`, with no network or keys.

Manual 0.1/0.2 checks run the desktop from the build tree (`build/bin/licode-desktop`, the launcher CMake generates for the Electron bundle) in a scratch git repo. Stream a turn, approve/deny, inspect diffs against a repo with pre-existing edits, interrupt, change supported settings, and restart/resume when persistence lands. Capture screenshots for review. In the terminal, run `build/bin/licode`, send two prompts, approve and deny tool calls, interrupt an active turn, inspect `/diff` and use `/exit`. From 0.3, resume the saved session in the desktop, then return to the terminal and verify the shared transcript and baseline. For headless output, run `build/bin/licode -p "list the files" --output-format json` in the same repo.

For the desktop diff check, start with staged and unstaged edits in one file and an existing untracked file. Session should start empty while Working tree shows all three changes. Have the agent edit the first file and use another editor to change both files. Check that Session includes only the net changes since launch, including overlapping edits, and that switching views leaves staging intact.

Exercise both products with a scratch project containing a hook and an MCP server that leave observable startup markers. Check that neither runs in restricted mode or on project trust alone. Approve one entry at a time, restart, change its definition and revoke trust. Verify that only currently approved entries run. With an adapter that cannot enforce restricted startup, verify that both interactive interfaces disable **Open restricted** and the untrusted headless run exits before starting the agent.

Repeat with a nested folder, inherited instructions, a command helper, an environment change and an endpoint override. Change an approved definition during a live turn and verify the replacement remains inactive. Exercise project-local and symlinked executable candidates with `licode doctor`. Confirm that malformed paths fail before launch and that `doctor` takes precedence over a same-named folder.

Cover a non-Git folder, ignored output, a tracked file matching an ignore rule, binary content and an exhausted snapshot budget. Check structured outcomes for recovered denials, explicit permission failures, completed plans, interruption and unknown failures. Validate that synthetic credentials stay out of child tools and captured logs.

Creating `liquid-de/licode` on GitHub and pushing are out of scope until explicitly requested.
