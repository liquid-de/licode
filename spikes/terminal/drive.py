#!/usr/bin/env python3
"""E07 pty driver: run the same script against both terminal prototypes.

Script: submit a prompt; type a draft while text streams; resize; answer the
approval with y while the draft is in the input line; submit the preserved
draft as turn 2; interrupt turn 2 with Ctrl+C; exit with /exit. Separate runs
check SIGTERM mid-stream, Ctrl+C while idle, and refusal without a terminal.

Each prototype appends its decisions to $LICODE_E07_LOG; the driver asserts on
that log, the order of markers in the raw output, and whether the pty's
termios match the values before launch.

Usage: drive.py [build-dir]   (default spikes/terminal/build)
"""

from __future__ import annotations

import fcntl
import json
import os
import pty
import select
import signal
import struct
import subprocess
import sys
import tempfile
import termios
import time
from pathlib import Path

HERE = Path(__file__).resolve().parent
BUILD = Path(sys.argv[1]) if len(sys.argv) > 1 else HERE / "build"
REPO = HERE.parents[1]


def set_size(fd, cols, rows):
    fcntl.ioctl(fd, termios.TIOCSWINSZ, struct.pack("HHHH", rows, cols, 0, 0))


class Pty:
    def __init__(self, exe: Path, log: Path, cols=100, rows=30):
        self.master, self.slave = pty.openpty()
        set_size(self.master, cols, rows)
        self.before = termios.tcgetattr(self.slave)
        env = {**os.environ, "LICODE_E07_LOG": str(log), "LICODE_E07_WORD_MS": "40", "TERM": "xterm-256color"}
        slave = self.slave

        def child():
            os.setsid()
            fcntl.ioctl(slave, termios.TIOCSCTTY, 0)

        self.proc = subprocess.Popen([str(exe)], stdin=slave, stdout=slave, stderr=slave,
                                     env=env, preexec_fn=child, close_fds=True)
        self.out = bytearray()
        self.log = log
        self.t0 = time.monotonic()

    def pump(self, secs):
        end = time.monotonic() + secs
        while time.monotonic() < end:
            r, _, _ = select.select([self.master], [], [], max(0, end - time.monotonic()))
            if r:
                try:
                    self.out += os.read(self.master, 65536)
                except OSError:
                    return

    def until(self, needle: str, timeout=15):
        end = time.monotonic() + timeout
        while time.monotonic() < end:
            if needle in self.events():
                return True
            self.pump(0.05)
        return False

    def type(self, s: str | bytes, gap=0.02):
        for ch in (s.encode() if isinstance(s, str) else s):
            os.write(self.master, bytes([ch]))
            self.pump(gap)

    def events(self) -> str:
        return self.log.read_text() if self.log.exists() else ""

    def wait_exit(self, timeout=10):
        end = time.monotonic() + timeout
        while self.proc.poll() is None and time.monotonic() < end:
            self.pump(0.05)
        self.pump(0.2)
        return self.proc.poll()

    def restored(self) -> bool:
        return termios.tcgetattr(self.slave) == self.before

    def close(self):
        if self.proc.poll() is None:
            self.proc.kill()
            self.proc.wait()
        os.close(self.master)
        os.close(self.slave)


def order(out: str, markers: list[str]) -> bool:
    idx = [out.find(m) for m in markers]
    return all(i >= 0 for i in idx) and idx == sorted(idx)


def main_script(exe: Path, tmp: Path) -> dict:
    log = tmp / f"{exe.name}-main.log"
    p = Pty(exe, log)
    r = {}
    try:
        r["started"] = p.until("start ")
        p.pump(0.3)
        p.type("hello\r")
        r["turn1_submitted"] = p.until("submit 1 hello")
        p.pump(0.3)
        p.type("draft two")                   # typing while text streams
        set_size(p.master, 72, 24)            # resize while streaming
        r["resize_seen"] = p.until("resize 72 24", 5)
        r["approval_requested"] = p.until("approval-requested")
        p.type("y")
        r["approval_answered_with_draft_present"] = p.until("answer allow", 5)
        r["turn1_completed"] = p.until("turn-finished 1 completed")
        p.type("\r")                          # submit the preserved draft
        r["draft_preserved_and_submitted"] = p.until("submit 2 draft two", 5)
        p.pump(0.6)
        p.type(b"\x03")                       # Ctrl+C during turn 2
        r["interrupted"] = p.until("turn-finished 2 interrupted", 5)
        p.pump(0.3)
        p.type("/exit\r")
        r["exit_code"] = p.wait_exit()
        r["terminal_restored"] = p.restored()
        text = p.out.decode("utf-8", "replace")
        r["output_order_ok"] = order(text, [
            "I will read hello.txt", "Allow? Edit hello.txt", "> allowed",
            "hello.txt now says hi", "[turn completed]", "> draft two", "Tides are", "[turn interrupted]"])
        r["bytes_written"] = len(p.out)
        r["seconds"] = round(time.monotonic() - p.t0, 1)
        r["log"] = p.events().splitlines()
    finally:
        p.close()
    return r


def sigterm_case(exe: Path, tmp: Path) -> dict:
    log = tmp / f"{exe.name}-term.log"
    p = Pty(exe, log)
    try:
        p.until("start ")
        p.pump(0.3)
        p.type("hello\r")
        p.until("submit 1")
        p.pump(0.5)
        p.proc.send_signal(signal.SIGTERM)
        code = p.wait_exit()
        return {"exit_code": code, "terminal_restored": p.restored()}
    finally:
        p.close()


def idle_ctrl_c(exe: Path, tmp: Path) -> dict:
    log = tmp / f"{exe.name}-idle.log"
    p = Pty(exe, log)
    try:
        p.until("start ")
        p.pump(0.3)
        p.type("abc")
        p.type(b"\x03")
        p.pump(0.3)
        alive = p.proc.poll() is None
        p.type("/exit\r")
        code = p.wait_exit()
        return {"still_running_after_idle_ctrl_c": alive, "exit_code": code,
                "terminal_restored": p.restored()}
    finally:
        p.close()


def no_tty(exe: Path) -> dict:
    r = subprocess.run([str(exe)], stdin=subprocess.DEVNULL, capture_output=True, timeout=10)
    return {"exit_code": r.returncode, "stderr": r.stderr.decode().strip()}


def main() -> None:
    results = {}
    with tempfile.TemporaryDirectory(prefix="licode-e07-") as d:
        tmp = Path(d)
        for name in ("e07-line", "e07-ftxui"):
            exe = BUILD / name
            print(f"== {name}", flush=True)
            res = {"main": main_script(exe, tmp), "sigterm": sigterm_case(exe, tmp),
                   "idle_ctrl_c": idle_ctrl_c(exe, tmp), "no_tty": no_tty(exe),
                   "binary_bytes": exe.stat().st_size}
            results[name] = res
            print(json.dumps({k: v for k, v in res["main"].items() if k != "log"}), flush=True)
            print(json.dumps({k: res[k] for k in ("sigterm", "idle_ctrl_c", "no_tty")}), flush=True)
    ev = REPO / "spikes" / "evidence" / "terminal" / "e07.json"
    ev.parent.mkdir(parents=True, exist_ok=True)
    ev.write_text(json.dumps(results, indent=1) + "\n")
    print(f"evidence: {ev.relative_to(REPO)}")


if __name__ == "__main__":
    main()
