# Licode

Licode is a coding-agent client for the Liquid Desktop Environment. It runs
agent runtimes such as Claude Code under supervision Licode controls: Licode
sets the permission mode, answers approvals, keeps project configuration
inactive unless you trust the project, and redacts secrets from what it shows.

**Status: milestone 0.1a.** This release has the shared core, the Claude Code
adapter, `licode -p` (headless runs) and `licode doctor`. The interactive
terminal arrives in 0.1b, the desktop app and the Codex adapter later. See
[`docs/PLAN.md`](docs/PLAN.md).

## Supported runtime

| Runtime | Versions | Status |
|---|---|---|
| Claude Code | 2.1.346 | Verified. Any other version is refused (exit `5`) until it is checked. |
| Codex | — | Arrives in 0.2 |

Licode uses your existing Claude Code sign-in. It never reads credentials:
`licode doctor` asks `claude auth status` and keeps only whether you are
signed in, the sign-in method and the provider.

## Build

Needs CMake, Extra CMake Modules, Ninja and Qt 6 Core (Qt 6 Test for the tests).

```sh
cmake -B build -G Ninja -DCMAKE_INSTALL_PREFIX=/usr -DCMAKE_BUILD_TYPE=RelWithDebInfo
cmake --build build
ctest --test-dir build
sudo cmake --install build
```

The tests use a fake `claude` and the recorded protocol fixtures in
[`protocol/claude/2.1.346`](protocol/claude/2.1.346); they never start the
real runtime.

## Usage

```sh
licode doctor                 # what Licode found, and whether it can run
licode doctor --json
licode -p "Explain src/main.cpp"
licode -p "Plan a fix for the failing test" --permission-mode plan
licode -p "Rename foo to bar" --permission-mode accept-edits --output-format json
licode -C ~/src/project -p "…" --model haiku --output-format stream-json
```

### Permission modes

| Mode | Headless (`-p`) |
|---|---|
| `manual` (default) | Read-only tools run; anything that needs approval is denied. |
| `accept-edits` | File edits in the project run; other approvals are denied. |
| `plan` | Claude plans without changing files. A delivered plan counts as success (`plan_delivered: true`). |
| `auto` | Refused (exit `6`): its headless guarantees are not verified yet. |
| `bypass` | Refused. Exit `3` unless `allowBypassPermissions` is set; with it, exit `6` until verified. |

Headless runs have nobody to ask, so Licode denies every approval request at
once and keeps the mode you chose. Claude usually recovers from a denial; the
run then still exits `0`, and the denials are listed on stderr and in the
`denials` field of the JSON output. If Claude ever reports a different mode
from the one you asked for, Licode stops the run (exit `6`).

### Project configuration

Licode launches Claude with `--setting-sources user` and
`--strict-mcp-config`, so the project's `CLAUDE.md`, `.claude/` settings,
hooks, skills, commands, agents and `.mcp.json` stay inactive, and so do
the MCP servers in your own Claude Code settings. Licode lists them (`licode doctor`, stderr in
text mode, `project_configuration` in JSON). Trusting a project arrives with
a later milestone, once controlled loading of project instructions is verified.

### Output formats

- `text` (default): the result on stdout, notices and errors on stderr.
- `json`: one result object on stdout:
  `status`, `exit_code`, `result`, `error`, `permission_mode`,
  `plan_delivered`, `denials`, `denials_complete`, `project_configuration`,
  `runtime`, `usage` (tokens, and Claude's own cost estimate) and `num_turns`.
- `stream-json`: one JSON object per line: `run_started`, then events
  (`session_started`, `text`, `text_delta`, `tool_call`, `tool_result`,
  `approval_requested`, `approval_denied`, `usage`, `turn_completed`,
  `runtime_exited`, …), then the result object.

Every object carries `schema: 1`. Private model reasoning is never output.
Secrets that look like keys, tokens, passwords or private keys are replaced
by `[REDACTED]` everywhere Licode prints.

### Exit codes

| Code | Meaning |
|---|---|
| `0` | Success, including recovered denials and a delivered plan |
| `1` | Failure (an error result, or the runtime ended without a result), or a broken `settings.json` |
| `2` | Invalid arguments |
| `3` | Permission failure (`bypass` not allowed) |
| `4` | Not signed in |
| `5` | Runtime unavailable: not found, unusable override, untested version, failed start or handshake |
| `6` | Permission mode not supported, or not preserved by the runtime |
| `7` | Unsafe environment: `HOME` or an XDG folder is relative or inside the project |
| `130` | Interrupted (Ctrl+C or SIGTERM; a second signal stops the runtime at once) |

`licode doctor` exits `0` when at least one runtime is usable, `1` when none
is or the configuration has a critical error, and `2` for invalid arguments.

## Configuration

Licode keeps its own files in `~/.config/licode/` (`$XDG_CONFIG_HOME`). It
never creates them on its own in 0.1a; write them by hand if you need them.
Both the folder and the files must belong to you and must not be writable by
group or others (`chmod 700` / `chmod 600`), and must not be symlinks;
otherwise Licode refuses to use them.

`providers.json` sets the runtime executable instead of searching for it:

```json
{ "claude": { "path": "/usr/bin/claude" } }
```

The path must be absolute, executable and outside the project. Without it,
Licode searches each absolute `PATH` entry, then `~/.local/bin`,
`~/.npm-global/bin`, `/usr/local/bin` and `/usr/bin`, and skips any candidate
inside the project (including through symlinks).

`settings.json`:

```json
{ "allowBypassPermissions": false }
```

Session content stays in memory: a headless run writes no files of its own,
and Claude is started with `--no-session-persistence`.

### Environment

Claude Code gets a clean environment, for `licode -p` and for the checks
`licode doctor` runs: `HOME`, `USER`, `LOGNAME`, `SHELL`, `TERM`, `TZ`,
`LANG`, `LANGUAGE`, `LC_*`, the `XDG_*` folders, `DBUS_SESSION_BUS_ADDRESS`
and `PATH` without empty, relative or project entries. Nothing else from your
shell is passed on: no `ANTHROPIC_*`, `CLAUDE_*`, cloud-provider, proxy or
`NODE_*` variables, so a project's shell setup (direnv, for example) cannot
redirect or reconfigure Claude. Sign in with Claude Code itself (`claude auth
login`); `licode doctor` lists the names of variables it did not pass on. Both
commands refuse to read Licode's configuration or start Claude if `HOME`, a
forwarded XDG directory or Licode's own configuration folder is relative or
resolves inside the project, including through a symbolic link (also one
that points at a folder not created yet). A headless run exits with code `7`
in this case.

## Limitations in 0.1a

- Signing in through environment variables (`ANTHROPIC_API_KEY`, Bedrock,
  Vertex) and proxy variables are not supported yet: they are not passed on.

- Only Claude Code 2.1.346 is supported.
- `auto` and `bypass` modes are refused, and project trust is unavailable.
- Exit codes `3` (from a runtime result) and `8` (provider error) are not
  derived yet: there is no recorded evidence of how Claude reports them, so
  those cases exit `1`.
- Claude still creates an empty `~/.claude/projects/<folder>/memory/`
  directory for each project folder it runs in.

## License

GPL-3.0-or-later. See [LICENSE](LICENSE).
