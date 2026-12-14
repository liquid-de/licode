# Licode

Licode is a coding-agent client for the Liquid Desktop Environment. It runs
agent runtimes such as Claude Code under supervision Licode controls: Licode
sets the permission mode, answers approvals, keeps project configuration
inactive unless you trust the project, and redacts secrets from what it shows.

**Status: milestone 0.1b.** This release has the shared core, the Claude Code
adapter, the interactive terminal (bare `licode`), `licode -p` (headless
runs) and `licode doctor`. The desktop app (0.1c) and the Codex adapter (0.2)
come later. See [`docs/PLAN.md`](docs/PLAN.md).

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
licode                        # interactive terminal in the current folder
licode ~/src/project          # … in another folder
licode "Fix the failing test" # … starting with a prompt
licode ~/src/project "Fix the failing test" --model haiku
licode --effort high          # start with a reasoning effort level
licode -C ./doctor            # a folder whose name is also a subcommand
licode doctor                 # what Licode found, and whether it can run
licode doctor --json
licode -p "Explain src/main.cpp"
licode -p "Plan a fix for the failing test" --permission-mode plan
licode -p "Rename foo to bar" --permission-mode accept-edits --output-format json
licode -C ~/src/project -p "…" --model haiku --output-format stream-json
```

How `licode` reads its arguments, in order:

1. `doctor` as the first argument is the subcommand, even if a folder of
   that name exists. Use `-C ./doctor` to open such a folder.
2. With `-C DIR`, every other word is the prompt.
3. An existing folder as the first word opens that folder; the remaining
   words are the prompt.
4. A first word that looks like a path (`/…`, `./…`, `../…`, `~/…`, `~`,
   `.`, `..`) but does not exist, or is not a folder, is an error (exit `2`)
   before anything starts, so a typo never becomes a prompt.
5. Anything else is the prompt.

### Interactive terminal

Bare `licode` needs a terminal on stdin and stdout (otherwise exit `2`). It
runs the same checks as `licode -p` before it starts Claude Code, with the
same exit codes. When the project has Claude configuration (`CLAUDE.md`,
`.claude/`, `.mcp.json`, …), Licode lists it first: Enter or `o` opens the
project restricted, `q` or Esc leaves. Trusting a project is not available
yet.

Finished output scrolls into your terminal's own scrollback; the prompt, any
open approval and a status line (folder, runtime, model, mode, state) stay
at the bottom. Text streams a line at a time, after redaction. The terminal
is restored on exit and on every signal Licode handles.

| Key | Action |
|---|---|
| Enter | Send. Messages sent during a turn wait until it ends. |
| Alt+Enter, Ctrl+J, or `\` at the end of a line | New line |
| Up / Down | Move between lines, then through history (this session only) |
| Ctrl+A / Ctrl+E, Home / End, Ctrl+←/→, Alt+B/F | Move |
| Ctrl+U / Ctrl+K / Ctrl+W | Delete to start / end of line, previous word |
| Tab | Complete a slash command or argument (Up/Down selects, Shift+Tab moves up, Esc closes suggestions) |
| Ctrl+C | Interrupt the turn (twice: stop Claude Code). When idle: clear the prompt; twice within 2 s: leave |
| Ctrl+D | Leave, on an empty prompt |
| Ctrl+L | Clear the screen |
| Ctrl+Z | Suspend |

Pasting uses bracketed paste: a pasted newline never sends.

**Approvals** show Claude Code's real request: the command, the edit or the
file to write, the reason Claude gives, and what it offers. One key answers
at once, and whatever you were typing stays in the prompt:

- `y` allow, `n` deny.
- `a` allow, then switch to Claude's suggested mode (such as Accept edits)
  when the turn ends, when Claude offers that.
- A plan (Plan mode): `y` approve and continue in Manual, `a` approve and
  continue in Accept edits, `n` keep planning.
- Rule suggestions that would change Claude's settings files are shown as
  not offered: Licode doesn't change Claude's settings.

**Slash commands:**

| Command | |
|---|---|
| `/model [NAME]` | List the models Claude Code offers, or switch between turns. Only names from that list are accepted. |
| `/effort [LEVEL\|default]` | Show or change reasoning effort (`low`, `medium`, `high`, `xhigh`, `max`, or `default`) between turns, checked against the active model's supported levels |
| `/permissions [MODE]` | Show the modes and why any are unavailable, or switch between turns |
| `/plan` | Switch to Plan mode |
| `/diff [N\|PATH\|all]` | The Session diff: what changed since Licode started |
| `/diff tree [N\|PATH\|all]` | The Working tree diff: staged, unstaged and untracked changes against Git |
| `/usage` | Fetch live account usage limits, how much quota is left, and reset times from Claude Code |
| `/clear` | Start a new conversation. The Session diff keeps its starting point. |
| `/help`, `/exit`, `/quit` | |

Start a message with `//` to send a literal `/`. Leading slash commands are color-coded as you type (recognized commands in magenta, unknown commands in red).

### Diffs

The **Session diff** compares the project with a snapshot Licode takes before
Claude starts, so work you had already done never shows up as Claude's. The
**Working tree** diff is Git's view: staged, unstaged and untracked changes,
with conflicted paths marked. Both list files with `A`/`M`/`D`/`T`/`U`
markers and line counts; `/diff N` shows one file's hunks.

Neither view changes files, the index or Git's state: Licode runs only
`git ls-files`, `ls-tree`, `cat-file` and `rev-parse`, with optional locks,
fsmonitor, the untracked cache and hooks off. It hashes and compares files
itself, so a project's clean filters, textconv and external diff tools never
run. Files Git ignores, and build folders such as `build/` and
`node_modules/`, are left out; outside Git the top-level `.gitignore` is
applied. Binary files are listed without a text diff. The snapshot keeps at
most 1 MiB per file and 64 MiB in total (see `settings.json` below); past
those limits files are listed by size and hash only. Secrets are redacted in
both versions before they are compared.

### Permission modes

| Mode | Interactive | Headless (`-p`) |
|---|---|---|
| `manual` (default) | Licode asks you before anything that needs approval. | Read-only tools run; anything that needs approval is denied. |
| `accept-edits` | File edits in the project run; Licode asks about the rest. | File edits in the project run; other approvals are denied. |
| `plan` | Claude plans; you approve the plan. | Claude plans without changing files. A delivered plan counts as success (`plan_delivered: true`). |
| `auto` | Unavailable (exit `6`): what happens when its reviewer blocks an action is not verified yet. | Refused (exit `6`): its headless guarantees are not verified yet. |
| `bypass` | Unavailable: exit `3` unless `allowBypassPermissions` is set; with it, exit `6` until verified. | Same as interactive. |

Interactive mode changes (`/permissions`, `/plan`, an approval's `a`) take
effect between turns.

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

Bare `licode` exits `0` when you leave (`/exit`, Ctrl+D, Ctrl+C twice, or
`q` at the project notice), `2` without a terminal or for bad arguments,
`128 + signal` after SIGTERM or SIGHUP, and with the codes above when a check
fails or Claude Code cannot start. If Claude Code stops later, or reports a
mode Licode did not choose (it is then stopped), Licode says so and stays
open: `/clear` starts a new conversation.

`licode doctor` exits `0` when at least one runtime is usable, `1` when none
is or the configuration has a critical error, and `2` for invalid arguments.

## Configuration

Licode keeps its own files in `~/.config/licode/` (`$XDG_CONFIG_HOME`). It
never creates them on its own; write them by hand if you need them.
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

`settings.json` (every key optional):

```json
{
  "allowBypassPermissions": false,
  "diffMaxFileBytes": 1048576,
  "diffMaxTotalBytes": 67108864
}
```

`diffMaxFileBytes` and `diffMaxTotalBytes` are the Session diff snapshot's
limits per file and in total, in bytes (positive whole numbers).

Session content stays in memory: Licode writes no files of its own (no
history, no snapshot on disk), and Claude is started with
`--no-session-persistence`.

### Environment

Claude Code gets a clean environment, for `licode`, `licode -p` and for the checks
`licode doctor` runs: `HOME`, `USER`, `LOGNAME`, `SHELL`, `TERM`, `TZ`,
`LANG`, `LANGUAGE`, `LC_*`, the `XDG_*` folders, `DBUS_SESSION_BUS_ADDRESS`
and `PATH` without empty, relative or project entries. Nothing else from your
shell is passed on: no `ANTHROPIC_*`, `CLAUDE_*`, cloud-provider, proxy or
`NODE_*` variables, so a project's shell setup (direnv, for example) cannot
redirect or reconfigure Claude. Sign in with Claude Code itself (`claude auth
login`); `licode doctor` lists the names of variables it did not pass on. All three
refuse to read Licode's configuration or start Claude if `HOME`, a
forwarded XDG directory or Licode's own configuration folder is relative or
resolves inside the project, including through a symbolic link (also one
that points at a folder not created yet). `licode` and `licode -p` exit with
code `7` in this case.

## Limitations in 0.1b

- Signing in through environment variables (`ANTHROPIC_API_KEY`, Bedrock,
  Vertex) and proxy variables are not supported yet: they are not passed on.

- Only Claude Code 2.1.346 is supported.
- `auto` and `bypass` modes are refused, and project trust is unavailable.
- Exit codes `3` (from a runtime result) and `8` (provider error) are not
  derived yet: there is no recorded evidence of how Claude reports them, so
  those cases exit `1`.
- Claude still creates an empty `~/.claude/projects/<folder>/memory/`
  directory for each project folder it runs in.
- In Plan mode Claude Code writes its plan to `~/.claude/plans/` on its own,
  without an approval request (seen live with 2.1.346). Licode cannot stop
  this yet, so plan text is stored on disk by Claude Code.
- Interactive mode changes happen between turns only. Changing mode in the
  middle of a turn, and Claude's `AskUserQuestion` tool (Licode can only
  decline it), are not verified yet.
- Interactive history lasts for the session only; nothing is saved.

## License

GPL-3.0-or-later. See [LICENSE](LICENSE).
