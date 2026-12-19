# Runtime capabilities

Phase 0 evidence by runtime version, launch mode and capability. **Verified** means a reproducible run shows the behavior under the stated conditions. **Unsupported** means evidence shows a missing feature or a guarantee the runtime cannot meet. **Blocked** means verification is pending, with how to unblock it. See [PLAN-PHASE-0.md](PLAN-PHASE-0.md#5-turn-evidence-into-decisions).

Reproduction commands assume the repository root. Evidence paths are sanitized copies in this repository.

## Claude Code 2.1.346

Binary `/usr/bin/claude`. All runs: `claude -p --output-format stream-json --verbose --include-hook-events --model haiku --permission-mode manual --permission-prompts none --no-session-persistence`, clean environment, subscription sign-in. Recorded 2026-12-14.

- Reproduce: `python3 spikes/claude/e01_e04_startup.py [--only CONFIG]`
- Evidence: [`spikes/evidence/claude/2.1.346/e01-e04-startup.json`](../spikes/evidence/claude/2.1.346/e01-e04-startup.json)

### E01 · Discovery (default launch, no restriction flags)

| Capability | Result | Observation | Config |
|---|---|---|---|
| Trust prompt in print mode | Verified absent | No trust dialog. Every project source below activates in a never-trusted folder. | `default-root` |
| Ancestor `CLAUDE.md` | Verified loads | Loads at session start from the parent of the project root. | `default-root` |
| Project `CLAUDE.md`, `CLAUDE.local.md`, `.claude/rules/*.md` | Verified load | Load at session start. | `default-root` |
| Nested `CLAUDE.md` | Verified loads later | Loads on the first file access inside `nested/` (`load_reason: nested_traversal`), not at start. Loads at start when launched in `nested/`. | `default-root`, `default-nested` |
| `AGENTS.md` | Verified, conditional | Loads only for a directory without `CLAUDE.md`: ancestor and project at start, nested on traversal. Ignored where `CLAUDE.md` exists. | `default-agents-only`, `default-root` |
| Ancestor `.mcp.json` | Verified loads | The parent folder's MCP server starts and connects. | `default-root` |
| Ancestor `.claude/settings.json` | Verified ignored | Its `SessionStart` hook does not run. | `default-root` |
| Project `.claude/settings.json` hooks and `env` | Verified load | `SessionStart` and `UserPromptSubmit` hooks run. The project `env` value reaches hook processes. | `default-root` |
| Project `.claude/settings.local.json` hooks | Verified load | `SessionStart` hook runs. | `default-root` |
| Project `.mcp.json` | Verified loads | Server starts and connects. | `default-root` |
| Project skills, commands, subagents | Verified load | Listed in `system/init`. | `default-root` |
| Launch from a subdirectory | Verified, mixed scope | From `nested/`, `nested/.claude/settings.json` hooks run instead of the project's shared settings. The project's settings hooks and `env` don't apply. The project's `settings.local.json` hook, rules, skills, commands, subagents and `.mcp.json` still load, as does the ancestor `.mcp.json`. | `default-nested` |
| Flag settings (`--settings`) hooks | Verified load | Licode's observer hooks run in every configuration except `--safe-mode` and `--bare`. | all |
| Instruction load events | Verified | An `InstructionsLoaded` hook from `--settings` receives `file_path`, `memory_type` and `load_reason` for each file, including later nested loads. Licode can observe the effective instruction set without asking the model. | all except `safe-mode`, `bare` |
| Folders shaped like an agent scratchpad | Verified refused | `CLAUDE.md` is not loaded from paths laid out like `claude/<project>/<session>/scratchpad` or `claude/s/<id>`. The debug log names the reason. | earlier run, debug log only |

**Consequences for trust.** The inspection list must include ancestor `.mcp.json`, ancestor and nested `CLAUDE.md`/`AGENTS.md`, and the launch directory's own `.claude/settings.json`. "Project root" differs by source: shared settings come from the launch directory, while local settings, rules, skills and `.mcp.json` resolve upward. Nested instructions activate mid-session, so trust must cover them before launch.

### E04 · Restricted startup

| Launch flags | Result | Project and ancestor sources | Personal configuration | Auth |
|---|---|---|---|---|
| `--setting-sources user` | Verified | None: no hooks, `env`, MCP servers, skills, commands, subagents, rules, or `CLAUDE.md` (including ancestor). | User MCP servers kept (15 in this profile, including claude.ai connectors). Flag settings apply. User `CLAUDE.md`: Blocked, see below. | Subscription works |
| `--setting-sources user --strict-mcp-config` | Verified | None. | Also drops all user MCP servers and connectors. | Subscription works |
| `--safe-mode` | Verified | None. | Drops all customizations, including Licode's own `--settings` hooks and all MCP servers. | Subscription works |
| `--restricted` | Verified for configuration loading | None. No MCP servers even without `--strict-mcp-config`. | Ignores user settings files. Flag settings hooks run. Per `--help`: also removes Bash and other code-running tools and WebFetch, confines file tools and refuses `bypassPermissions` (not exercised). | Subscription works |
| `--bare` | Unsupported with subscription | Not reached. | — | Fails with `Not logged in`. Exit `1`; the `result` message has `subtype: "success"` with `is_error: true`. |

**Smallest verified configuration for Open restricted: `--setting-sources user`.** It suppresses every project and ancestor source in the fixture and keeps personal MCP servers and Licode's flag settings. Add `--strict-mcp-config` only if personal MCP servers should also be off.

E02 and E03 confirm it also blocks a project `apiKeyHelper`, a project provider URL override, live settings changes and project hooks on resume (see below).

**Blocked: personal `CLAUDE.md` under `--setting-sources user`.** This profile has no `~/.claude/CLAUDE.md`, so the run can't show whether user instructions survive. To unblock, repeat `--only sources-user` with a user-level canary instruction that the user adds and removes, or with a synthetic profile that has its own sign-in.

### E02 · Individual approvals

- Reproduce: `python3 spikes/claude/e02_e03_entries.py --only e02 [--case NAME ...]`
- Evidence: [`spikes/evidence/claude/2.1.346/e02-e03-entries.json`](../spikes/evidence/claude/2.1.346/e02-e03-entries.json)

The fixture project has one entry of each kind, each with its own marker. The provider-URL listener records only method, path and whether an auth header was present, never values, and always answers 401.

| Entry or launch | Result | Observation | Case |
|---|---|---|---|
| Baseline, no restriction | Verified active | The project `SessionStart` hook, `env` value, MCP server, instructions and skills all activate. | `baseline` |
| Project `apiKeyHelper` | Verified runs untrusted | Runs before the first request in a never-trusted folder and replaces the subscription sign-in (`apiKeySource: apiKeyHelper`). The run fails because the helper prints nothing. A project can execute a command and take over authentication. | `baseline-helper` |
| Project `env.ANTHROPIC_BASE_URL` | **Verified: sends credentials to the project's URL** | With no restriction, Claude sent `POST /v1/messages` three times to the URL the project chose, each with an auth header (the user's subscription credential). Project configuration alone can redirect and capture the user's credential. | `baseline-url` |
| Same override, `--setting-sources user --strict-mcp-config` | Verified blocked | The listener received nothing and the run succeeded normally. | `restricted-url` |
| All entries, restricted | Verified inactive | Only Licode's flag-settings observer runs. | `restricted` |
| Hook approved alone | Verified | The same hook, re-supplied through `--settings`, runs alone under the restricted launch. | `approve-hook` |
| MCP server approved alone | Verified | Re-supplied through `--mcp-config` (with `--strict-mcp-config`), it connects alone. | `approve-mcp` |
| `env` value approved alone | Verified | Re-supplied through `--settings`, it reaches hook processes. | `approve-env` |
| Provider URL approved through `--settings` | Verified, positive control | Requests reach the listener (`HEAD /api/hello`, then `POST /v1/messages`). | `approve-url` |
| Notification hook | Blocked | Not triggered in print mode during these runs. Needs a case that raises a notification. | `baseline` |
| Project instructions via `--add-dir .` under `--setting-sources user` | Unsupported | No instruction files load. | `instructions-add-dir` |
| Project sources plus `disableAllHooks` from `--settings` | Partial | All hooks stop, including Licode's observer. Project skills still load. Project `env` and helpers have no equivalent switch, and with the observer off the run can't show which instructions loaded. | `full-disable-hooks` |

**Consequence for Trust project.** Under restricted launch, Licode can re-supply each approved hook, MCP server and `env` value one at a time. But no verified switch loads project instructions, rules and skills while keeping the project's own hooks, `env`, helpers and provider URL off. `--setting-sources` turns all project settings on or off together. Until `docs/design.md` settles a mechanism and a check verifies it, Trust project for Claude has two options:

- block launch when the project defines any unapproved executable or routing entry, as the plan already requires;
- feed instruction files to Claude through Licode, which is untested.

### E03 · Live changes and resume

| Change | Result | Observation | Case |
|---|---|---|---|
| Add a `PreToolUse` hook to project `.claude/settings.json` mid-session, default launch | **Verified: activates without approval** | The new hook ran on the next tool call. No message on the stream announced the reload. | `e03-default` |
| Same change, restricted launch | Verified inactive | Nothing ran. | `e03-restricted` |
| Change Licode's own `--settings <file>` mid-session | Verified not reloaded | A hook added to the flag-settings file did not run. Approved definitions stay fixed for the process lifetime. To change them, restart the runtime. | `e03-default` |
| Resume a session first run unrestricted, now with `--setting-sources user --strict-mcp-config` | Verified | Resume keeps the same session ID. No project hook, local hook or MCP server runs. Configuration follows the current launch, not the session's history. | `e03-resume` |

The resume case persisted one fixture session under `~/.claude/projects/`. Every other spike run used `--no-session-persistence`.

### E05 · Approvals, modes and outcomes (0.1 workflow)

- Reproduce: `python3 spikes/claude/e05_workflow.py [--only CASE ...]`
- Evidence: [`spikes/evidence/claude/2.1.346/e05-workflow.json`](../spikes/evidence/claude/2.1.346/e05-workflow.json)
- Protocol fixtures: [`protocol/claude/2.1.346/`](../protocol/claude/2.1.346/)

All cases ran with `--setting-sources user --strict-mcp-config` in a fresh Git fixture. Interactive cases used `--input-format stream-json --permission-prompts host --permission-prompt-tool stdio` and sent `initialize` first.

| Capability | Result | Observation | Case |
|---|---|---|---|
| Host approval request | Verified | A `control_request` (`subtype: can_use_tool`) carries `request_id`, `tool_name`, `input`, `tool_use_id` and `permission_suggestions`. The reply is a `control_response` with the same `request_id` and `behavior: allow` (with `updatedInput`) or `deny` (with `message`). | `manual-allow` |
| Manual, allow | Verified | The edit is applied. A follow-up turn works in the same process. | `manual-allow` |
| Manual, deny | Verified | The file is unchanged. The result is `success` with `permission_denials: [Edit]`: a recovered denial. | `manual-deny` |
| Accept edits | Verified | Edit runs without a request. `touch` also runs without one, as a routine filesystem command. A `python3 -c` command asks, and the denial is recorded. | `accept-edits` |
| Auto | Verified for one action | The reviewer allowed `touch` with no request. A blocked action is not yet exercised. | `auto` |
| Plan, interactive | Verified | The plan arrives as an `ExitPlanMode` approval request. Denying it leaves the file unchanged, keeps Plan mode and ends with `success` and `permission_denials: [ExitPlanMode]`. | `plan` |
| Change permission mode mid-session | Verified | `set_permission_mode` succeeds, and a `system` message reports the new mode. An invalid mode returns an error listing `acceptEdits, auto, bypassPermissions, default, dontAsk, plan`. | `manual-allow` |
| Change model mid-session | Verified | `set_model` succeeds. | `manual-allow` |
| Interrupt during streaming | Verified | `interrupt` succeeds. The turn ends with `error_during_execution`, `is_error: true` and `terminal_reason: aborted_streaming`. The next turn works normally. | `interrupt-stream` |
| Interrupt with an approval pending | Verified | Claude sends `control_cancel_request` for the pending request, records the tool as denied and ends with `aborted_streaming`. A late answer to the cancelled request gets no reply. | `interrupt-approval` |
| Unattended Manual, `--permission-prompts none` | Verified | The edit is denied with no wait (whole run about 4 s). The mode stays `default`, the file is unchanged, and the run exits `0` with `success` and `permission_denials: [Edit]`. | `unattended-manual` |
| Unattended Accept edits | Verified | `touch` runs with no prompt. | `unattended-accept-bash` |
| Unattended Plan | Verified | Plan delivered as text with no `ExitPlanMode` denial, `success`, exit `0`. | `unattended-plan` |
| Token and cost reporting | Verified | Every `result` has `usage` and `total_cost_usd`, including under the subscription sign-in. | all |
| Login status without reading credentials | Verified (0.1a) | `claude auth status --json` from `/` gives `loggedIn`, `authMethod` and `apiProvider`. The output also holds account details (email, organization, plan), which Licode never reads or shows. | 0.1a live, not retained |
| Resume and fork | Partial | Resume verified in E03. Fork not yet exercised. | `e03-resume` |
| Temporary session | Verified (0.1a) | `--no-session-persistence` writes no transcript under `~/.claude/projects`; Claude still creates an empty `~/.claude/projects/<folder>/memory/` directory. | 0.1a live, not retained |

**Exit-code mapping evidence.** `result.subtype` plus `is_error`, `terminal_reason` and `permission_denials` cover `0` (including recovered denials and delivered plans), interruption (`aborted_streaming`) and auth failure (E04 `--bare`). An explicit terminal permission failure (`3`) has not been seen yet: every denial so far ended in a recovered `success`.

### Other observations

- **Outcome classification.** A failed run can report `subtype: "success"` with `is_error: true` (seen with `--bare` and no API key). The adapter must use `is_error` and the specific error, not `subtype` alone. Auth failure maps to exit code `4`.
- **`claude doctor`.** Per `--help`, it reads settings files in the current directory without a trust prompt. Run version, auth and doctor checks from a neutral directory, never the project.
- **Invalid settings.** Per `--help`, settings files that fail validation are silently ignored in print mode. Licode must validate its own `--settings` JSON, because a typo would silently drop its observer and isolation settings. Not yet exercised.

## Codex 0.177.4

Binary `/usr/bin/codex` → `/opt/openai-codex/bin/codex`.

| Capability | Result | Observation | Evidence |
|---|---|---|---|
| App-server schema | Verified | Generated by the installed binary and pinned. | [`protocol/codex/0.177.4/`](../protocol/codex/0.177.4/NOTES.md) |
| Token over JSON-RPC (`chatgptAuthTokens`) | Unsupported for Licode | Marked "[UNSTABLE] FOR OPENAI INTERNAL USE ONLY - DO NOT USE" in the schema. The documented `ACCESS_TOKEN` path stays the plan. | schema |

All checks below ran `codex app-server` over stdio from the fixture directory, with no provider contacted:

- a synthetic `CODEX_HOME` under `$LICODE_SPIKE_DIR` (no real login or user config);
- a local mock Responses endpoint as the model;
- a synthetic `ACCESS_TOKEN` passed only to the app-server process.

Evidence comes from markers, `hooks/list`, `skills/list`, `thread/start` responses and the request bodies the mock receives. Recorded 2026-12-14.

- Reproduce: `python3 spikes/codex/e01_e04_e06.py [--only CASE ...]`
- Evidence: [`spikes/evidence/codex/0.177.4/e01-e04-e06.json`](../spikes/evidence/codex/0.177.4/e01-e04-e06.json)

`~/.agents/skills` lies outside `CODEX_HOME`, so the user's own skills there also appear in `skills/list` during these runs.

### E01 · Discovery

| Capability | Result | Observation | Case |
|---|---|---|---|
| Project trust gate | Verified | In an untrusted folder, Codex disables project `.codex/` config, hooks and exec policies, and says so on stderr. Trust is `[projects."<path>"] trust_level = "trusted"` in `CODEX_HOME/config.toml`. | `untrusted-root` |
| `AGENTS.md` | Verified, loads untrusted | Project `AGENTS.md` is sent as instructions in every launch, trusted or not. Started in `nested/`, nested `AGENTS.md` is added too. The ancestor (above the project) `AGENTS.md` was not sent. `CLAUDE.md` is ignored. | `untrusted-root`, `untrusted-nested`, `untrusted-nogit` |
| Skills (`.codex/skills`, `.agents/skills`) | Verified, load untrusted | Both repo skill folders load in untrusted folders. No switch to suppress them was found. | all |
| Project MCP servers | Verified, trusted only | The server starts only in a trusted project. | `trusted-root` |
| Project hooks (`.codex/hooks.json` or `[hooks]` in `config.toml`) | Verified, individually trusted | Listed by `hooks/list` with `source: project`, a key (`<sourcePath>:<event>:<i>:<j>`), `currentHash` and `trustStatus`. A trusted project does **not** run untrusted hooks. Both file formats load together, with a warning. | `trusted-root`, `hook-trust` |
| Project `notify`, `model_provider`, `model_providers` | Verified ignored | Rejected from project config with "Ignored unsupported project-local config keys", even when trusted. | `e06-reroute-trusted`, `e06-provider-url-override-trusted` |

### E04 · Restricted startup and the trust side effect

| Launch | Result | Observation | Case |
|---|---|---|---|
| `thread/start` with `sandbox: "read-only"` (or none) in an untrusted folder | Verified restricted | No project config, MCP servers or hooks. `AGENTS.md` and skills still load. Nothing is written to `CODEX_HOME`. | `untrusted-root` |
| `config: {"project_doc_max_bytes": 0}` on `thread/start` | Verified | Suppresses `AGENTS.md`. Skills still load. | `untrusted-no-agents-doc` |
| **`thread/start` with `sandbox: "workspace-write"`** | **Verified: persists trust** | Codex writes `trust_level = "trusted"` for the folder into `CODEX_HOME/config.toml` and immediately loads project config and MCP servers. Happens in Git and non-Git folders, with `approvalPolicy` `on-request` or `never`, for `ephemeral` threads, and through `config: {"sandbox_mode": "workspace-write"}`. | `untrusted-start-workspace-write`, exploration runs |
| User default `sandbox_mode = "workspace-write"`, untrusted folder | Verified safe | Effective sandbox is downgraded to `readOnly`. No trust written. | exploration run |
| Read-only start, then `turn/start` with `sandboxPolicy: {type: workspaceWrite}` | Verified | The turn can write project files. No trust written, no project config loaded. | `turn-workspace-write` |

**Consequence.** The Codex adapter must never request workspace-write in `thread/start` for a folder the user hasn't trusted in Licode. Start read-only and grant writes per turn through `sandboxPolicy`. Because `CODEX_HOME` trust is persistent, Licode should run Codex against a Licode-managed `CODEX_HOME` rather than the user's. Whether that is acceptable alongside the user's own Codex setup is a design decision.

### E03 · Definition changes (Codex)

| Change | Result | Observation | Case |
|---|---|---|---|
| Trust one hook by hash | Verified | `[hooks.state."<key>"] trusted_hash = "<currentHash>"` in `CODEX_HOME/config.toml` trusts that hook alone, and only it runs. The key name was found by experiment, not from documentation. | `hook-trust` |
| Hook definition changed after trust | Verified inactive | `trustStatus` becomes `modified` and the hook does not run. | `hook-trust` |
| Change during a running session | Blocked | Not yet exercised. | — |

### E06 · Credential isolation

| Surface | Result | Observation | Case |
|---|---|---|---|
| Model requests | Verified | Requests carry the synthetic token only to the configured endpoint. | all |
| Shell commands, default policy | **Fails** | Commands see `ACCESS_TOKEN`. Default excludes do not remove it. | `e06-trusted-default`, `untrusted-root` |
| Shell commands, Licode-pinned policy | Verified | `thread/start` `config.shell_environment_policy.exclude = ["ACCESS_TOKEN"]` removes it, even when trusted project config sets `inherit = "all"` and `ignore_default_excludes = true`. | `e06-project-policy-pinned`, `e06-trusted-hook-pinned` |
| Project MCP servers | Verified | The MCP server process does not receive `ACCESS_TOKEN`. | `e06-trusted-default`, `e06-project-policy` |
| Trusted hooks | **Fails** | Hook commands receive `ACCESS_TOKEN`, with or without the pinned shell policy. | `e06-trusted-hook`, `e06-trusted-hook-pinned` |
| Provider destination | Verified pinned | Project `model_provider` and `model_providers` (including `base_url` for Licode's provider name) are ignored in trusted and untrusted folders. `thread/start` `modelProvider` also pins it. A second endpoint received nothing. | `e06-reroute-*`, `e06-provider-url-override-trusted` |

**E06 does not pass.** Shell, MCP and destination can be isolated, but trusted hooks inherit the token, and no control was found to stop that. Under the plan, live Sign in with ChatGPT stays disabled. A launch with the `ACCESS_TOKEN` path must also refuse any trusted hook, until a control is found or the design changes.

### 0.2 workflow

- Reproduce: `python3 spikes/codex/workflow.py [--only CASE ...]`
- Evidence: [`spikes/evidence/codex/0.177.4/workflow.json`](../spikes/evidence/codex/0.177.4/workflow.json)
- Protocol fixtures: [`protocol/codex/0.177.4/fixtures/`](../protocol/codex/0.177.4/fixtures/)

Every thread starts read-only, per E04. The mock model asks for an escalated write (`exec_command` with `sandbox_permissions: "require_escalated"`) when a case needs an approval.

| Capability | Result | Observation | Case |
|---|---|---|---|
| Command approval request | Verified | Server request `item/commandExecution/requestApproval`. Params include `command`, `cwd`, `reason` (the model's justification), `availableDecisions` and `proposedExecpolicyAmendment`. The reply is `{"decision": ...}`, and `serverRequest/resolved` follows. | `approval-accept` |
| Accept | Verified | The command runs (`status: completed`, exit `0`) and the file is written. No folder trust is written. | `approval-accept` |
| Decline | Verified | The command item is `declined`, no file is written, and the turn completes. | `approval-decline` |
| `approvalPolicy: untrusted` | Verified | An ordinary write command asks for approval without a `reason`. | `approval-untrusted-policy` |
| `approvalPolicy: never` (per-turn override) | Verified | The escalated write is refused with no request and nothing is written: the unattended deny path. | `overrides` |
| Model override per turn | Verified | `turn/start` `model` reaches the request body. | `overrides` |
| Interrupt during a command | Verified | `turn/interrupt` stops a running `sleep 20` immediately. The turn status is `interrupted`, and the next turn works. | `interrupt-command` |
| Interrupt with an approval pending | Verified | The turn is `interrupted`. No `serverRequest/resolved` is sent for the pending request, and a late `accept` has no effect. The adapter must drop the request itself. | `interrupt-approval` |
| Resume in a new process | Verified | `thread/resume` restores history (earlier turns reach the model) with the requested read-only sandbox, `on-request` policy and `approvalsReviewer: user`. No trust written. | `resume-fork` |
| Fork | Verified | `thread/fork` returns a new thread ID that carries the history. | `resume-fork` |
| History | Verified | A saved thread writes a session `.jsonl` and conversation text into `state_5.sqlite` and `thread_history_1.sqlite` in `CODEX_HOME`. An `ephemeral` thread writes no session file, and none of the probed prompt or instruction text appears in its SQLite files. | `history` |
| Login status | Verified | `account/read` reports `account: null, requiresOpenaiAuth: false` for the synthetic provider without reading any credential store. | `account` |
| Provider error | Verified, misleading text | An HTTP 500 from the provider ends the turn `failed` with one `error` notification (`willRetry: false`). The turn's error message is a generic "high demand" text, not the provider's message. Map by status, not by message text. | `provider-error` |
| Unexpected app-server exit | Verified | No `turn/completed` arrives, only end of output and the exit status. The adapter must treat that as a runtime failure. | `runtime-exit` |
| Token usage | Verified | `thread/tokenUsage/updated` reports totals and per-turn usage. Cost is not reported. | all |

### Not yet run for Codex

- File-change approvals. The tested tool set has no `apply_patch`, so edits arrive as commands.
- E03 changes during a running session.
- Live ChatGPT sign-in (blocked by E06).

## Codex 0.178

Codex 0.178.0 is the installed version since 2026-12-18; Licode 0.2 accepts 0.177.4 and 0.178.0. Schema: [`protocol/codex/0.178.0/`](../protocol/codex/0.178.0/NOTES.md).

**Reruns.** `e01_e04_e06.py`, `workflow.py` and `e08_delegation.py` were rerun against 0.178.0 with the same synthetic setup. Every recorded result is identical to 0.177.4, including the E06 failure (trusted hooks still receive `ACCESS_TOKEN`). Evidence: [`spikes/evidence/codex/0.178.0/`](../spikes/evidence/codex/0.178.0/).

### The user's own `CODEX_HOME`

0.2 runs Codex with the user's existing Codex login (below), which means the user's own `CODEX_HOME`, with the user's folder trust, history and settings. These checks ran against a synthetic home that trusts the fixture folder, with the local mock model:

- Reproduce: `python3 spikes/codex/user_home.py [--only CASE ...]`
- Evidence: [`spikes/evidence/codex/0.178.0/user-home.json`](../spikes/evidence/codex/0.178.0/user-home.json)

| Capability | Result | Observation | Case |
|---|---|---|---|
| Folder trusted in the home, no override | Verified: project loads | Project MCP servers start and project hooks are listed. The user's trust applies to Licode's threads unless Licode overrides it. | `user-trust-baseline` |
| Per-thread pin `config.projects."<folder>".trust_level = "untrusted"` on `thread/start` | Verified | No project MCP servers, hooks or markers, and `config.toml` is not changed. Licode sends this pin for the project root and for every ancestor the home trusts. | `user-trust-thread-override` |
| The same pin with `-c` on the app-server command line | Verified | Same result. Not used: the per-thread pin covers it. | `user-trust-cli-override` |
| Ephemeral fork of a saved thread (`thread/fork` by `threadId`, `ephemeral: true`, `excludeTurns: true`) | Verified | The history reaches the model; the original rollout file is unchanged; no new session file. Forking by `path` needs the experimental API. | `fork-ephemeral-path` |
| `skills/extraRoots/set` with a `~/.claude/skills`-style folder | Partly verified | Set before `thread/start`, the skill is listed by `skills/list` (scope `user`) and `config.toml` is unchanged. Its description did **not** reach the mock model's request, so whether Codex offers extra-root skills to the model is open. | `skills-extra-root` |

### Live check (2026-12-19)

One `licode -p --runtime codex --effort low` turn in a scratch project under `~/.cache/licode-phase0/`, signed in with Codex's own ChatGPT login: answered in about 3 s, exit `0`, token usage reported, cost not reported. Afterwards `~/.codex/sessions` and `session_index.jsonl` had no new entries, and `auth.json` and `config.toml` were unchanged.

## E07 · Terminal

Two disposable prototypes in [`spikes/terminal/`](../spikes/terminal/) share one recorded conversation (`replay.cpp`) on Qt's event loop. `e07-line` is a raw-mode line editor read through `QSocketNotifier`. `e07-ftxui` uses FTXUI v7.0.3 in `TerminalOutput` mode, pumped by a 10 ms `QTimer` calling `ftxui::Loop::RunOnce()`. A pty driver runs the same script against both: submit, type a draft while text streams, resize, answer the approval with the draft still typed, submit the draft as turn 2, Ctrl+C turn 2, `/exit`. Recorded 2026-12-14 on Qt 6.12.1.

- Reproduce: `cmake -S spikes/terminal -B spikes/terminal/build -G Ninja && cmake --build spikes/terminal/build && python3 spikes/terminal/drive.py`
- Evidence: [`spikes/evidence/terminal/e07.json`](../spikes/evidence/terminal/e07.json)

| Check | Line-oriented | FTXUI |
|---|---|---|
| Input typed during streaming kept, then submitted | Verified | Verified |
| Resize while streaming | Verified (SIGWINCH via self-pipe) | Verified |
| Inline approval answered with a draft present | Verified | Verified |
| Ctrl+C interrupts the active turn; idle Ctrl+C clears input, doesn't exit | Verified | Verified (after `ForceHandleCtrlC(false)`) |
| Output order (text, approval, answer, result, turn 2, interrupt) | Verified | Verified |
| Terminal restored after `/exit` and after SIGTERM mid-stream | Verified | Verified |
| Refuses to start without a terminal (exit 2) | Verified | Verified |
| Bytes written for the scripted session | 6.4 KB | 32 KB (whole frame redrawn per change) |
| Idle wakeups over 10 s | 0 | about 1,000 (timer pump), 1 CPU tick |
| Stripped binary | 56 KB | 677 KB |
| Finished text in terminal scrollback | Yes: committed lines are printed once | No: the transcript is part of a frame redrawn in place, so text past the frame height is not left in scrollback |
| Dependency | None beyond Qt Core and POSIX termios | FTXUI, not in the CachyOS/Arch repositories checked; fetched at configure time (network at build) or vendored |
| Qt integration | Native: stdin and SIGWINCH are socket notifiers | Needs a polling timer, or a custom bridge to FTXUI's own input thread |

**Choice for 0.1b: line-oriented.** Both meet the behavioral checks, so the deciding factors are scrollback, idle cost, packaging and Qt fit, and the line-oriented approach wins each. Its cost is owning the line editor: UTF-8 cursor movement, history, multi-line input, wide characters and wrapping are not in the prototype and must be built and tested in 0.1b. Revisit FTXUI only for a full-screen mode, using the alternate screen. The decision and trade-offs go into `docs/design.md`.

## E08 · Delegation

A harmless mock task, `licode_delegate(task, correlation_id)`, served by [`spikes/lib/mcp_bridge.py`](../spikes/lib/mcp_bridge.py), returns `DELEGATED <correlation_id>: <task reversed>`. A parent path counts as correlated when:

- the host sees the call;
- the tool result carries the same call ID and the expected text;
- the model receives that result.

The child check runs an independent second session next to the parent, cancels it mid-work, and confirms the parent is unaffected. Recorded 2026-12-14. Scheduling and worktrees are left to the delegation milestone.

- Reproduce Claude (contacts Anthropic: three short Haiku sessions): `python3 spikes/claude/e08_delegation.py`
- Reproduce Codex (local mock): `python3 spikes/codex/e08_delegation.py`
- Evidence:
  - [`spikes/evidence/claude/2.1.346/e08-delegation.json`](../spikes/evidence/claude/2.1.346/e08-delegation.json)
  - [`spikes/evidence/codex/0.177.4/e08-delegation.json`](../spikes/evidence/codex/0.177.4/e08-delegation.json)

| Runtime | Path | Result | Observation |
|---|---|---|---|
| Claude 2.1.346 | Parent: tool served by Licode in process (SDK MCP server) | Verified | Name the server in `initialize.sdkMcpServers` and pass `--mcp-config '{"mcpServers":{"licode":{"type":"sdk","name":"licode"}}}'`. Init reports it `connected` with `source: sdk`. Claude relays `initialize`, `notifications/initialized`, `tools/list` and `tools/call` as `mcp_message` control requests. The host answers with `{"mcp_response": <JSON-RPC>}`. The tool needs a normal `can_use_tool` approval, whose `tool_use_id` matches the `tool_result`. No extra process and no socket. |
| Claude 2.1.346 | Parent: private stdio MCP bridge | Verified | `--mcp-config` with `--strict-mcp-config` gives the bridge to this session only. Same approval and correlation. |
| Claude 2.1.346 | Child: independent session, cancelled | Verified | `interrupt` while the child streams ends it with `error_during_execution`, `terminal_reason: aborted_streaming`. The child process exits 1 when its input closes after an interrupted turn, so the adapter must treat that as cancelled, not failed. The open parent's next turn succeeds. |
| Codex 0.177.4 | Parent: host-registered tool (`dynamicTools`) | Verified, **experimental API** | `thread/start.dynamicTools` is rejected ("requires experimentalApi capability") unless `initialize.capabilities.experimentalApi` is `true`. With it, the tool is offered to the model as a plain function. Codex calls back with an `item/tool/call` server request (`callId`, `tool`, `arguments`). The host answers `{"success": true, "contentItems": [{"type": "inputText", "text": ...}]}`, and the model receives the output under the same call ID. No approval request. |
| Codex 0.177.4 | Parent: private stdio MCP bridge | Verified | `thread/start.config.mcp_servers` adds the bridge to this thread only. It works in an untrusted folder and writes no trust. The model sees it as namespace `mcp__licode_bridge`. Approval arrives as `mcpServer/elicitation/request` with `_meta.codex_approval_kind: "mcp_tool_call"`, the tool name and its parameters. Answered with `{"action": "accept"}`. The bridge did not receive `ACCESS_TOKEN`. |
| Codex 0.177.4 | Child: independent app-server process, cancelled | Verified | The parent completes turns while the child runs `sleep 30`. `turn/interrupt` ends the child turn `interrupted` at once, its process exits 0, and the parent's next turn completes. |

**For the delegation design:**

- **Parent results:** the private MCP bridge is the path that works stably on both runtimes. Claude's in-process SDK server avoids a helper process. Codex's dynamic tools avoid one too, but depend on an experimental API.
- **Native sub-agents:** both runtimes have their own. Codex offers a `multi_agent_v1` tool namespace to the model by default, and Claude has its Task tool. Neither was exercised here, and Licode-managed children don't depend on them.



## Compaction (0.2)

Recorded 2026-12-19, in temporary projects using the existing sign-in, a synthetic word and restricted launch. The older binaries were extracted from the package cache without installation.

| Runtime | Manual protocol | Result |
|---|---|---|
| Claude 2.1.346 | stream-json user message containing `/compact`; `system/compact_boundary` with `compact_metadata.trigger: manual`, `pre_tokens: 25007`, `post_tokens: 8449` | Verified: successful result, the next prompt recalled the synthetic word. |
| Claude 2.1.353 (unverified runtime patch) | Same message, token counts 25146 → 8417 | Same successful result and recall. |
| Codex 0.177.4 and 0.178.0 | `thread/compact/start {threadId}`, empty acknowledgement, `turn/started`, `item/started` and `item/completed` of type `contextCompaction`, `turn/completed` | Verified on both versions: ephemeral thread, successful compaction turn and successful follow-up. Neither pinned item schema reports boundary token counts. |

A second live check through Licode's app-server used Claude 2.1.353 and Codex 0.178.0. Both kept the model, Manual mode and Session diff. A subsequent edit/command asked for approval and was denied. The test file stayed unchanged. Codex interrupted a compaction turn normally. Claude acknowledged an interrupted compaction with a successful result and no boundary. Licode now reports that as interrupted. Empty context produced no Claude boundary (reported as an unconfirmed compaction). Codex completed it with a boundary. Both remained usable. Explicit failure results and interrupted requests are covered by the synthetic fixtures.

The compaction interval itself created no transcript for the Claude or Codex test session and changed no checked profile/configuration files. Claude's normal run changed `~/.claude.json` outside the compaction interval. A concurrent Codex transcript changed, but neither an original nor a new transcript belonging to the ephemeral test thread was found. These checks cover Claude's project transcripts, history, settings and profile, and Codex's sessions, session index, config and auth file metadata.

**Automatic compaction.** Claude uses the same boundary shape with trigger `auto`. The restricted launch does not set an auto-compaction disabling flag. Inherited `DISABLE_*` environment variables are filtered by the same runtime environment policy as other host controls. Codex's pinned schema contains `model_auto_compact_token_limit` and `model_auto_compact_token_limit_scope`. Licode's thread configuration leaves these unset. The canonical event is emitted for a completed `contextCompaction` item within an ordinary turn, with trigger `auto`. Tests in `test_session` and `test_codex` replay an automatic boundary with an approval open, then finish the same turn and continue. A live full-context trigger (which would consume substantial context) remains unverified and is reported in doctor.

Fixtures: `tests/fixtures/synthetic-compaction-claude.jsonl` and `tests/fixtures/synthetic-compaction-codex.jsonl`. Run with `ctest --test-dir build -R 'test_session|test_codex|test_interactive|test_app_server|test_desktop_e18'`.
