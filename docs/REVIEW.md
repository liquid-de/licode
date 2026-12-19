# Licode plan review

Updated 2026-12-14. This review records decisions and pending verification against [the implementation plan](PLAN.md).

**Resolved** means the product decision is settled. **In plan** identifies work that still requires design, compatibility or release checks. **Open** marks a decision still needed. The engineering checklist tracks verification separately from product decisions.

| # | Item | Status |
|---|---|---|
| 1 | Own the mode definitions and define native Auto | in plan |
| 2 | Make untrusted-project startup fail closed | resolved |
| 3 | Define exactly what the 0.1 diff represents | resolved |
| 4 | Use consistent permission terminology | resolved |
| 5 | Specify headless permission behavior and flags | resolved |
| 6 | Scope raw-event logging and deletion | resolved |
| 7 | Claude `-p` loads untrusted project hooks and MCP servers | in plan |
| 8 | Runtime-reported cost is an estimate | resolved |
| 9 | Interactive terminal and executable naming | resolved |
| 10 | Rule importer syntax | resolved |
| 11 | License, provider discovery and authentication | in plan |
| 12 | Child sessions across models and providers | in plan |

## High priority

### 1. Own the mode definitions and define native Auto (in plan)

Claude's Auto reviewer can still leave individual requests for the user, including explicit ask rules and tools that need user input. Keep the approval UI available.

**Decision.** Licode owns the permission mode definitions, and the initial interface uses Claude Code's mode names. Each adapter delegates to the runtime when its behavior satisfies the Licode definition. Auto still uses approval cards for requests that need a human decision.

**Deferred.** Before enabling native Auto, define its reviewer, review policy, and behavior when review fails or is unavailable.

### 2. Make untrusted-project startup fail closed (resolved)

**Decision.** Both products check trust before launch. An untrusted project can use chat only when the runtime can keep project configuration inactive. Otherwise both interactive interfaces disable **Open restricted** and headless runs exit before launching the agent. The interactive interfaces also offer **Cancel** and **Trust project**.

Licode remembers trust across restarts and allows revocation in Settings. Independent approvals cover hooks, MCP servers, helpers, notifications, environment overrides and routing changes. Include inherited sources and revalidate live changes before activation. Block runtimes that cannot enforce these conditions.

### 3. Define exactly what the 0.1 diff represents (resolved)

**Decision.** In 0.1, the default **Session** view shows net changes since session start, including concurrent edits from other processes. **Working tree** shows all current Git changes, including pre-existing staged, unstaged and untracked work. Outside Git, offer only Session. Apply exclusions and memory limits, with metadata for binary and oversized files. Both views support per-file and overall review.

**Deferred.** Add **Agent**, **External** and **Mixed** labels when Licode can track attribution reliably. Allow selective reversal only when Licode can preserve pre-existing work and subsequent edits.

### 7. Claude `-p` loads untrusted project hooks and MCP servers (in plan)

Claude print mode can activate hooks, helpers, environment settings and MCP servers before Licode receives an approval request. Check the effective configuration for each supported launch path, including inherited sources and runtime reloads.

**Verification planned.** Start with `--setting-sources user` under subscription sign-in and verify any additional flags needed to isolate project settings. Explain which personal customizations are lost if the verified fallback requires `--safe-mode`.

## Engineering checks

Each row tracks work to verify before its target milestone. Record Phase 0 evidence by runtime version in `docs/capabilities.md` and implementation choices in `docs/design.md`.

| ID | Target | Verification still due |
|---|---|---|
| E01 | Phase 0 | Claude 2.1.346 verified: [discovery results](capabilities.md#e01--discovery-default-launch-no-restriction-flags). Codex 0.177.4: project `AGENTS.md` and skills load untrusted; config, MCP servers and hooks need trust; hooks need individual trust. [Results](capabilities.md#e01--discovery). |
| E02 | Phase 0 | Claude 2.1.346: hooks, MCP servers and `env` can be approved one at a time under restricted launch. A project `apiKeyHelper` runs untrusted, and a project `ANTHROPIC_BASE_URL` sends the user's credential to the project's URL. No switch yet loads project instructions without project executables. Notifications blocked. [Results](capabilities.md#e02--individual-approvals). Codex pending. |
| E03 | Phase 0 | Claude 2.1.346: project settings reload mid-session without approval at default launch; restricted launch and Licode's `--settings` file don't reload; resume follows the current launch flags. [Results](capabilities.md#e03--live-changes-and-resume). Codex 0.177.4: a changed hook definition becomes `modified` and stays inactive; mid-session changes not yet run. [Results](capabilities.md#e03--definition-changes-codex). |
| E04 | Phase 0 | Claude 2.1.346: `--setting-sources user` [verified](capabilities.md#e04--restricted-startup), including against helpers, URL overrides and live changes; personal `CLAUDE.md` retention blocked. Codex 0.177.4: read-only start is restricted; **`workspace-write` at `thread/start` persists folder trust**, so grant writes per turn instead. [Results](capabilities.md#e04--restricted-startup-and-the-trust-side-effect). |
| E05 | Phase 0 | Claude 2.1.346 verified for Manual, Accept edits, Auto (allow path), Plan, interruption and unattended denial. Login status resolved: `claude auth status --json` gives `loggedIn`, `authMethod` and `apiProvider` (Licode reads only these; the output also holds account details). Explicit permission failure and fork still open. [Results](capabilities.md#e05--approvals-modes-and-outcomes-01-workflow). |
| E06 | Phase 0 | **Fails** on Codex 0.177.4: shell (when pinned), MCP servers and provider destination are isolated, but trusted hooks inherit `ACCESS_TOKEN`. Live ChatGPT sign-in stays disabled. [Results](capabilities.md#e06--credential-isolation). |
| E07 | Phase 0 | Done: both prototypes pass input preservation, resize, inline approval, interrupt and restoration. **Line-oriented chosen for 0.1b** (scrollback, no idle polling, no extra dependency); FTXUI kept for a possible full-screen mode. [Results](capabilities.md#e07--terminal). |
| E08 | Phase 0 | Done: a correlated parent result works through a private stdio MCP bridge on both runtimes, through Claude's in-process SDK MCP server, and through Codex `dynamicTools` (experimental API only). An independent child session can be cancelled on both without affecting the parent. [Results](capabilities.md#e08--delegation). |
| E09 | 0.1a | Done: `tests/test_discovery.cpp` covers PATH order and fallback folders, empty and relative entries, project-local candidates (directly and through file or directory symlinks), override errors with no fallback search, and `doctor` exit codes 0, 1 and 2 (unverified version, not signed in, broken override). Doctor's probes run from `/`, and its output holds no account details. |
| E10 | 0.1a | Done: `tests/test_headless.cpp` replays the recorded E05 fixtures and synthetic ones through a fake `claude`: plan delivery, recovered denials (Licode's and Claude's), auth failure `4`, error result `1`, missing result `1`, mode not preserved `6`, refused modes `3`/`6`, untested version `5`, handshake timeout `5`, Ctrl+C `130`, noisy and chunked output, restricted launch flags and JSON denial records. After review: the prompt waits for a successful `initialize` response (rejected handshake, early result and pre-handshake noise give `5`), malformed results give `1`, and `--strict-mcp-config` and `--include-partial-messages` match the recorded launches. Live with Claude 2.1.346 and Haiku: a plain run, a denied Edit (file unchanged, exit `0`) and Ctrl+C mid-stream (`130`). Exit codes `3` and `8` from a runtime result stay unverified. |
| E11 | 0.1a | Done: `tests/test_privacy.cpp` checks 0700/0600 creation, refusal of group-writable, symlinked or foreign-owned configuration, that `-p` and `doctor` write nothing under HOME, XDG folders or the project, and that synthetic secrets and private reasoning never reach stdout or stderr, including across the stream redactor's hold limit. Probes and runs get the allowlisted environment of the Phase 0 spikes (no `ANTHROPIC_*`, `CLAUDE*`, `NODE_*` or proxy variables; project `PATH` entries removed), checked through the fake runtime's view of its environment. Live: `--no-session-persistence` wrote no transcript, but Claude still creates an empty `~/.claude/projects/<folder>/memory/`. |
| E12 | 0.1b | Done: `tests/test_core.cpp` and `tests/test_interactive.cpp` cover `doctor` winning over a folder of that name, `-C ./doctor`, `-C` making every other word the prompt, a reserved word in another position as an error, an existing folder as the first word, and path-like typos or files exiting `2` before any probe. `/model` lists and accepts only the models Claude's `initialize` response offers; with the recorded fixtures, which carry no list, it is refused (`tests/test_session.cpp`). Live with 2.1.346: the list matched Claude's. |
| E13 | 0.1b | Done: `tests/test_diff.cpp` covers per-file and total snapshot budgets and the file limit (listed by size and hash, counts marked incomplete), ignored output and a tracked file under an ignored folder, binary files, a non-Git folder (top-level `.gitignore` applied, Working tree unavailable), a broken `.git`, pre-existing staged and unstaged work kept out of the Session diff with the index unchanged, project clean filters, textconv, external diff and fsmonitor never run, and secrets redacted before comparison. |
| E14 | 0.1 | Check integrated desktop and terminal behavior, license, applicable Anthropic terms, branding and built-in login choices. |
| E18 | 0.1c | Tests done, live checks open. `tests/test_app_server.cpp` runs `licode app-server` against the fake `claude`: the same refusals and exit codes as `licode -p` for an unsafe profile folder (`7`), bad settings (`1`), Bypass without opt-in (`3`), missing or untested runtime (`5`) and Auto (`6`), compared with `licode -p` in the same sandbox; the trust prompt before any start; ended sessions (`5`, `6`, `1`); raw events only in Developer mode; redaction; and that the server and its runtimes stop on stdin close, `shutdown`, SIGTERM, SIGKILL of the server and the death of its parent. `test_desktop_e18` (`licode-desktop/test/e18.ts`, Electron headless) checks the window's web preferences, the renderer's seccomp sandbox, no Node in the renderer, a frozen bridge with a fixed list, the CSP header blocking `eval` and inline scripts, no network or remote images, no files outside the bundle, blocked navigation, new windows and `webview`, denied permissions and media, bridge parameter validation, folders handed out only once, the KDE title bar geometry and colours, KDE colour schemes and appearance switching, the font order, the layout (an empty chat centres the composer, the Session panel starts hidden, the title bar's model picker lists the offered models with the current one checked and icons as `data:` images), Copy through the bridge with its size limit, the session panel (its five sections, the branch following a checkout, Add creating `~/.claude/CLAUDE.md` only after its diff was shown, a memory entry deleted only after a confirmation, MCP servers shown inactive with no control and no URL or header, Outputs with Show more opening a file's diff, and `context/*` bridge validation), and that the app-server and runtime stop with the app. The `context/*` requests have their own `test_app_server` cases with synthetic home folders: branch, detached HEAD, worktrees and non-Git folders; instruction status by scope; saves only with the hash read, never through symbolic links, never to unlisted files (settings, credentials, paths); redacted files read-only; project edits that leave trust and the launch unchanged; memory edit and delete; MCP servers by name and transport only. Live with 2.1.346: the app-server started Claude and read its models, but no turn ran because the machine's Claude sign-in had expired. Still open: a live turn, approval and interrupt in the window, and the [open checks](design.md#desktop-app-electron) on KWin, crash lifetime, start-up cost and accessibility. |
| E15 | 0.2 | Verify opaque host ID, issued client ID, matching client names, OAuth renewal, thread resume and sign-out. |
| E16 | 0.3 | Verify Claude's `--no-session-persistence`, other adapters' history behavior and temporary-session disclosures. |
| E17 | 1.0 | Verify direct Gemini tool calls and offline local coding. |

## Medium priority

### 4. Use consistent permission terminology (resolved)

The plan uses **permission mode** for the selected mode, **approval request** for an individual action, and "permission-mode change" and "mode availability" in capabilities and tests. No "permission intent" wording remains.

### 5. Specify headless permission behavior and flags (resolved)

**Decision.** `licode -p` defaults to `manual`. The other `--permission-mode` values are `accept-edits`, `auto`, `plan` and `bypass`. Bypass requires the user's settings opt-in and an explicit flag on each run. Project trust always applies.

Since Claude Code 2.1.302, `claude -p` defaults to Manual when no mode is configured. Licode passes the selected mode explicitly and denies any remaining request for human approval immediately. Substituting Claude's separate `dontAsk` mode could change which actions are allowed.

The [headless CLI contract](PLAN.md#headless-cli-behavior) uses structured outcomes. Successful completion or plan delivery returns `0`, an explicit terminal permission failure returns `3`, and an unclassified failure returns `1`. Record reported denials even on success. A denied transition from a delivered plan to implementation leaves the run in Plan mode.

### 6. Scope raw-event logging and deletion (resolved)

**Decision.** The [privacy and storage policy](PLAN.md#privacy-storage-and-deletion) keeps saved conversations until the user deletes them. Both products redact sensitive values before storage, indexing, diagnostics and debug display. Environment dumps and private reasoning are excluded.

In 0.1, Developer mode shows sanitized events in memory. In 0.3, add saved history, temporary sessions, storage preferences and deletion controls. In 1.0, add custom redaction patterns and optional disk diagnostics that expire after seven days. Temporary sessions keep Licode history and diagnostics in memory even when disk logging is enabled.

Deletion covers Licode's transcript, associated attachments, diffs, tool output, diagnostics and index entries. Project files and worktrees are preserved. Explain independent runtime history and the limits of logical deletion in SQLite and WAL files.

### 8. Runtime-reported cost is an estimate (resolved)

Claude's `total_cost_usd` and per-model cost breakdown are client-side estimates that can differ from the actual bill. The documentation does not say how they relate to subscription usage.

**Decision.** Label Claude Code's cost as an estimate and preserve its source.

### 9. Interactive terminal and executable naming (resolved)

**Decision.** Running `licode` opens an [interactive terminal session](PLAN.md#interactive-terminal) in the current folder. An initial prompt starts the first turn and leaves the conversation open. `licode -p` runs unattended and exits. `licode-desktop` and `licode --desktop` open the desktop app.

The 0.1 terminal streams responses, handles trust and approvals inline, supports slash commands and lets users interrupt turns. From 0.3, a saved session can continue in either interface with one active controller at a time.

## Low priority

### 10. Rule importer syntax (resolved)

Claude accepts both `Bash(npm run test *)` and the trailing `:*` spelling. The space matters because `Bash(git commit*)` also matches `git commit-tree`.

**Decision.** The importer preserves word boundaries for both spellings and reports unsupported rules.

### 11. License, provider discovery and authentication (in plan)

**Decision.** Use GPL-3.0-or-later across Licode, preserve third-party notices and include a root license. Both products share executable discovery, manual overrides and provider settings. Add `licode doctor` for diagnostics. See [Provider setup and diagnostics](PLAN.md#provider-setup-and-diagnostics).

Claude Code handles its own sign-in. In 0.2, use the open-source Sign in with ChatGPT flow for Codex and store Licode-managed credentials in KWallet via QtKeychain. In 1.0, support direct Gemini API access, OpenRouter and [offline local models](PLAN.md#local-models) through Ollama, LM Studio and compatible servers. Dedicated Gemini protocol support follows in 1.x.

**Release checks.** Confirm the root license and applicable Anthropic integration conditions before 0.1. Verify OpenAI registration, eligibility and credential lifecycle before 0.2. Verify Gemini tool use and offline local coding before 1.0.

## Architectural features

### 12. Child sessions across models and providers (in plan)

Astra is an illustrative planning model in the [delegation example](PLAN.md#child-sessions-across-models-and-providers). Resolve actual model IDs from configured providers. The proposed 1.1 release uses one level of children and a shared orchestration component. Parent adapters need a verified tool interface or private MCP bridge. Check permissions, offline and temporary sessions, isolated parallel edits, cancellation, failure reporting and usage accounting.

### Product layout (resolved)

The plan keeps `licode-cli/` and `licode-desktop/` as distinct top-level product folders backed by a shared `licode-core/`, with separate executable and install targets. Since 2026-12-16 the desktop is an Electron app that reaches the core only through `licode app-server` ([decision](design.md#desktop-app-electron)).

## References

- Claude Code permissions: <https://code.claude.com/docs/en/permissions>
- Claude Code permission modes: <https://code.claude.com/docs/en/permission-modes>
- Claude Code headless mode: <https://code.claude.com/docs/en/headless>
- Claude Code CLI reference: <https://code.claude.com/docs/en/cli-reference>
- OpenAI Codex app-server integration overview: <https://developers.openai.com/blog/codex-as-a-platform>
- [Claude project configuration and reloads](https://code.claude.com/docs/en/settings)
- [Claude instruction discovery](https://code.claude.com/docs/en/memory)
- [Anthropic legal and compliance guidance](https://code.claude.com/docs/en/legal-and-compliance)
- [Sign in with ChatGPT](https://developers.openai.com/siwc/quickstart)
- [Open-source registration and host IDs](https://developers.openai.com/siwc/token-sharing-open-source)
- [Codex app-server authentication](https://developers.openai.com/siwc/token-sharing-open-source/codex-app-server)
- [Gemini API compatibility](https://ai.google.dev/gemini-api/docs/openai)
- [Ollama compatibility](https://docs.ollama.com/api/openai-compatibility)
- [LM Studio compatibility](https://lmstudio.ai/docs/developer/openai-compat)
