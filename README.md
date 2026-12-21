# Licode

Licode is a coding-agent client for the Liquid Desktop Environment. Use it
from the Electron desktop app, an interactive terminal, or a headless
`licode -p` run. It supports Claude Code, Codex, Gemini and local models,
with permission controls, approval prompts, project diffs and secret redaction.
The desktop app saves sessions across restarts and can continue a copy of
an existing Claude Code or Codex session.

See the [roadmap](docs/PLAN.md) for planned work.

## Runtimes

| Runtime | Versions | Setup |
|---|---|---|
| Claude Code | 2.1.346, 2.1.353 | Install Claude Code and run `claude auth login`. |
| Codex | 0.177.4, 0.178.0 | Install Codex and run `codex login`. |
| Gemini | API | Set an API key in **Settings → Models** or via `GEMINI_API_KEY`. |
| Local models | Ollama or Open WebUI | Configure the server in **Settings → Models**. With direct Ollama, you can pull models from the app. |

Newer patches in the listed Claude Code and Codex minor versions run with
an unverified notice. Other versions are refused (exit `5`).

Licode uses your existing Claude Code sign-in. It never reads credentials:
`licode doctor` asks `claude auth status` and keeps only whether you are
signed in, the sign-in method and the provider.

For Codex, Licode uses **Codex's own existing login** (`codex login`); Licode
has no ChatGPT sign-in of its own yet. Licode asks `codex app-server` only
for the account type and whether a sign-in is needed, and never reads
`~/.codex/auth.json`. What that means
for `~/.codex` is under [Codex](#codex).

## Build

Needs a C++20 compiler, CMake 3.24+, Extra CMake Modules 6+, Ninja and
Qt 6.5+ Core and Network (Qt Test for the tests).
The desktop app also needs Node.js with npm and Arch's Electron
(`electron` or a versioned `electronNN` package).

```sh
sudo pacman -S nodejs npm electron whisper-cpp ffmpeg
```

The build runs `npm ci --ignore-scripts` once in `licode-desktop/` (it
downloads the TypeScript and esbuild build tools from the npm registry; no
Electron binary is downloaded), type-checks and bundles the app into
`build/licode-desktop/app`, and writes the launcher `build/bin/licode-desktop`.
Configure with `-DBUILD_DESKTOP=OFF` to build only the command-line parts.

```sh
cmake -B build -G Ninja -DCMAKE_INSTALL_PREFIX=/usr -DCMAKE_BUILD_TYPE=RelWithDebInfo
cmake --build build
ctest --test-dir build
sudo cmake --install build
```

The tests use fake Claude Code and Codex processes, protocol fixtures and
mock API endpoints. `test_desktop_e18` starts the Electron app headless
(`--ozone-platform=headless`) and checks its hardening and the session panel
against synthetic files in a throwaway home folder. Run
`env E18_SCREENSHOTS=DIR ctest --test-dir build -R test_desktop_e18` to also
save light and dark screenshots of the panel.

`sudo cmake --install build` installs `licode`, the `licode-desktop` launcher,
the app to `/usr/lib/licode-desktop` and the `.desktop` file. A
`-DBUILD_DESKTOP=OFF` build installs only `licode`.

On Arch Linux and CachyOS, the included `PKGBUILD` builds a Pacman package
from this checkout. `makepkg -si` installs Licode with its runtime dependencies,
including Whisper and FFmpeg for dictation.

Run `./install.sh --check` to check the optional local model prerequisites
(Ollama, Open Terminal and Open WebUI).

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
licode --runtime codex        # the terminal with Codex instead of Claude Code
licode -p "Explain src/main.cpp" --runtime gemini
licode -p "Explain src/main.cpp" --model ollama:qwen3:8b  # requires a downloaded model
licode import                 # your Claude Code and Codex sessions, newest first
licode import projects        # … the folders they ran in; also: skills
licode import show codex:ID   # one session's transcript, redacted
licode --resume claude:ID     # continue a session from your history (a copy)
licode --desktop              # the desktop app, opening the current folder
licode --desktop ~/src/project
licode-desktop [FOLDER…]      # the same, started directly
licode app-server             # JSON-RPC over stdio, for graphical clients
```

Licode resolves positional arguments in this order.

1. `doctor`, `import`, `app-server` and `session` as the first argument are
   subcommands, even if a folder of that name exists. Use `-C ./doctor` to
   open such a folder.
2. With `-C DIR`, every other word is the prompt.
3. An existing folder as the first word opens that folder; the remaining
   words are the prompt.
4. A first word that looks like a path (`/…`, `./…`, `../…`, `~/…`, `~`,
   `.`, `..`) but does not exist, or is not a folder, is an error (exit `2`)
   before anything starts, so a typo never becomes a prompt.
5. Anything else is the prompt.

### Desktop app

`licode-desktop` (or `licode --desktop`) opens the chat window with your KDE
colours and window decorations.

- **Sidebar**: New chat, Open project… and Search (`Ctrl+K`), then the
  sessions grouped by project folder (chats last, each named after its first
  prompt), and a Settings menu at the bottom (Settings, Usage limits,
  Developer mode). Saved sessions that are not open sit in their project's
  folder group, where you can reopen or delete them across restarts.
  **Show more** expands groups with more than eight sessions. Chats without a
  folder stay under **Chats**. **Recent folders** lists recently
  opened project folders (with remove), and **History** lists your own Claude
  Code and Codex sessions: open one to read its redacted transcript, and
  **Continue** to resume a copy of it in the same runtime (the folder dialog
  opens at its folder for you to confirm). Drag its edge to resize it (220 to 480 px); `Ctrl+B` hides
  it.
- **Conversation**: a centred column. Your messages are bubbles on the right;
  each answer shows the model's icon and name, its text and tool calls (one
  line each, opening to the input and result), and Copy with the time and
  tokens. Code blocks show their language and a Copy button. An empty chat
  shows a greeting with the composer in the middle.
- **Edit a sent message** with the pencil beside Copy, or press `Esc` twice
  in an empty composer to edit the last prompt. `Enter` sends, `Shift+Enter`
  adds a line, and `Esc` cancels. Sending replaces that turn and all later
  turns in the conversation. Files changed after this message are not reverted.
  Edit is available between turns, after the last compaction, in saved Claude
  and Codex sessions and for live Gemini and Local prompts. Attachments are
  retained only while this window still has them.
- **Composer** lets you queue prompts during a turn. **Send now** interrupts
  the turn to send a queued prompt, and `Esc` interrupts the current turn.
  Approval cards appear above the composer. Click the microphone to dictate.
  While the mic is live, the toolbar shows a scrolling audio waveform (or a simple level meter
  when `prefers-reduced-motion` is set), a **Stop** button to finish and
  transcribe into the editable prompt, and **Send** to stop, transcribe and
  send directly. Audio stays on this machine: on first use, Licode
  automatically downloads the multilingual Whisper base model (148 MB),
  checks its checksum and caches it in `$XDG_DATA_HOME/licode/` (defaults to
  `~/.local/share/licode/`), and subsequent dictation works offline. The
  microphone stream is released as soon as dictation stops, errors, or the
  window closes. The Pacman package installs `ffmpeg` and `whisper-cli`
  (whisper.cpp). For source builds these must be on PATH. Set
  `LICODE_WHISPER_MODEL` to use an existing local model instead.
- **Title bar**: the traffic lights, the sidebar button and the session name, with session actions, New chat and the **Session panel**
  (`Ctrl+Shift+B`), described below. It starts hidden. The composer has a
  searchable model picker and a reasoning effort selector. Older Gemini
  models are grouped under **Legacy models**. Switching runtimes from an
  existing conversation starts a new chat.
  Where supported, **Compact context** runs the runtime's compaction between turns.

Ask the assistant to show a chart, screenshot, or other image inline. It can
publish PNG, JPEG, WebP, GIF, or SVG files up to 10 MiB. Click the preview to
enlarge or save it. Saved chats keep their own copies of published images.

For AI-generated images, **Settings → Models → Image generation** defaults to
GPT Image. It uses `OPENAI_API_KEY` if set, or a temporary Codex session with
native image generation. Choose Gemini (Nano Banana) to use the Gemini API key.
The optional fallback tries the other provider if the preferred one is missing
its local setup. For exact diagrams and charts, the assistant can publish
an image it creates locally.

The lower-left usage indicator shows short-window usage (such as the 5-hour
limit) on the outer ring and weekly usage, when available, on the inner ring
in the secondary accent colour.
Each ring turns yellow at 75% and red at 90%. Hover for a summary or click
for reset times, credits when available and a link to **Settings → Usage**
for Claude Code, Codex and Gemini.

After a reply, the empty composer can show a suggested follow-up. Press **Tab**
or **Right Arrow** to insert and edit it, then **Enter** to send.

The **Session panel** shows what the session works with:

- **Environment**: the runtime and its version, the model and effort (and
  the environment profile, once there are profiles), the folder (with `~`),
  the trust mode, and the Git branch, which follows a checkout made
  elsewhere. A folder outside Git shows no branch.
- **Instructions**: every instruction file that applies, with its status.
  Yours (`~/.claude/CLAUDE.md`, `~/.claude/rules/`, and Codex's
  `~/.codex/AGENTS.md`, inactive for Claude) are *Unverified*: Claude Code
  reads them, but Licode has not yet checked that they reach the model under
  its restricted launch. The project's (`CLAUDE.md`, `CLAUDE.local.md`,
  `AGENTS.md`, `.claude/rules/`, also from parent folders) are *Inactive*
  until Trust project is chosen. Trusted instruction files are loaded at launch; the
  panel marks current contents as unverified. Click one to read or edit it; **Add** creates
  `~/.claude/CLAUDE.md` when you have none.
- **Memory**: Claude Code's memory for this folder
  (`~/.claude/projects/<folder>/memory/*.md`, `MEMORY.md` first). Click an
  entry to read, edit or delete it.
- **Connectors**: the MCP servers in `~/.claude.json` and the project's
  `.mcp.json`, by name and transport only. All are inactive, with the
  reason: Licode starts Claude Code with `--strict-mcp-config`, and project
  servers also wait for trust. There is nothing to switch on here.
- **Outputs**: the files this session created or changed (the Session
  diff), five at first and **Show more** for the rest; each opens its diff.

Edits are saved only when you ask: **Review changes…** shows the diff, and
**Save** writes it. A memory entry is deleted only after you confirm. A file
that changed on disk since you opened it is not overwritten. A file in which
Licode hid something that looks like a secret is shown read-only, so a save
can never write over the secret. Editing a project file does not activate
it. Licode writes only the instruction and memory files listed in the panel:
never your credentials, settings or other files in `~/.claude` or
`~/.codex`. All file access happens in `licode app-server`, not in the
window.

The welcome screen offers model selection and a time-of-day greeting. Set
your name under **Settings → General → Profile**. Sending from the welcome
composer starts a private chat. **Open project…** opens a folder. **New chat**
starts a chat in an empty temporary folder that is removed when the chat
closes. Folders given on the command line open as projects. A second
`licode-desktop FOLDER` hands the folder to the existing window.

The app runs the same checks as `licode -p` and the terminal (they come from
`licode app-server`, below), and a refused launch shows its exit code. When a
folder has project configuration, the app can list it and offer
**Open restricted** or **Trust project**. A trusted launch adds a snapshot of
the project's instruction files to the runtime prompt. Project settings,
hooks, MCP servers, skills and rules stay inactive. The app can remember
trust for a folder. The terminal and headless modes use restricted launches.
Approval cards answer with the mouse or `y`, `n` and `a`. **Developer mode**
(in the sidebar's Settings menu, or Settings → General) adds an Events view
with the redacted event stream, including raw runtime lines.

**Side questions:** type `/btw <question>` in the composer, during a turn or
between turns, to ask about the work without interrupting it. The answer
appears in a small chat beside the conversation (with its own microphone
button), and follow-up side questions get the earlier ones as context. Answers
use the conversation so far and run no tools. They are not added to the
conversation and are not saved. `/btw` alone, or **Side questions** in the
session menu, opens the pane; Esc closes it. Claude Code answers with its own
`/btw` (`side_question`, verified with Claude Code 2.1.353). Gemini and local models
answer in a separate request with a text copy of the conversation. Codex does not
support side questions yet.

The window draws its own title bar the way KDE's Aurorae decoration draws
other windows' title bars: the theme's height, background, title colours and
button images and places, KDE's title font, and the button order and Button
size from System Settings (Window Decorations), in the theme's light or dark
variant to match the app. Only close, minimize and maximize are shown. With Breeze or another decoration that is not an Aurorae
theme, LDE's LiquidGlass buttons are used if installed, otherwise plain
coloured buttons.

Surfaces and text come from your KDE colour scheme, with Licode's forest palette
for accents. For each of light and dark, Licode reads the
scheme of the default look-and-feel package for that mode (System Settings,
Colors & Themes, light and dark), else the active scheme and its light or
dark sibling (`FooLight` and `FooDark`), else built-in colours. By default the
app follows the system's light or dark mode; **Settings → Appearance** sets
System, Light or Dark. Text uses SF Pro and code SF Mono when installed, then
KDE's own fonts, then the system's, then other clean fonts (Inter, Noto Sans,
Cantarell; JetBrains Mono, Fira Code, Hack, Noto Sans Mono).

The window is an Electron app hardened as described in
[`docs/design.md`](docs/design.md#desktop-app-electron): a sandboxed renderer
without Node, a fixed list of requests to the app-server, no network access,
no navigation and a strict content security policy. Links in replies open in
your browser.

### Gemini and local models

Select `--runtime gemini` or `--runtime local` in the terminal or with `-p`.
The `gemini:<model>` and `ollama:<model>` prefixes also select the runtime.
Use **Settings → Models** to check the provider. Direct Ollama defaults to
`http://127.0.0.1:11434` and can run downloaded models offline. Open WebUI is
an alternative backend at `http://127.0.0.1:8080` by default.

Gemini and local models with tool calling can use Open Terminal for shell
and file operations. Desktop model settings let you configure an Open
Terminal executable or server. Licode has a built-in tool runner for use
when Open Terminal is unavailable.

**Settings → Skills & Commands** manages Licode skills and custom slash
commands. Enable a skill to include its instructions in new prompts, or
save a prompt template as a slash command. You can preview and selectively
import skills and prompts from an Open WebUI server or a JSON export.

### App server

`licode app-server` speaks newline-delimited JSON-RPC 2.0 on stdin and stdout
for graphical clients; `licode-desktop` starts one per window. It carries
the stream-json events with a session ID on each and covers sessions, turns,
approvals, interrupt, model, mode and effort changes, both diffs, trust,
settings, and the session panel's context and file edits. It exits when its input closes or its parent dies, and stops every
runtime it started. The protocol is in
[`docs/app-server.md`](docs/app-server.md).

### Agent session commands

During an active desktop turn, agents can use `licode session` to list
sessions, launch workers, check their status and exchange messages. The
command returns JSON and accepts a single JSON object. The three
parameterless shortcuts are `list`, `models` and `receive`.

```sh
licode session list
licode session '{"action":"models","runtime":"codex"}'
licode session '{"action":"start","prompt":"Review the current changes"}'
licode session '{"action":"status","session_id":"s2"}'
licode session '{"action":"send","session_id":"s2","text":"Check the edge cases"}'
licode session receive
```

Workers launch under the calling session by default and have their own
conversation and diff. Messages to busy sessions queue. Use `receive`
during a turn to read the next message. Use `list_saved` with an absolute
directory to find saved records. `rename` sets a session's title, or
generates one from its first prompt when `title` is left out. `close` keeps saved history. `delete`
removes the saved history and its runtime transcript when present. Both
require desktop confirmation.

Local-model workers get a lean system prompt to save context: their
configured system prompt and project instructions, but no session commands,
skills or image tools.

`start` takes an optional `verify` shell command. Licode runs it in the
worker's folder after each worker turn. On failure it sends the output back
to the worker, at most twice, then reports `error_kind: verify_failed`.
`status` shows `state: verifying` while it runs and a `verify` object with
the outcome:

```sh
licode session '{"action":"start","runtime":"local","model":"gemma4:12b","prompt":"TASK BRIEF ...","verify":"cmake --build build --target test_x && build/bin/test_x"}'
```
See [agent-launched sessions](docs/app-server.md#agent-launched-sessions).

### Interactive terminal

Bare `licode` needs a terminal on stdin and stdout (otherwise exit `2`). It
runs the same checks as `licode -p` before it starts the runtime, with the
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
- A plan (Plan mode, Claude and Codex): `y` approve and continue in the mode
  you were in before `/plan`; `a`, `e`, `m` approve and continue in Auto,
  Accept edits or Manual; `n` keep planning; `r` type what to change and send
  it back (the runtime revises the plan). The desktop app shows the plan with
  the same buttons and a feedback box.
- Rule suggestions that would change Claude's settings files are shown as
  not offered: Licode doesn't change Claude's settings.

**Slash commands:**

| Command | |
|---|---|
| `/model [NAME]` | List models advertised by the active runtime or switch between turns. |
| `/effort [LEVEL\|default]` | Show or change reasoning effort (`low`, `medium`, `high`, `xhigh`, `max`, or `default`) between turns, checked against the active model's supported levels |
| `/permissions [MODE]` | Show the modes and why any are unavailable, or switch between turns |
| `/plan` | Switch to Plan mode |
| `/diff [N\|PATH\|all]` | The Session diff: what changed since Licode started |
| `/diff tree [N\|PATH\|all]` | The Working tree diff: staged, unstaged and untracked changes against Git |
| `/usage` | Fetch live account usage limits, how much quota is left, and reset times from the current runtime |
| `/compact` | Compact the model context between turns, keeping the transcript and Session diff. |
| `/clear` | Start a new conversation. The Session diff keeps its starting point. |
| `/help`, `/exit`, `/quit` | |

Start a message with `//` to send a literal `/`. Leading slash commands are color-coded as you type (recognized commands in magenta, unknown commands in red).

### Diffs

The **Session diff** compares the project with a snapshot Licode takes before
the runtime starts, so it shows changes since that baseline. The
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

### Codex

`licode --runtime codex`, a `codex:` model (`--model codex:<id>`, or a Codex
model in the desktop's picker) or `--resume codex:ID` runs Codex through
`codex app-server` instead of Claude Code, with the same events, approvals,
interrupt, model and effort changes and diffs. Licode starts every Codex
thread read-only and ephemeral, sets its sandbox and approvals per turn,
and keeps `ACCESS_TOKEN` out of the commands Codex runs.

- **Modes:** Manual, Accept edits, Auto, Plan and Bypass are available.
  Codex's Accept edits permits sandboxed shell commands as well as file edits.
  Auto uses Codex's automatic reviewer. Plan uses Codex's native planning mode
  with read-only access. Bypass requires the settings opt-in. The new Codex
  mappings have been exercised with a local mock model. Live automatic-review
  decisions and Claude’s new modes still need verification.
- **Project configuration:** Licode overrides Codex's own folder trust for
  its threads. In a trusted desktop session, Licode supplies a snapshot of
  discovered instruction files. Project settings, hooks, rules and MCP
  servers stay inactive. Codex loads repository skills
  (`.codex/skills`, `.agents/skills`) with no way to turn them off, so Licode
  refuses to start Codex in such a project (exit `7`).
- **Your `~/.codex`:** Codex runs with your own Codex home, so your login and
  `config.toml` (models, your own MCP servers) apply. Licode never writes
  there itself, but the Codex process it starts does write its own logs and
  state databases there (also for `licode doctor`'s check). Temporary threads are
  ephemeral (no session or history file is written, and resuming an imported
  session forks a copy); saved sessions persist a rollout under
  `~/.codex/sessions/` so they can be resumed, which deleting the saved session
  removes.
- **Usage** counts against your own ChatGPT plan; Codex reports tokens, not
  cost.

### Your Claude Code and Codex history

`licode import` lists, read only, what your installed runtimes already have:
`sessions` (default; Claude Code's `~/.claude/projects/` and Codex's
`~/.codex/sessions/`), `projects` (the folders those sessions ran in) and
`skills` (`~/.claude/skills`, `~/.codex/skills`, `~/.agents/skills`).
`--runtime claude|codex` filters, `--json` prints JSON, and `licode import show
RUNTIME:ID` shows one transcript. `licode --resume RUNTIME:ID` (also with
`-p`) continues a copy of a session in its own runtime, in the current
folder or `-C DIR`, under the usual trust rules: the project's own
configuration stays inactive.

Licode treats these files as untrusted: it never changes `~/.claude` or
`~/.codex`, does not follow symbolic links, never reads reasoning, credential
or account lines, and redacts everything before showing it. Your user skills
stay with their runtime: Claude Code loads `~/.claude/skills` itself, and
Licode also offers them to Codex as an extra skill folder.

### Permission modes

| Mode | Interactive | Headless (`-p`) |
|---|---|---|
| `manual` (default) | Licode asks you before anything that needs approval. | Read-only tools run; anything that needs approval is denied. |
| `accept-edits` | Project edits run. Codex also runs sandboxed commands. Other approvals ask. | The same sandbox applies and outstanding approvals are denied. |
| `plan` | Claude Code and Codex produce a plan for review. Choose a mode to start implementing, or send feedback to revise the plan. | Plans without changing files. A delivered plan counts as success (`plan_delivered: true`). |
| `auto` | Claude Code and Codex use their runtime's automatic reviewer. Licode automatically allows tool requests for Gemini and local models. | The same policy applies, with remaining host approval requests denied. |
| `bypass` | Full access; requires `allowBypassPermissions` (exit `3` without it). | Same as interactive. |

Interactive mode changes (`/permissions`, `/plan`, an approval's `a`) take
effect between turns.

Headless runs have nobody to ask, so Licode denies every approval request at
once and keeps the mode you chose. Claude usually recovers from a denial; the
run then still exits `0`, and the denials are listed on stderr and in the
`denials` field of the JSON output. If Claude ever reports a different mode
from the one you asked for, Licode stops the run (exit `6`).

### Project configuration

Licode launches Claude with `--setting-sources user` and
`--strict-mcp-config` to keep project configuration and your Claude Code MCP
servers inactive. Licode lists project configuration in `licode doctor`,
on stderr in headless text mode, and under `project_configuration` in
headless JSON. The desktop's **Trust project** option supplies project
instructions separately under the same restricted launch flags.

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
| `7` | Unsafe environment (`HOME` or an XDG folder relative or inside the project), or a Codex project with repository skills |
| `8` | Provider error (Codex: server, rate, usage or spend limit errors) |
| `130` | Interrupted (Ctrl+C or SIGTERM; a second signal stops the runtime at once) |

Bare `licode` exits `0` when you leave (`/exit`, Ctrl+D, Ctrl+C twice, or
`q` at the project notice), `2` without a terminal or for bad arguments,
`128 + signal` after SIGTERM or SIGHUP, and with the codes above when a check
fails or Claude Code cannot start. If Claude Code stops later, or reports a
mode Licode did not choose (it is then stopped), Licode says so and stays
open: `/clear` starts a new conversation.

`licode doctor` checks Claude Code and Codex, Gemini configuration and
local model availability. It exits `0` when at least one runtime is usable,
any installed Claude Code and Codex binaries pass their checks, and Licode
has no critical configuration error. It returns `1` for a failed check and
`2` for invalid arguments.

## Configuration

Licode stores user configuration under `$XDG_CONFIG_HOME/licode/`
(default `~/.config/licode/`). You can change settings in the desktop app
or edit the JSON files directly. The directory and files must belong to
you and disallow writes by group and others. Licode rejects symlinks for
the configuration directory and its files.

`providers.json` stores Claude Code and Codex executable overrides and
Gemini, local backend and Open Terminal settings. For example, to override
the executable paths and set a local backend:

```json
{
  "claude": { "path": "/usr/bin/claude" },
  "codex": { "path": "/usr/bin/codex" },
  "local": { "backend": "ollama", "ollamaUrl": "http://127.0.0.1:11434" }
}
```

The path must be absolute, executable and outside the project. Without it,
Licode searches each absolute `PATH` entry, then `~/.local/bin`,
`~/.npm-global/bin`, `/usr/local/bin` and `/usr/bin`, and skips any candidate
inside the project (including through symlinks).

Local models (Ollama or Open WebUI) can get advanced params, like Open WebUI's,
in Settings → Models (**Advanced params for all local models**, and **Params**
on each installed model), or in `providers.json` under `local.modelParams`.
`"*"` applies to every local model; a model's own values win:

```json
{ "local": { "backend": "open-webui",
             "modelParams": { "*": { "temperature": 0.65, "min_p": 0.05 },
                              "gemma4:12b": { "num_ctx": 32768, "think": false } } } }
```

Keys: `think`, `reasoning_effort` (`low`/`medium`/`high`), `temperature`,
`top_p`, `top_k`, `min_p`, `repeat_penalty`, `num_ctx`, `max_tokens`, `seed`,
`stop`. Unset keys are not sent, so Open WebUI's own model settings still apply.
With the Ollama backend (OpenAI-compatible `/v1`), `top_k`, `min_p`,
`repeat_penalty` and `num_ctx` are ignored by Ollama; set them in Open WebUI or a
Modelfile instead. Changes apply to new sessions. A local model that repeats
the same tool call gets a warning, and on the third identical call in a row
the turn stops with `repeated_tool_call`.

Local models also get smaller tool results: each result is capped at about a
sixteenth of `num_ctx` (8000 characters when unset), keeping its start and end;
`read_file` without a range returns at most 300 lines; and `write_file` refuses
to replace an existing file of more than 80 lines (use `edit_file`). When a
step has used 80% of `num_ctx`, the turn stops with `context_full` instead of
letting the backend silently drop the start of the conversation.

`settings.json` (every key optional):

```json
{
  "allowBypassPermissions": false,
  "diffMaxFileBytes": 1048576,
  "diffMaxTotalBytes": 67108864,
  "desktopAppearance": "system",
  "shareSystemPrompt": true,
  "sharedSystemPrompt": "",
  "claudeSystemPrompt": "",
  "codexSystemPrompt": "",
  "sessionNaming": true,
  "sessionNamingPrompt": ""
}
```

`desktopAppearance` is the desktop app's light or dark mode: `system`
(follow the desktop, the default), `light` or `dark`.

Settings → System prompts lets you share custom instructions across all models
(`shareSystemPrompt: true`, the default) or use a separate prompt for Claude Code
and Codex (`false`). The selected prompt supplements the runtime's built-in
instructions when a session starts. Each prompt can be left empty or contain up
to 32,768 characters.

Saved sessions are named after their first turn (`sessionNaming: true`, the
default): one short request to the session's own provider (Claude Code with
Haiku, Codex at low effort, Gemini's default model, or the session's local
model) turns the first prompt and reply into a name of at most 60 characters.
Claude Code and Codex run in an empty temporary folder without session
persistence. Until the name arrives, or when naming is off or fails, the title
is the first line of the first prompt. `sessionNamingPrompt` (Settings → System
prompts → Naming rules, up to 4,096 characters) adds your own rules, e.g.
"Start with the repository name".

`diffMaxFileBytes` and `diffMaxTotalBytes` are the Session diff snapshot's
limits per file and in total, in bytes (positive whole numbers).

Unsaved and scratch session histories stay in memory. Claude uses
`--no-session-persistence` and Codex uses ephemeral threads for those sessions.
Saved sessions and recent folders are stored under
`$XDG_DATA_HOME/licode/` (default `~/.local/share/licode/`, `0700` folders and
`0600` files): `sessions/<id>.json` for session metadata,
`sessions/<id>.events.json` for the redacted event log, and
`recent-folders.json` for recent folders. Claude Code and Codex saved sessions
also keep the runtime transcript under `~/.claude/projects/` or
`~/.codex/sessions/` so they can be resumed in place. Deleting a saved session
removes Licode's files and the runtime transcript when present.

### Environment

Claude Code gets a clean environment, for `licode`, `licode -p` and for the checks
`licode doctor` runs: `HOME`, `USER`, `LOGNAME`, `SHELL`, `TERM`, `TZ`,
`LANG`, `LANGUAGE`, `LC_*`, the `XDG_*` folders, `DBUS_SESSION_BUS_ADDRESS`
and `PATH` without empty, relative or project entries. Nothing else from your
shell is passed on: no `ANTHROPIC_*`, `CLAUDE_*`, cloud-provider, proxy or
`NODE_*` variables, and no `CODEX_*`, `OPENAI_*`, `ACCESS_TOKEN` or
`RUST_LOG` for Codex, so a project's shell setup (direnv, for example) cannot
redirect or reconfigure Claude. Sign in with Claude Code itself (`claude auth
login`); `licode doctor` lists the names of variables it did not pass on. All three
refuse to read Licode's configuration or start Claude if `HOME`, a
forwarded XDG directory or Licode's own configuration folder is relative or
resolves inside the project, including through a symbolic link (also one
that points at a folder not created yet). `licode` and `licode -p` exit with
code `7` in this case.

## Limitations

- Claude Code can write plan text under `~/.claude/plans/` without an
  approval prompt and can create an empty project memory directory.
- Automatic compaction at the full context limit is covered by fixtures.
  Live checks at that limit are pending.
- Terminal prompt history lasts for the current session. Closing the desktop
  stops active runtimes and keeps saved sessions available to reopen.

## License

GPL-3.0-or-later. See [LICENSE](LICENSE).

The desktop app's model icons come from [Lobe Icons](https://github.com/lobehub/lobe-icons)
(`@lobehub/icons-static-svg`, MIT, © LobeHub); the notice ships as
`lobe-icons.LICENSE` next to the app
([`licode-desktop/third-party/lobe-icons.LICENSE`](licode-desktop/third-party/lobe-icons.LICENSE)).
The logos are their owners' trademarks and only identify the models.
