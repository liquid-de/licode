"""Shared helpers for Licode Phase 0 spikes.

Disposable prototype code. It runs runtime binaries with a clean environment,
records stdin/stdout/stderr and the exit status separately, bounds every wait
and sanitizes captures before anything is copied into the repository.

Raw traces and fixture projects live under $LICODE_SPIKE_DIR (default
${XDG_CACHE_HOME:-~/.cache}/licode-phase0), never inside the repository.
Claude Code 2.1.346 refuses to load CLAUDE.md from folders laid out like an
agent session scratchpad (claude/<project>/<session>/scratchpad or
claude/s/<id>), so keep the spike directory out of such paths.
"""

from __future__ import annotations

import json
import os
import re
import selectors
import shutil
import signal
import subprocess
import time
from dataclasses import dataclass, field
from pathlib import Path

REPO_ROOT = Path(__file__).resolve().parents[2]
SPIKE_DIR = Path(os.environ.get("LICODE_SPIKE_DIR")
                 or Path(os.environ.get("XDG_CACHE_HOME") or Path.home() / ".cache")
                 / "licode-phase0")
TRACE_DIR = SPIKE_DIR / "traces"
HOME = Path.home()

# Variables a runtime may legitimately need. Everything else, in particular any
# CLAUDE*/ANTHROPIC*/CODEX*/OPENAI* variable inherited from a host session, is
# dropped so the spike observes the runtime's own defaults.
ENV_ALLOW = ("HOME", "USER", "LOGNAME", "LANG", "LANGUAGE", "TERM", "SHELL",
             "XDG_RUNTIME_DIR", "XDG_CONFIG_HOME", "XDG_DATA_HOME",
             "XDG_CACHE_HOME", "XDG_STATE_HOME", "DBUS_SESSION_BUS_ADDRESS",
             "TZ")
SAFE_PATH = [str(HOME / ".local/bin"), "/usr/local/bin", "/usr/bin", "/bin"]


def clean_env(extra: dict[str, str] | None = None) -> dict[str, str]:
    env = {k: v for k, v in os.environ.items()
           if k in ENV_ALLOW or k.startswith("LC_")}
    env["PATH"] = ":".join(SAFE_PATH)
    env.setdefault("TERM", "dumb")
    if extra:
        env.update(extra)
    return env


def resolve(name: str) -> str:
    """Resolve an executable from the filtered PATH, outside any project."""
    path = shutil.which(name, path=":".join(SAFE_PATH))
    if not path:
        raise SystemExit(f"{name} not found on {SAFE_PATH}")
    return path


def version(name: str) -> str:
    out = subprocess.run([resolve(name), "--version"], env=clean_env(),
                         cwd=SPIKE_DIR if SPIKE_DIR.exists() else "/",
                         capture_output=True, text=True, timeout=30)
    return out.stdout.strip().split()[-1] if "codex" in name else out.stdout.split()[0]


@dataclass
class Run:
    name: str
    argv: list[str]
    cwd: str
    events: list[dict] = field(default_factory=list)
    exit_code: int | None = None
    timed_out: bool = False
    started: float = 0.0

    def lines(self, stream: str = "stdout") -> list[str]:
        data = "".join(e["data"] for e in self.events if e["stream"] == stream)
        return data.splitlines()

    def json_lines(self, stream: str = "stdout") -> list[dict]:
        out = []
        for line in self.lines(stream):
            try:
                out.append(json.loads(line))
            except json.JSONDecodeError:
                pass
        return out

    def save(self) -> Path:
        TRACE_DIR.mkdir(parents=True, exist_ok=True)
        path = TRACE_DIR / f"{self.name}.jsonl"
        with path.open("w") as fh:
            fh.write(json.dumps({"argv": self.argv, "cwd": self.cwd}) + "\n")
            for e in self.events:
                fh.write(json.dumps(e) + "\n")
            fh.write(json.dumps({"exit": self.exit_code,
                                 "timed_out": self.timed_out}) + "\n")
        return path


def run(name: str, argv: list[str], cwd: str | Path, stdin_text: str | None = None,
        timeout: float = 120.0, env_extra: dict[str, str] | None = None,
        on_stdout_line=None) -> Run:
    """Run argv, recording every chunk with its stream and relative time.

    on_stdout_line(run, line, write) may answer the process by calling
    write(text); it is how drivers reply to control requests.
    """
    r = Run(name=name, argv=list(argv), cwd=str(cwd))
    r.started = time.monotonic()
    proc = subprocess.Popen(argv, cwd=cwd, env=clean_env(env_extra),
                            stdin=subprocess.PIPE, stdout=subprocess.PIPE,
                            stderr=subprocess.PIPE, start_new_session=True)

    def rec(stream: str, data: str) -> None:
        r.events.append({"t": round(time.monotonic() - r.started, 3),
                         "stream": stream, "data": data})

    def write(text: str) -> None:
        rec("stdin", text)
        try:
            proc.stdin.write(text.encode())
            proc.stdin.flush()
        except BrokenPipeError:
            rec("note", "stdin closed by process")

    def close_stdin() -> None:
        try:
            proc.stdin.close()
        except BrokenPipeError:
            pass

    r.write = write          # type: ignore[attr-defined]
    r.close_stdin = close_stdin  # type: ignore[attr-defined]
    if stdin_text is not None:
        write(stdin_text)
        if on_stdout_line is None:
            close_stdin()

    sel = selectors.DefaultSelector()
    sel.register(proc.stdout, selectors.EVENT_READ, "stdout")
    sel.register(proc.stderr, selectors.EVENT_READ, "stderr")
    buf = ""
    deadline = r.started + timeout
    open_streams = 2
    while open_streams:
        remaining = deadline - time.monotonic()
        if remaining <= 0:
            r.timed_out = True
            break
        for key, _ in sel.select(timeout=min(remaining, 1.0)):
            chunk = os.read(key.fileobj.fileno(), 65536)
            if not chunk:
                sel.unregister(key.fileobj)
                open_streams -= 1
                continue
            text = chunk.decode(errors="replace")
            rec(key.data, text)
            if key.data == "stdout" and on_stdout_line:
                buf += text
                while "\n" in buf:
                    line, buf = buf.split("\n", 1)
                    on_stdout_line(r, line, write)
    terminate(proc, r)
    r.exit_code = proc.returncode
    return r


def terminate(proc: subprocess.Popen, r: Run | None = None, grace: float = 5.0) -> None:
    """Stop the whole process group: SIGTERM, then SIGKILL after a grace period."""
    if proc.poll() is None:
        try:
            os.killpg(proc.pid, signal.SIGTERM)
        except ProcessLookupError:
            pass
        try:
            proc.wait(timeout=grace)
        except subprocess.TimeoutExpired:
            os.killpg(proc.pid, signal.SIGKILL)
            proc.wait()
        if r:
            r.events.append({"t": round(time.monotonic() - r.started, 3),
                             "stream": "note", "data": "terminated by harness"})
    else:
        # Children the runtime left behind in its group.
        try:
            os.killpg(proc.pid, signal.SIGKILL)
        except ProcessLookupError:
            pass


class Session:
    """Two-way driver for newline-delimited JSON processes.

    A reader thread per output stream records every chunk into a Run, so the
    trace has the same shape as run(). Drivers call send() and wait_for().
    """

    def __init__(self, name: str, argv: list[str], cwd: str | Path,
                 env_extra: dict[str, str] | None = None):
        import queue
        import threading
        self.run = Run(name=name, argv=list(argv), cwd=str(cwd))
        self.run.started = time.monotonic()
        self.proc = subprocess.Popen(argv, cwd=cwd, env=clean_env(env_extra),
                                     stdin=subprocess.PIPE, stdout=subprocess.PIPE,
                                     stderr=subprocess.PIPE, start_new_session=True)
        self.messages: "queue.Queue[dict]" = queue.Queue()
        self.seen: list[dict] = []
        self._lock = threading.Lock()
        for stream, fh in (("stdout", self.proc.stdout), ("stderr", self.proc.stderr)):
            threading.Thread(target=self._reader, args=(stream, fh), daemon=True).start()

    def _rec(self, stream: str, data: str) -> None:
        with self._lock:
            self.run.events.append({"t": round(time.monotonic() - self.run.started, 3),
                                    "stream": stream, "data": data})

    def _reader(self, stream: str, fh) -> None:
        for raw in iter(fh.readline, b""):
            line = raw.decode(errors="replace")
            self._rec(stream, line)
            if stream == "stdout":
                try:
                    self.messages.put(json.loads(line))
                except json.JSONDecodeError:
                    pass
        self._rec("note", f"{stream} closed")
        if stream == "stdout":
            self.messages.put({"type": "__eof__"})

    def send(self, msg: dict) -> None:
        text = json.dumps(msg) + "\n"
        self._rec("stdin", text)
        try:
            self.proc.stdin.write(text.encode())
            self.proc.stdin.flush()
        except (BrokenPipeError, ValueError):
            self._rec("note", "stdin closed by process")

    def wait_for(self, pred, timeout: float = 120.0, on_message=None) -> dict | None:
        """Return the first message matching pred; on_message sees every message.

        Returns None on timeout or end of output.
        """
        import queue
        deadline = time.monotonic() + timeout
        while True:
            remaining = deadline - time.monotonic()
            if remaining <= 0:
                self._rec("note", "wait_for timed out")
                return None
            try:
                msg = self.messages.get(timeout=remaining)
            except queue.Empty:
                continue
            if msg.get("type") == "__eof__":
                self.messages.put(msg)
                return None
            self.seen.append(msg)
            if on_message:
                on_message(msg)
            if pred(msg):
                return msg

    def close(self, grace: float = 10.0) -> Run:
        try:
            self.proc.stdin.close()
        except (BrokenPipeError, ValueError):
            pass
        try:
            self.proc.wait(timeout=grace)
        except subprocess.TimeoutExpired:
            pass
        terminate(self.proc, self.run)
        self.run.exit_code = self.proc.returncode
        return self.run


# --- sanitizing -------------------------------------------------------------

_SECRET_KEYS = re.compile(r"(token|secret|password|authorization|api[_-]?key|cookie|credential)", re.I)
_SECRET_VALUES = [
    re.compile(r"sk-ant-[A-Za-z0-9_\-]{10,}"),
    re.compile(r"sk-[A-Za-z0-9_\-]{20,}"),
    re.compile(r"eyJ[A-Za-z0-9_\-]{10,}\.[A-Za-z0-9_\-]{10,}\.[A-Za-z0-9_\-]{10,}"),
    re.compile(r"Bearer\s+[A-Za-z0-9._\-]{10,}"),
]
_ACCOUNT_KEYS = re.compile(r"(email|account|organization|org_?id|org_?uuid|user_?id)", re.I)
_REASONING_TYPES = {"thinking", "redacted_thinking", "reasoning"}


def sanitize_text(s: str) -> str:
    for pat in _SECRET_VALUES:
        s = pat.sub("[REDACTED]", s)
    s = s.replace(str(SPIKE_DIR), "$SPIKE")
    s = s.replace(str(HOME), "~")
    user = os.environ.get("USER")
    if user:
        s = re.sub(rf"\b{re.escape(user)}\b", "$USER", s)
    return s


def sanitize(obj):
    """Remove secrets, account identifiers, personal paths and private reasoning.

    IDs that relate messages (request_id, session_id, tool_use_id, uuid) are
    kept so ordering and correlation survive.
    """
    if isinstance(obj, dict):
        if obj.get("type") in _REASONING_TYPES:
            return {"type": obj["type"], "omitted": "private reasoning"}
        out = {}
        for k, v in obj.items():
            if _SECRET_KEYS.search(k) and isinstance(v, str) and v and "tokens" not in k.lower():
                out[k] = "[REDACTED]"
            elif _ACCOUNT_KEYS.search(k) and isinstance(v, str) and v:
                out[k] = "[ACCOUNT]"
            else:
                out[k] = sanitize(v)
        return out
    if isinstance(obj, list):
        return [sanitize(v) for v in obj]
    if isinstance(obj, str):
        return sanitize_text(obj)
    return obj


def write_fixture(path: Path, run_: Run, runtime: str, runtime_version: str,
                  note: str = "", transform=None) -> Path:
    """Retain a sanitized, direction-tagged copy of a run in the repository."""
    path.parent.mkdir(parents=True, exist_ok=True)
    with path.open("w") as fh:
        head = {"fixture": path.stem, "runtime": runtime, "version": runtime_version,
                "argv": [sanitize_text(a) for a in run_.argv], "note": note}
        fh.write(json.dumps(head) + "\n")
        seq = 0
        for e in run_.events:
            if e["stream"] not in ("stdin", "stdout"):
                continue
            for line in e["data"].splitlines():
                if not line.strip():
                    continue
                try:
                    raw = json.loads(line)
                    msg = sanitize(transform(raw) if transform else raw)
                except json.JSONDecodeError:
                    msg = {"unparsed": sanitize_text(line)}
                seq += 1
                fh.write(json.dumps({"seq": seq, "t": e["t"],
                                     "dir": "in" if e["stream"] == "stdin" else "out",
                                     "msg": msg}) + "\n")
        fh.write(json.dumps({"exit": run_.exit_code, "timed_out": run_.timed_out}) + "\n")
    return path
