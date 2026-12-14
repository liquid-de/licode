# Licode plan review

Reviewed 2026-12-14, updated the same day after checking against the installed Claude Code 2.1.346 and Codex 0.177.4 and the current Claude Code documentation. The plan has a clear product direction, staged releases, capability-gated adapters, and explicit local-only history.

Each item has a status: **open** items must be resolved in `docs/design.md` (written in Phase 0) before the affected phase is implemented; **in plan** items are now reflected in `docs/PLAN.md`, sometimes with a design decision still to make; **resolved** items need nothing further.

| # | Item | Status |
|---|---|---|
| 1 | Own the mode definitions and define native Auto | in plan (ownership settled, native Auto design deferred) |
| 2 | Make untrusted-project startup fail closed | resolved |
| 3 | Define exactly what the 0.1 diff represents | resolved |
| 4 | Use consistent permission terminology | resolved |
| 5 | Specify headless permission behavior and flags | resolved |
| 6 | Scope raw-event logging and deletion | resolved |
| 7 | Claude `-p` loads untrusted project hooks and MCP servers | in plan |
| 8 | Runtime-reported cost is an estimate | in plan |
| 9 | Interactive terminal and executable naming | resolved |
| 10 | Rule importer syntax | in plan |
| 11 | License, provider discovery and authentication | Decisions settled, release checks pending |
| 12 | Child sessions across models and providers | in plan, proposed for 1.1 |

## High priority

### 1. Own the mode definitions and define native Auto (in plan)

Claude's Auto mode uses a classifier model to review actions; it is not simply an allowlist or a no-prompt switch. Even in Auto, Claude still prompts for explicit ask rules, `AskUserQuestion`, MCP tools that require user interaction, writes to protected paths, certain critical-path removals, and reads from network paths. The plan describes Auto in Claude's vocabulary, but does not yet specify how Licode's own engine will implement it.

**Decision.** Licode owns the permission mode definitions, and the initial interface uses Claude Code's mode names. Each adapter delegates to the runtime when its behavior satisfies the Licode definition. Auto still uses approval cards for requests that need a human decision.

**Deferred.** Before enabling native Auto, define its reviewer, review policy, and behavior when review fails or is unavailable.

### 2. Make untrusted-project startup fail closed (resolved)

**Decision.** Both products check trust before launch. An untrusted project can use chat only when the runtime can keep project configuration inactive. Otherwise both interactive interfaces disable **Open restricted** and headless runs exit before launching the agent. The interactive interfaces also offer **Cancel** and **Trust project**.

Licode remembers trust across restarts and allows revocation in Settings. Each project hook and MCP server needs its own approval, renewed if its definition changes. Even in trusted projects, Licode blocks a launch that would activate unapproved entries. Phase 0 verifies which runtime versions can meet these requirements.

### 3. Define exactly what the 0.1 diff represents (resolved)

**Decision.** In 0.1, the default **Session** view shows net changes since session start, including concurrent edits from other processes. **Working tree** shows all current Git changes, including pre-existing staged, unstaged and untracked work. Both views support per-file and overall review.

**Deferred.** Add **Agent**, **External** and **Mixed** labels when Licode can track attribution reliably. Allow selective reversal only when Licode can preserve pre-existing work and subsequent edits.

### 7. Claude `-p` loads untrusted project hooks and MCP servers (in plan)

Claude's headless documentation says that without `--bare`, `claude -p` runs the hooks in a project's `.claude/settings.json` and connects the servers in its `.mcp.json` even in a folder that was never trusted, with no trust dialog and no per-server prompt. Licode's trust prompt is therefore the only gate for the Claude adapter, and "Licode never answers a runtime trust prompt" does not apply because no prompt appears. `--bare` skips that discovery but authenticates only with `ANTHROPIC_API_KEY`, so it does not work with the user's subscription sign-in.

**Verification planned.** Phase 0 checks `--safe-mode`, `--setting-sources`, `--strict-mcp-config` with `--mcp-config`, and `--settings` under subscription sign-in. The desktop and CLI checks cover restricted startup, separate approvals, changed definitions and revoked trust.

### 12. Child sessions across models and providers (in plan)

**Decision.** A parent agent can delegate work to multiple child sessions with independent model and provider choices. The [delegation design](PLAN.md#child-sessions-across-models-and-providers) uses Astra planning and Claude Opus workers as an example. Licode coordinates the children and returns their results to the original parent session.

**Verification planned.** Check parent and child capabilities separately. Confirm permission limits, explicit provider selection, offline and temporary sessions, isolated parallel edits, cancellation, failure reporting and usage accounting. The proposed first release supports one level of delegation.

## Medium priority

### 4. Use consistent permission terminology (resolved)

The plan uses **permission mode** for the selected mode, **approval request** for an individual action, and "permission-mode change" and "mode availability" in capabilities and tests. No "permission intent" wording remains.

### 5. Specify headless permission behavior and flags (resolved)

**Decision.** `licode -p` defaults to `manual`. The other `--permission-mode` values are `accept-edits`, `auto`, `plan` and `bypass`. Bypass requires the user's settings opt-in and an explicit flag on each run. Project trust always applies.

Since Claude Code 2.1.302, `claude -p` defaults to Manual when no mode is configured. Licode passes the selected mode explicitly and denies any remaining request for human approval immediately. Substituting Claude's separate `dontAsk` mode could change which actions are allowed.

The [headless CLI contract](PLAN.md#headless-cli-behavior) defines stable exit codes across backends and reserves stdout for `text`, `json` or `stream-json`. Diagnostics go to stderr. A denied action leads to exit code `3` only if permissions prevent completion.

### 6. Scope raw-event logging and deletion (resolved)

**Decision.** The [privacy and storage policy](PLAN.md#privacy-storage-and-deletion) keeps saved conversations until the user deletes them. Both products redact sensitive values before storage, indexing, diagnostics and debug display. Environment dumps and private reasoning are excluded.

In 0.1, Developer mode shows sanitized events in memory. In 0.3, add saved history, temporary sessions, storage preferences and deletion controls. In 1.0, add custom redaction patterns and optional disk diagnostics that expire after seven days. Temporary sessions keep Licode history and diagnostics in memory even when disk logging is enabled.

Deletion covers Licode's transcript, associated attachments, diffs, tool output, diagnostics and index entries. Project files and worktrees are preserved. Explain independent runtime history and the limits of logical deletion in SQLite and WAL files.

### 8. Runtime-reported cost is an estimate (in plan)

Claude's `total_cost_usd` and per-model cost breakdown are client-side estimates that can differ from the actual bill. The documentation does not say how they relate to subscription usage.

**Resolution:** the plan labels runtime-reported cost by its source as an estimate, not a charge.

### 9. Interactive terminal and executable naming (resolved)

**Decision.** Running `licode` opens an [interactive terminal session](PLAN.md#interactive-terminal) in the current folder. An initial prompt starts the first turn and leaves the conversation open. `licode -p` runs unattended and exits. `licode-desktop` and `licode --desktop` open the desktop app.

The 0.1 terminal streams responses, handles trust and approvals inline, supports slash commands and lets users interrupt turns. From 0.3, a saved session can continue in either interface with one active controller at a time.

## Low priority

### 10. Rule importer syntax (in plan)

The plan cited only `Bash(prefix:*)`. Claude documents the space form, `Bash(npm run test *)`, as the one its permission dialog writes; `:*` is an equivalent spelling recognized only at the end of a pattern. The space matters: `Bash(git commit*)` also matches `git commit-tree`.

**Resolution:** the importer accepts both forms with Claude's word-boundary semantics.

### 11. License, provider discovery and authentication (in plan)

**Decision.** Use GPL-3.0-or-later across Licode, preserve third-party notices and include a root license. Both products share executable discovery, manual overrides and provider settings. Add `licode doctor` for diagnostics. See [Provider setup and diagnostics](PLAN.md#provider-setup-and-diagnostics).

Claude Code handles its own sign-in. In 0.2, use the open-source Sign in with ChatGPT flow for Codex and store Licode-managed credentials in KWallet via QtKeychain. In 1.0, support direct Gemini API access, OpenRouter and [offline local models](PLAN.md#local-models) through Ollama, LM Studio and compatible servers. Dedicated Gemini protocol support follows in 1.x.

**Release checks.** Confirm the root license and applicable Anthropic integration conditions before 0.1. Verify OpenAI registration, eligibility and credential lifecycle before 0.2. Verify Gemini tool use and offline local coding before 1.0.

## Architecture note (resolved)

The plan keeps `licode-cli/` and `licode-desktop/` as distinct top-level product folders backed by a shared `licode-core/`, with separate executable and install targets.

## References

- Claude Code permissions: <https://code.claude.com/docs/en/permissions>
- Claude Code permission modes: <https://code.claude.com/docs/en/permission-modes>
- Claude Code headless mode: <https://code.claude.com/docs/en/headless>
- Claude Code CLI reference: <https://code.claude.com/docs/en/cli-reference>
- OpenAI Codex app-server integration overview: <https://developers.openai.com/blog/codex-as-a-platform>
