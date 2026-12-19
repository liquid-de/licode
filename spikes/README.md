# Phase 0 spikes

Disposable prototypes for [Phase 0](../docs/PLAN-PHASE-0.md). Production code starts in Phase 1; nothing here is built by CMake or shipped.

## Prerequisites

- Python 3.11 or later (no extra modules), Git, `jq` for reading results.
- For E07 only: CMake 3.24+, Ninja, a C++20 compiler and Qt 6 Core. Configuring `spikes/terminal` downloads FTXUI v7.0.3 from GitHub (pinned by commit) into `spikes/terminal/build/_deps/`.
- Claude Code 2.1.346 and Codex 0.177.4, resolved from a filtered `PATH` (`~/.local/bin`, `/usr/local/bin`, `/usr/bin`, `/bin`). Evidence for other versions goes in separate version folders.
- For runs that contact Anthropic: an existing Claude Code sign-in. The spikes never read or copy credential files.

## Where state goes

Fixture projects, raw traces, debug logs and result files live under `$LICODE_SPIKE_DIR`, default `${XDG_CACHE_HOME:-~/.cache}/licode-phase0`. Delete that folder to clean up. Only sanitized evidence is written into the repository, under `spikes/evidence/` and `protocol/`.

Keep `$LICODE_SPIKE_DIR` out of folders laid out like an agent session scratchpad (`claude/<project>/<session>/scratchpad` or `claude/s/<id>`): Claude Code 2.1.346 refuses to load `CLAUDE.md` from such paths, which skews discovery results.

Every runtime runs with a clean environment (`spikes/lib/licode_spike.py`, `clean_env`). Only locale, home, XDG and D-Bus variables pass through. Any `CLAUDE*`, `ANTHROPIC*`, `CODEX*` or `OPENAI*` variable from the calling shell or a host agent session is dropped, so results reflect the runtime's own defaults.

## Commands

Run from the repository root.

| Command | Contacts a provider | What it does |
|---|---|---|
| `python3 spikes/fixtures/make_fixtures.py --name NAME [--no-git] [--no-claude-md]` | No | Builds an `ancestor/proj/nested` fixture with canary instructions and marker-only hooks, MCP servers and Codex notify config. Prints its path. |
| `env -i HOME="$HOME" USER="$USER" PATH=/usr/bin:/bin LANG=C.UTF-8 codex app-server generate-json-schema --out protocol/codex/<version>/schema` (run from `/`) | No | Pins the Codex app-server schema. See `protocol/codex/<version>/NOTES.md`. |
| `python3 spikes/claude/e01_e04_startup.py [--only CONFIG ...] [--model haiku]` | Yes, Anthropic: one short turn per configuration, 9 by default | E01 discovery and E04 restricted startup for Claude Code. |
| `python3 spikes/claude/e05_workflow.py [--only CASE ...] [--model haiku]` | Yes, Anthropic: about 10 short sessions | E05 approvals, modes, interruption and unattended denial. Writes sanitized fixtures to `protocol/claude/<version>/`. |
| `python3 spikes/claude/e02_e03_entries.py [--only e02 e03-default e03-restricted e03-resume] [--case NAME ...]` | Yes, Anthropic: about 14 short turns | E02 individual approvals (with a local 401 listener for provider-URL overrides) and E03 live changes and resume. `e03-resume` persists one fixture session under `~/.claude/projects/`. |
| `python3 spikes/claude/e08_delegation.py [--only sdk-mcp stdio-bridge] [--model haiku]` | Yes, Anthropic: three short sessions | E08 parent delegation through an in-process SDK MCP server and a private stdio bridge (`spikes/lib/mcp_bridge.py`), and an independent child session that is cancelled. |
| `python3 spikes/codex/e01_e04_e06.py [--only CASE ...]` | No: synthetic `CODEX_HOME`, local mock Responses endpoint (`spikes/lib/mock_responses.py`) and a synthetic `ACCESS_TOKEN` | Codex E01 discovery, E04 restricted startup and the trust side effect, hook trust and changed definitions, E06 credential isolation. |
| `python3 spikes/codex/workflow.py [--only CASE ...]` | No: same synthetic setup | Codex 0.2 workflow: approvals, interrupt, overrides, resume, fork, history, account status, provider error and runtime exit. Writes sanitized fixtures to `protocol/codex/<version>/fixtures/`. |
| `python3 spikes/codex/user_home.py [--only CASE ...]` | No: same synthetic setup | The user's-own-`CODEX_HOME` decision for 0.2: a per-thread `untrusted` pin against a folder the home trusts, an ephemeral fork of a saved thread, and `skills/extraRoots/set`. |
| `python3 spikes/codex/e08_delegation.py [--only CASE ...]` | No: same synthetic setup | E08 parent delegation through `dynamicTools` (experimental API) and a private stdio bridge, and an independent child app-server that is cancelled. |
| `cmake -S spikes/terminal -B spikes/terminal/build -G Ninja && cmake --build spikes/terminal/build` | No (downloads FTXUI from GitHub at configure time) | Builds the E07 prototypes `e07-line` and `e07-ftxui`. |
| `python3 spikes/terminal/drive.py` | No | Drives both prototypes under a pseudo-terminal with the same script and writes `spikes/evidence/terminal/e07.json`. |

### `e01_e04_startup.py`

Each configuration builds a fresh fixture, runs `claude -p` once in the project root (or `nested/` for `default-nested`), and records:

- **Markers.** Files touched by ancestor, project, local and nested hooks and by ancestor and project MCP servers. These are deterministic.
- **`InstructionsLoaded` events.** Licode's own `--settings` adds an observer hook that logs every instruction file as it loads, with its load reason. Deterministic while flag-settings hooks run, which is every configuration except `safe-mode` and `bare`.
- **The stream-json `system/init` message.** MCP server status and canary skills, commands and agents.
- **Canary words the model reports.** Indicative only: absence is weak evidence.

Expected observations for 2.1.346 are in [capabilities.md](../docs/capabilities.md#claude-code-21346). Raw traces go to `$LICODE_SPIKE_DIR/traces/`, results to `$LICODE_SPIKE_DIR/results/`. A sanitized copy goes to `spikes/evidence/claude/<version>/e01-e04-startup.json`.

The startup runs use `--permission-mode manual --permission-prompts none --no-session-persistence`, so nothing waits for approval and Claude keeps no transcript. Claude Code still records each fixture folder in its own user configuration (`~/.claude.json`), as it does for any folder it starts in.

## Sanitizing

`licode_spike.sanitize` replaces:

- credentials and bearer tokens, including values under secret-looking keys;
- account, email and organization identifiers;
- the home directory, user name and spike directory paths;
- private reasoning blocks.

It keeps request, session and tool-use IDs so message relationships survive. Review retained files before committing them.
