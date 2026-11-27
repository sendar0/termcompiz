"""Drive the real program through a PTY and inspect the resulting terminal screen."""
import ctypes as ct
import ctypes.util
import fcntl
import os
from pathlib import Path
import pty
import select
import signal
import struct
import subprocess
import tempfile
import termios
import time

ROOT = Path(__file__).resolve().parents[1]
VT = ct.CDLL(ctypes.util.find_library("vterm"))
PTR = ct.c_void_p


class Rect(ct.Structure):
    _fields_ = [(k, ct.c_int) for k in ("top", "bottom", "left", "right")]


def bind(name, result, *args):
    function = getattr(VT, name)
    function.restype = result
    function.argtypes = args
    return function


new = bind("vterm_new", PTR, ct.c_int, ct.c_int)
free = bind("vterm_free", None, PTR)
screen = bind("vterm_obtain_screen", PTR, PTR)
utf8 = bind("vterm_set_utf8", None, PTR, ct.c_int)
altscreen = bind("vterm_screen_enable_altscreen", None, PTR, ct.c_int)
reset = bind("vterm_screen_reset", None, PTR, ct.c_int)
resize = bind("vterm_set_size", None, PTR, ct.c_int, ct.c_int)
feed = bind("vterm_input_write", ct.c_size_t, PTR, ct.c_char_p, ct.c_size_t)
row_text = bind("vterm_screen_get_text", ct.c_size_t, PTR, ct.c_void_p, ct.c_size_t, Rect)


class Terminal:
    def __init__(self, directory, shell="/bin/sh"):
        self.master, self.slave = pty.openpty()
        self.original = termios.tcgetattr(self.slave)
        self.rows, self.cols = 24, 80
        self.vt = new(self.rows, self.cols)
        utf8(self.vt, 1)
        self.screen = screen(self.vt)
        altscreen(self.screen, 1)
        reset(self.screen, 1)
        self.size(self.rows, self.cols)
        env = dict(os.environ, SHELL=shell, PS1="shell> ", ENV="/dev/null", HISTFILE="/dev/null")
        self.process = subprocess.Popen(
            [ROOT / "termcompiz"], stdin=self.slave, stdout=self.slave, stderr=self.slave,
            cwd=directory, env=env, start_new_session=True,
        )

    def size(self, rows, cols):
        self.rows, self.cols = rows, cols
        resize(self.vt, rows, cols)
        fcntl.ioctl(self.slave, termios.TIOCSWINSZ, struct.pack("HHHH", rows, cols, 0, 0))
        if hasattr(self, "process"):
            self.process.send_signal(signal.SIGWINCH)

    def pump(self, seconds):
        deadline = time.monotonic() + seconds
        while time.monotonic() < deadline:
            if not select.select([self.master], [], [], max(0, deadline-time.monotonic()))[0]:
                break
            data = os.read(self.master, 65536)
            feed(self.vt, data, len(data))

    def lines(self):
        lines = []
        buf = ct.create_string_buffer(self.cols * 32)
        for y in range(self.rows):
            n = row_text(self.screen, buf, len(buf), Rect(y, y+1, 0, self.cols))
            lines.append(buf.raw[:n].decode())
        return lines

    def wait(self, predicate, description):
        deadline = time.monotonic() + 4
        while time.monotonic() < deadline:
            self.pump(.04)
            lines = self.lines()
            if predicate(lines):
                return
        raise AssertionError(f"Missing {description}\n" + "\n".join(lines))

    def send(self, data):
        os.write(self.master, data if isinstance(data, bytes) else data.encode())

    def line(self, value):
        self.wait(lambda rows: value in [row.strip() for row in rows], repr(value))

    def focus(self, face):
        self.wait(lambda r: f"{face:02} / 04" in r[-1] and "shell>" in "\n".join(r), f"shell {face}")
        self.pump(.48)

    def close(self):
        if self.process.poll() is None:
            self.process.terminate()
        try:
            self.process.wait(timeout=3)
        finally:
            os.close(self.master)
            os.close(self.slave)
            free(self.vt)


def exercise(directory):
    t = Terminal(directory)
    left, right = b"\x1b[1;7D", b"\x1b[1;7C"
    try:
        t.wait(lambda r: "TERMCOMPIZ" in r[0] and "4 live" in r[0], "cube")
        t.pump(.12)
        assert "▀" in "".join(t.lines()), "expected shaded cube surfaces"
        t.send("\r")
        t.focus(1)
        # Each face retains shell-local state and receives keystrokes from the
        # moment it is selected, including before its animation finishes.
        t.send("tag=A; printf 'first-%s\\n' \"$TERMCOMPIZ_FACE\"\n")
        t.line("first-1")
        t.send("(sleep 1; echo background-finished) &\n")
        t.send(right[:3])
        t.pump(.018)
        t.send(right[3:])
        t.send("printf 'second-%s-%s\\n' \"$TERMCOMPIZ_FACE\" \"${tag:-fresh}\"\n")
        t.line("second-2-fresh")
        for n in (3, 4, 1):
            t.send(right)
            t.send("printf 'arrived-%s\\n' \"$TERMCOMPIZ_FACE\"\n")
            t.line(f"arrived-{n}")
        t.wait(lambda rows: any(line.strip().removeprefix("shell> ") == "background-finished"
                                for line in rows), "background output from face 1")
        t.send("printf 'kept-%s\\n' \"$tag\"\n")
        t.line("kept-A")
        t.send("printf 'wide-界-e\\314\\201-end\\n'\n")
        t.line("wide-界-e\u0301-end")
        t.send(b"\x07")
        t.pump(.5)
        t.send(b"\x1b[<0;60;11M\x1b[<0;60;11m")
        t.focus(2)
        t.send(left)
        t.focus(1)
        t.send(left)
        t.focus(4)
        t.size(31, 97)
        t.send("stty size\n")
        t.line("30 97")

        # The input decoder keeps the original paste recipient even when
        # control characters and shortcut sequences arrive in separate reads.
        t.send("stty -echo -icanon min 1; printf '\\033[?2004h'; "
               "dd bs=1 count=16 2>/dev/null | od -An -tx1 > paste; stty sane\n")
        t.pump(.18)
        for part in (b"\x1b[20", b"0~A\x07", b"BC\x1b[", b"201~"):
            t.send(part)
            t.pump(.025)
        t.wait(lambda _: (Path(directory)/"paste").is_file() and
               "42 43 1b 5b 32 30 31 7e" in (Path(directory)/"paste").read_text(), "intact paste")
        t.send("printf '\\033[?1049h\\033[2J\\033[HALTERNATE'; read junk; printf '\\033[?1049l'\n")
        t.wait(lambda r: r[0].startswith("ALTERNATE"), "alternate screen")
        t.send(right)
        t.focus(1)
        t.send(left)
        t.wait(lambda r: r[0].startswith("ALTERNATE"), "preserved alternate screen")
        t.send("\r")
        t.focus(4)
        t.send(b"\x07")
        t.wait(lambda r: "Cube view" in r[0], "overview")
        t.pump(.48)
        before = t.lines()[1:-1]
        t.send(b"\x1b[A\x1b[<0;54;12M\x1b[<32;18;17M\x1b[<0;18;17m")
        t.pump(.5)
        assert t.lines()[1:-1] != before, "mouse orbit did not change the cube"
        t.send(b"\x1b")
        t.focus(4)
        t.send("exit\n")
        t.wait(lambda r: "3 live" in r[0] and "Restart" in r[-1], "closed face")
        t.send("\r")
        t.focus(4)
        t.send("printf 'restarted-%s\\n' \"$TERMCOMPIZ_FACE\"\n")
        t.line("restarted-4")
        t.send(b"\x07q")
        assert t.process.wait(timeout=3) == 0
        assert termios.tcgetattr(t.slave) == t.original, "host tty settings changed"
    finally:
        t.close()


if __name__ == "__main__":
    with tempfile.TemporaryDirectory() as directory:
        exercise(directory)
    print("PASS: four PTYs, live background output, cube input, resize, paste, alternate screen, restart and cleanup")
