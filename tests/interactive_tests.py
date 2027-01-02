#!/usr/bin/env python3
"""Interactive end to end tests: ncsh runs in a pseudo-terminal, like at a prompt.

Covers what only the interactive shell does: the rc file, aliases, continuation lines (> prompt), job control
(Ctrl-Z, jobs, fg, bg, kill %1, Done notices) and traps at the prompt. Scripts are covered by
tests/noninteractive_tests.sh and tests/compare, the line editor by the acceptance tests.

Usage: tests/interactive_tests.py [path to ncsh]
"""

import fcntl
import os
import pty
import re
import select
import shutil
import signal
import struct
import sys
import tempfile
import termios
import time
import warnings
from concurrent.futures import ThreadPoolExecutor

NCSH = os.path.realpath(sys.argv[1] if len(sys.argv) > 1 else "./bin/ncsh")
PROMPT = "❱ "
CONTINUATION = "> "
ANSI = re.compile(r"\x1b\[[0-9;?]*[a-zA-Z]|\x1b[()][A-Z0-9]|\r")

RC = """# new style: a script
alias ll='echo LL | tr L l'
alias sudo2='echo sudo2 '
alias inner='echo inner'
export RC_VAR=from_rc
greet() { echo "hi $1"; }
# the older format still works
ALIAS oldstyle=echo old style
PATH+=/opt/ncsh-interactive-test
"""


class Shell:
    def __init__(self, home):
        self.pid, self.fd = pty.fork()
        if self.pid == 0:
            env = {"HOME": home, "TERM": "xterm", "PATH": os.environ.get("PATH", "/usr/bin:/bin"),
                   "LANG": "C.UTF-8"}
            os.chdir(home)
            os.execve(NCSH, ["ncsh"], env)
        # a window size like a real terminal: without one the line editor asks for the cursor position on every
        # redraw, and keys typed ahead of the answer get mixed up with it
        fcntl.ioctl(self.fd, termios.TIOCSWINSZ, struct.pack("HHHH", 50, 200, 0, 0))
        self.out = ""
        self.read_until(lambda text: text.count(PROMPT) >= 1, 5)

    def _read(self, timeout):
        r, _, _ = select.select([self.fd], [], [], timeout)
        if not r:
            return False
        try:
            data = os.read(self.fd, 65536)
        except OSError:
            return False
        if not data:
            return False
        # bestline asks for the cursor position: answer it
        for _ in range(data.count(b"\x1b[6n")):
            os.write(self.fd, b"\x1b[1;1R")
        self.out += data.decode(errors="replace")
        return True

    def drain(self, quiet=0.15):
        """Read until nothing arrives for quiet seconds: redraws of the prompt are done."""
        while self._read(quiet):
            pass

    def read_until(self, done, timeout, quiet=0.15):
        """Read until done(text) holds and then nothing more arrives for quiet seconds."""
        end = time.time() + timeout
        start = len(self.out)
        while time.time() < end:
            if done(ANSI.sub("", self.out[start:])):
                if not self._read(quiet):
                    break
                continue
            self._read(0.05)
        return ANSI.sub("", self.out[start:])

    @staticmethod
    def _after_newline_has(text, wait_for):
        newline = text.find("\n")
        return newline >= 0 and wait_for in text[newline:]

    def send(self, line, wait_for=PROMPT, timeout=5):
        """Send a line, return what's printed up to the next prompt (wait_for)."""
        self.drain()
        os.write(self.fd, line.encode() + b"\r")
        return self.read_until(lambda t: self._after_newline_has(t, wait_for), timeout)

    def key(self, byte, wait_for=PROMPT, timeout=5):
        os.write(self.fd, bytes([byte]))
        return self.read_until(lambda t: wait_for in t, timeout)

    def close(self):
        if getattr(self, "ended", False):  # its pid isn't its own anymore
            return
        try:
            os.write(self.fd, b"exit\r")
            time.sleep(0.2)
            os.kill(self.pid, signal.SIGKILL)
        except OSError:
            pass
        try:
            os.waitpid(self.pid, 0)
        except ChildProcessError:
            pass


passed = 0
failed = 0


def check(name, output, *expected, absent=()):
    global passed, failed
    missing = [e for e in expected if e not in output]
    present = [a for a in absent if a in output]
    if missing or present:
        failed += 1
        print(f"FAILED: {name}")
        for m in missing:
            print(f"  expected: {m!r}")
        for p in present:
            print(f"  not expected: {p!r}")
        print(f"  output: {output!r}")
    else:
        passed += 1


def interrupt(line, setup=None, presses=1):
    """Run line in a new shell, press Ctrl-C (again up to presses times when the prompt doesn't come back). Returns what's printed after it, and what the next command prints."""
    home = tempfile.mkdtemp(prefix="ncsh-interrupt-")
    sh = Shell(home)
    try:
        if setup:
            sh.send(setup)
        sh.drain()
        os.write(sh.fd, line.encode() + b"\r")
        time.sleep(0.5)
        sh.drain()  # the echo of the line isn't output
        out = sh.key(3, timeout=4 if presses == 1 else 1)
        while PROMPT not in out and presses > 1:
            presses -= 1
            out += sh.key(3, timeout=1)
        return out, sh.send("echo status=$? next", timeout=2)
    finally:
        sh.close()
        shutil.rmtree(home, ignore_errors=True)


def ctrl_c_tests():
    """Ctrl-C stops everything on the line, not only the program that's running."""
    stops = [
        ("while loop", "while true; do sleep 30; done"),
        ("until loop", "until false; do sleep 30; done"),
        ("for loop", "for i in 1 2 3; do sleep 30; done"),
        ("C-style for loop", "for ((;;)); do sleep 30; done"),
        ("nested loops", "while true; do for i in 1 2; do sleep 30; done; done"),
        ("loop in a function", "f() { while true; do sleep 30; done; }; f"),
        ("loop of builtins", "while true; do true; done"),
        ("loop of short programs", "while true; do /bin/true; done"),
        ("loop of pipelines", "while true; do sleep 30 | cat; done"),
        ("loop in eval", "eval 'while true; do sleep 30; done'"),
        ("loop of command substitutions", "while true; do echo $(sleep 30) >/dev/null; done"),
        ("wait", "sleep 30 & wait"),
        ("wait for a pid", "sleep 30 & wait $!"),
        ("read", "read x"),
        ("mapfile", "mapfile x"),
    ]
    skips = [
        ("; list", "sleep 30; echo SECOND"),
        ("|| list", "sleep 30 || echo SECOND"),
        ("if condition", "if sleep 30; then echo SECOND; else echo SECOND; fi"),
        ("negation", "! sleep 30 && echo SECOND"),
        ("command with an interrupted substitution", "echo SECOND $(sleep 30)"),
        ("loop over an interrupted substitution", "for i in 1 $(sleep 30); do echo SECOND; done"),
    ]
    # each case has its own shell and spends its time waiting: run several at once
    with ThreadPoolExecutor(8) as pool, warnings.catch_warnings():
        warnings.simplefilter("ignore", DeprecationWarning)  # forking with threads: the child only calls exec
        # a Ctrl-C that arrives while a program is already exiting is lost, in bash too: press it again
        stopped = list(pool.map(lambda case: interrupt(case[1], presses=8 if "/bin/true" in case[1] else 1), stops))
        skipped = list(pool.map(lambda case: interrupt(case[1]), skips))
        # like bash: with a trap for INT Ctrl-C still ends a loop, but not a list
        trapped_loop = interrupt("while true; do sleep 30; done", setup="trap 'true' INT")
        trapped_list = interrupt("sleep 30; echo SECOND", setup="trap 'true' INT")
    for (name, _), (out, after) in zip(stops, stopped):
        check(f"Ctrl-C stops: {name}", out, PROMPT)
        check(f"status and next command after Ctrl-C: {name}", after, "status=130 next")
    for (name, _), (out, _) in zip(skips, skipped):
        check(f"Ctrl-C skips the rest: {name}", out, PROMPT, absent=("SECOND",))
    check("Ctrl-C with a trap for INT ends a loop", trapped_loop[1], "status=130 next")
    check("Ctrl-C with a trap for INT continues a list", trapped_list[0], "SECOND")


def history_tests():
    """The history file is shared: a session only adds its own commands to it, as they're run."""
    home = tempfile.mkdtemp(prefix="ncsh-history-")
    path = os.path.join(home, ".config", "ncsh", "ncsh_history")
    os.makedirs(os.path.dirname(path))
    with open(path, "w") as f:
        f.write("echo old\necho old\necho other\n")

    def saved():
        with open(path) as f:
            return f.read()

    shells = []

    def shell():
        shells.append(Shell(home))
        return shells[-1]

    try:
        first, second = shell(), shell()
        first.send("echo from first")
        check("a command is saved when it's run", saved(), "echo other\necho from first\n")
        second.send("echo from second")
        with open(path, "a") as f:  # like ncsh-bash
            f.write("echo from bash\n")
        everything = "echo old\necho old\necho other\necho from first\necho from second\necho from bash\n"
        for sh in (first, second):
            os.write(sh.fd, b"exit\r")
            sh.read_until(lambda t: "exit" in t[t.find("\n"):], 3)
        check("exit keeps the commands of other sessions", saved(), everything)

        sh = shell()
        sh.send("echo twice")
        sh.send("echo twice")
        check("a repeated command is saved once", saved(), "echo twice\n", absent=("echo twice\necho twice",))
        sh.send("cat <<EOF", wait_for=CONTINUATION)
        sh.send("in the here-document", wait_for=CONTINUATION)
        sh.send("EOF")
        check("lines of a here-document aren't saved as commands", saved(), absent=("in the here-document", "EOF"))
        sh.send("eval 'echo in eval'")
        check("a command in eval isn't saved", saved(), "eval 'echo in eval'\n", absent=("\necho in eval",))
        sh.send("fi")
        check("a syntax error is saved", saved(), "\nfi\n")
        check("history add", sh.send("history add 'echo added'; echo status=$?"), "status=0")
        check("history add is saved", saved(), "\necho added\n")

        # the terminal is closed while a command runs
        sh.drain()
        os.write(sh.fd, b"sleep 5 # closed\r")
        time.sleep(0.4)
        os.kill(sh.pid, signal.SIGKILL)
        check("a command is saved before it ends", saved(), "sleep 5 # closed\n")

        # clean and rm change the file, which has more than this session loaded
        sh = shell()
        with open(path, "a") as f:
            f.write("echo added later\necho from first\n")
        check("a command after history clean", sh.send("history clean; echo still here"), "\nstill here")
        text = saved()
        check("history clean keeps other sessions' commands", text, "echo added later\n")
        check("history clean removes duplicates", str([text.count(c + "\n") for c in ("echo old", "echo from first")]),
              "[1, 1]")
        check("history clean reloads", sh.send("history"), "echo added later\n")
        with open(path, "a") as f:
            f.write("echo added last\n")
        sh.send("history rm 'echo from second'")
        text = saved()
        check("history rm", text, "echo added last\n", "echo from first\n", absent=("\necho from second\n",))
        out = sh.send("history")
        check("history rm removes it from this session", out, "echo from first\n", "echo added last\n",
              absent=("\necho from second\n",))
        check("history rm of what isn't there", sh.send("history rm nothing"), "was not found")
        check("the shell still works", sh.send("history count; echo fine"), "fine")
        check("permissions of the history file", oct(os.stat(path).st_mode & 0o777), "0o600")
        check("nothing else is left next to it", str([n for n in os.listdir(os.path.dirname(path)) if "ncsh_history" in n]),
              "['ncsh_history']")
    finally:
        for sh in shells:
            sh.close()
        shutil.rmtree(home, ignore_errors=True)


PASTE = b"\x1b[200~%s\x1b[201~"
CTRL_LEFT, CTRL_RIGHT, ALT_DOT = b"\x1b[1;5D", b"\x1b[1;5C", b"\x1b."
LEFT, RIGHT, END = b"\x1b[D", b"\x1b[C", b"\x1b[F"


def editor_checks(name, sh, prompt):
    """The line editor, in ncsh and in ncsh-bash (tests/bash/interactive_bash_tests.py)."""
    def typed(keys):
        sh.drain()
        os.write(sh.fd, keys)
        time.sleep(0.2)
        return sh.send("", wait_for=prompt)

    def output(keys):  # without the line itself: what's after its last redraw
        out = typed(keys)
        return out[out.find("\n"):]

    # pasted text is only text: a tab doesn't complete, a newline doesn't run anything
    out = output(PASTE % b"if true; then\r\techo indented\r\tprintf '<%s>\\n' 'a\tb'\rfi")
    check(f"{name}: paste with tabs", out, "\nindented\n<a\tb>\n", absent=("command not found",))
    check(f"{name}: paste one line with a tab", output(PASTE % b"echo 'c\td'"), "\nc\td\n")
    check(f"{name}: paste Windows line ends", output(PASTE % b"echo 'l1\r\nl2'"), "\nl1\nl2\n")
    check(f"{name}: paste control characters", output(PASTE % b"echo x\x01\x15\x17y\x1b[Dz"), "\nxyz\n")
    sh.drain()
    os.write(sh.fd, PASTE % b"echo not run\r")
    time.sleep(0.3)
    sh.drain()
    check(f"{name}: a pasted newline waits for enter", ANSI.sub("", sh.out[-60:]), absent=("\nnot run",))
    sh.key(3, wait_for=prompt)
    sh.send("echo before1", wait_for=prompt)
    sh.send("echo before2", wait_for=prompt)
    typed(PASTE % b"true\rtrue\rtrue\r")
    check(f"{name}: paste keeps the history", output(b"\x12before1"), "\nbefore1\n")

    # typed while a command runs: the terminal makes a newline of enter
    sh.drain()
    os.write(sh.fd, b"sleep 0.6\r")
    time.sleep(0.2)
    os.write(sh.fd, b"echo ahead$((1+1))\recho again$((1+2))\r")
    out = sh.read_until(lambda t: "\nagain3\n" in t and t.rstrip(" ").endswith(prompt.strip()), 4)
    check(f"{name}: commands typed ahead run", out, "\nahead2\n", "\nagain3\n")

    check(f"{name}: Ctrl-Left", output(b"echo aa bb" + CTRL_LEFT + b"X"), "\naa Xbb\n")
    check(f"{name}: Ctrl-Right", output(b"echo aa bb\x01" + CTRL_RIGHT * 2 + b"X"), "\naaX bb\n")
    check(f"{name}: Ctrl-Delete", output(b"echo aa bb" + CTRL_LEFT * 2 + b"\x1b[3;5~"), "\nbb\n")
    check(f"{name}: shift and arrows", output(b"echo ab\x1b[1;2DX"), "\naXb\n")

    sh.send("echo first 'last word'", wait_for=prompt)
    check(f"{name}: Alt-. inserts the last argument", output(b"echo A " + ALT_DOT), "\nA last word\n")
    sh.send("echo older", wait_for=prompt)
    sh.send("echo newer", wait_for=prompt)
    check(f"{name}: Alt-. again: the command before", output(b"echo B " + ALT_DOT * 2 + b" C"), "\nB older C\n")
    check(f"{name}: Alt-. in the middle", output(b"echo D  E" + b"\x1b[D" * 2 + ALT_DOT), "\nD C E\n")

    # ghost text: the rest of an earlier command
    for key, accept in ("Right", RIGHT), ("End", END), ("Ctrl-F", b"\x06"), ("Ctrl-E", b"\x05"):
        word = "ghost" + key.replace("-", "").lower()
        sh.send(f"echo {word}s one/two three", wait_for=prompt)
        check(f"{name}: {key} accepts ghost text", output(f"echo {word}".encode() + accept),
              f"\n{word}s one/two three\n")
    sh.send("echo wordghosts one/two three", wait_for=prompt)
    check(f"{name}: Ctrl-Right accepts a word", output(b"echo wordgh" + CTRL_RIGHT), "\nwordghosts\n")
    sh.send("echo pathghosts one/two three", wait_for=prompt)
    check(f"{name}: Ctrl-Right again", output(b"echo pathgh" + CTRL_RIGHT * 2 + b"X"), "\npathghosts oneX\n")
    sh.send("echo tabghosts one", wait_for=prompt)
    check(f"{name}: Tab doesn't accept ghost text", output(b"echo tabgh\t"), "\ntabgh\n")
    sh.send("echo entghosts one", wait_for=prompt)
    check(f"{name}: Enter doesn't accept ghost text", output(b"echo entgh"), "\nentgh\n")
    sh.send("echo midghosts one", wait_for=prompt)
    check(f"{name}: Right in the line only moves", output(b"echo midgh" + LEFT + RIGHT), "\nmidgh\n")
    check(f"{name}: End in the line only moves", output(b"echo midgh" + LEFT + END), "\nmidgh\n")
    check(f"{name}: Right without ghost text", output(b"echo nothing_like_it" + RIGHT), "\nnothing_like_it\n")



TAB, SHIFT_TAB, UP, DOWN, ESC, ENTER = b"\t", b"\x1b[Z", b"\x1b[A", b"\x1b[B", b"\x1b", b"\r"


def list_files(home):
    for name in ["p_alpha", "p_beta", "p_gamma", "lo_ng_one", "lo_ng_two", "é_à1", "é_á2"] + [f"m_{i:02}" for i in range(40)] + \
            [f"w_{i:02}" for i in range(40)] + ["w_" + "long" * 40, "v_short", "v_" + "long" * 40]:
        open(os.path.join(home, name), "w").close()


def list_checks(name, sh, prompt):
    """The list of completions, in ncsh and in ncsh-bash. The directory has the files of list_files."""
    def typed(*keys):  # each at once: like typing fast
        sh.drain()
        for k in keys:
            os.write(sh.fd, k)
            time.sleep(0.15)
        return sh.send("", wait_for=prompt, timeout=2)

    def output(*keys):
        out = typed(*keys)
        return out[out.find("\n"):]

    line = b"echo p_" + TAB
    check(f"{name}: list, nothing is chosen", output(line), "\np_\n")
    sh.drain()
    os.write(sh.fd, line)
    check(f"{name}: list is shown", sh.read_until(lambda t: "gamma" in t, 2), "\np_alpha  p_beta   p_gamma")
    sh.send("", wait_for=prompt)
    os.write(sh.fd, b"echo w_" + TAB)
    out = sh.read_until(lambda t: "w_longlong" in t, 2)
    check(f"{name}: list, a very long name doesn't take the other columns", out, "\nw_00" + " " * 18 + "w_01 ")
    check(f"{name}: list, a very long name is cut", out, "  w_longlonglonglongl\u2026")
    check(f"{name}: list, a very long name is chosen", output(SHIFT_TAB + ENTER), "\nw_" + "long" * 40 + "\n")
    os.write(sh.fd, b"echo v_" + TAB)
    check(f"{name}: list, a long name is whole when all of them fit", sh.read_until(lambda t: "v_short" in t, 2),
          "\nv_" + "long" * 40 + "\nv_short")
    sh.send("", wait_for=prompt)
    check(f"{name}: list, tab chooses", output(line + TAB + ENTER), "\np_alpha\n")
    check(f"{name}: list, enter keeps the choice only", output(line + TAB + ENTER, b"x"), "\np_alpha x\n")
    check(f"{name}: list, tab again", output(line + TAB * 2 + ENTER), "\np_beta\n")
    check(f"{name}: list, tab slowly", output(line, TAB, TAB, ENTER), "\np_beta\n")
    check(f"{name}: list, tab after the last", output(line + TAB * 4 + ENTER), "\np_alpha\n")
    check(f"{name}: list, shift-tab", output(line + TAB * 2 + SHIFT_TAB + ENTER), "\np_alpha\n")
    check(f"{name}: list, shift-tab first", output(line + SHIFT_TAB + ENTER), "\np_gamma\n")
    check(f"{name}: list, right and left", output(line + RIGHT * 3 + LEFT + ENTER), "\np_beta\n")
    check(f"{name}: list, down", output(b"echo m_" + TAB + DOWN * 2 + ENTER), "\nm_33\n")
    check(f"{name}: list, down in a short row", output(b"echo m_" + TAB + SHIFT_TAB + UP + RIGHT * 5 + DOWN + ENTER),
          "\nm_39\n")
    check(f"{name}: list, down after the last row", output(b"echo m_" + TAB + DOWN * 3 + ENTER), "\nm_00\n")
    check(f"{name}: list, up", output(b"echo m_" + TAB + DOWN * 2 + UP + ENTER), "\nm_00\n")
    check(f"{name}: list, up from the first row", output(b"echo m_" + TAB + DOWN + UP + ENTER), "\nm_33\n")
    check(f"{name}: list, up from the first row, short last row",
          output(b"echo m_" + TAB + DOWN + RIGHT * 9 + UP + ENTER), "\nm_09\n")
    check(f"{name}: list, escape", output(line + TAB, ESC, b"x"), "\np_x\n")
    check(f"{name}: list, Ctrl-G", output(line + TAB + b"\x07x"), "\np_x\n")
    check(f"{name}: list, another key keeps the choice", output(line + TAB + b"x"), "\np_alpha x\n")
    check(f"{name}: list, typing closes it", output(line + b"al" + TAB), "\np_alpha\n")
    check(f"{name}: list, the common start is completed", output(b"echo lo" + TAB), "\nlo_ng_\n")
    check(f"{name}: list, escape keeps the common start", output(b"echo lo" + TAB * 2, ESC), "\nlo_ng_\n")
    check(f"{name}: list, the common start has whole characters", output("echo é".encode() + TAB), "\né_\n")
    check(f"{name}: list, in the middle of a line", output(b"echo p_ end" + LEFT * 4 + TAB * 3 + ENTER, b"X"),
          "\np_beta X end\n")
    sh.send("echo p_ghost and more", wait_for=prompt)
    check(f"{name}: list hides ghost text", output(line + RIGHT + ENTER), "\np_alpha\n")
    sh.drain()
    os.write(sh.fd, line + TAB)
    time.sleep(0.15)
    sh.key(3, wait_for=prompt)
    check(f"{name}: Ctrl-C in the list", output(b"echo after"), "\nafter\n")


def tab_checks(name, sh, prompt):
    """NCSH_TAB=accept: tab is like the right arrow, twice completes. The directory has the files of list_files."""
    def output(*keys, wait=0.15):
        sh.drain()
        for k in keys:
            os.write(sh.fd, k)
            time.sleep(wait)
        out = sh.send("", wait_for=prompt, timeout=2)
        return out[out.find("\n"):]

    sh.send("echo p_ghost", wait_for=prompt)
    check(f"{name}: a tab completes without NCSH_TAB", output(b"echo p_a" + TAB), "\np_alpha\n")
    sh.send("NCSH_TAB=accept", wait_for=prompt)
    sh.send("echo ghost_text", wait_for=prompt)
    sh.send("echo p_ghost", wait_for=prompt)
    check(f"{name}: a tab accepts ghost text", output(b"echo p_", TAB), "\np_ghost\n")
    check(f"{name}: a tab doesn't complete", output(b"echo v_s", TAB), "\nv_s\n")
    check(f"{name}: a tab moves right", output(b"echo xz" + LEFT, TAB, b"y"), "\nxzy\n")
    check(f"{name}: two tabs complete", output(b"echo p_a", TAB + TAB), "\np_alpha\n")
    check(f"{name}: two tabs, slower", output(b"echo p_a", TAB, TAB), "\np_alpha\n")
    check(f"{name}: two tabs complete what was typed, not the ghost text", output(b"echo p_", TAB, TAB, TAB + ENTER),
          "\np_alpha\n")
    check(f"{name}: two tabs in a line", output(b"echo p_a end" + LEFT * 4, TAB, TAB, b"X"), "\np_alpha X end\n")
    check(f"{name}: a late tab doesn't take ghost text back", output(b"echo gho", TAB, TAB, wait=0.8),
          "\nghost_text\n")
    check(f"{name}: a late tab completes when the first did nothing", output(b"echo lo_ng_o", TAB, TAB, wait=0.8),
          "\nlo_ng_one\n")
    check(f"{name}: another key between two tabs", output(b"echo gho", TAB, b"z", TAB), "\nghost_textz\n")
    check(f"{name}: tabs in the list", output(b"echo p_", TAB + TAB, TAB, TAB, ENTER), "\np_beta\n")
    sh.send("unset NCSH_TAB", wait_for=prompt)
    check(f"{name}: a tab completes after unset NCSH_TAB", output(b"echo p_a" + TAB), "\np_alpha\n")


def tab_tests():
    home = tempfile.mkdtemp(prefix="ncsh-tab-")
    list_files(home)
    sh = Shell(home)
    try:
        tab_checks("ncsh", sh, PROMPT)
    finally:
        sh.close()
        shutil.rmtree(home, ignore_errors=True)


def list_tests():
    home = tempfile.mkdtemp(prefix="ncsh-list-")
    list_files(home)
    sh = Shell(home)
    try:
        list_checks("ncsh", sh, PROMPT)
    finally:
        sh.close()
        shutil.rmtree(home, ignore_errors=True)


def editor_tests():
    home = tempfile.mkdtemp(prefix="ncsh-editor-")
    os.mkdir(os.path.join(home, "a_directory"))  # what a tab would complete
    sh = Shell(home)
    try:
        editor_checks("ncsh", sh, PROMPT)
    finally:
        sh.close()
        shutil.rmtree(home, ignore_errors=True)


def completion_tests():
    """Tab in ncsh: commands, paths and variables. ncsh-bash has bash's completions too, see its tests."""
    home = tempfile.mkdtemp(prefix="ncsh-completion-")
    for name in "a file", "unique_file", "only/inside":
        path = os.path.join(home, name)
        os.makedirs(os.path.dirname(path), exist_ok=True)
        open(path, "w").close()
    for name in "a_directory", "bin", "unique_dir":
        os.mkdir(os.path.join(home, name))
    program = os.path.join(home, "bin", "zq_program")
    with open(program, "w") as f:
        f.write('#!/bin/sh\necho "program[$*]"\n')
    os.chmod(program, 0o755)
    sh = Shell(home)

    def tab(line, after=b""):
        sh.drain()
        os.write(sh.fd, line.encode() + b"\t" + after)
        time.sleep(0.2)
        out = sh.send("", timeout=2)
        return out[out.find("\n"):]

    try:
        sh.send("export PATH=$PATH:$HOME/bin MY_EXPORTED_VAR=exported")
        sh.send("MY_SHELL_VAR=shell")
        sh.send("zq_function() { echo \"function[$*]\"; }")
        sh.send("alias zqalias='echo aliased'")
        check("complete a program", tab("zq_p", b"x"), "\nprogram[x]\n")
        check("complete a function", tab("zq_f", b"x"), "\nfunction[x]\n")
        check("complete an alias", tab("zqa", b"x"), "\naliased x\n")
        check("complete a builtin", tab("unali", b"zqalias; echo $?"), "\n0\n")
        check("complete a builtin of the executor", tab("readarr", b"</dev/null; echo $?"), "\n0\n")
        check("complete after a pipe", tab("true && zq_p", b"y"), "\nprogram[y]\n")
        check("complete a program by its path", tab("./bin/zq", b"z"), "\nprogram[z]\n")
        check("complete a file", tab("echo unique_f"), "\nunique_file\n")
        check("complete a file with a space", tab("echo a\\ f"), "\na file\n")
        check("complete in quotes", tab("echo 'a f"), "\na file\n")
        check("complete a directory", tab("echo a_d", b"x"), "\na_directory/x\n")
        check("complete in a directory", tab("echo ~/only/ins", b"; echo x"), "/only/inside\nx\n")
        check("complete after a redirection", tab("echo to_file >unique_f", b"; cat unique_file"), "\nto_file\n")
        check("complete a directory for cd", tab("cd unique_", b"; pwd; cd"), "/unique_dir\n")
        for name in "it's", 'say "$hi"':
            open(os.path.join(home, name), "w").close()
        check("complete a quote in quotes", tab("echo 'it"), "\nit's\n")
        check("complete a $ in quotes", tab('echo "say'), '\nsay "$hi"\n')
        check("complete a variable", tab("echo $MY_SH"), "\nshell\n")
        check("complete an exported variable", tab("echo $MY_EX"), "\nexported\n")
        check("complete a variable in braces", tab("echo ${MY_SH", b"x"), "\nshellx\n")
        check("complete a variable in quotes", tab('echo "a $MY_SH', b'"'), "\na shell\n")
        check("complete nothing", tab("echo zzz_nothing"), "\nzzz_nothing\n")
        check("complete the middle of a line", tab("echo unique_f end" + "\x1b[D" * 4, b"X"), "\nunique_file X end\n")
    finally:
        sh.close()
        shutil.rmtree(home, ignore_errors=True)


def autocompletion_tests():
    """The text shown after the cursor: the command of the history that's used most, end accepts it."""
    home = tempfile.mkdtemp(prefix="ncsh-autocompletion-")
    path = os.path.join(home, ".config", "ncsh", "ncsh_history")
    os.makedirs(os.path.dirname(path))
    with open(path, "w", encoding="utf-8") as f:
        f.writelines(f"echo a{i:02}\n" for i in range(60))
        f.write("echo most used\necho most used\nprintf 'café %s' latte\nprintf 'a\tb'\nprint_secret\n")
        # as large as the file can be, all different
        digits = "".join(f"{i * 7919 % 100003:05}" for i in range(100))
        f.writelines(f"true {i:04} {digits[i % 50:]}\n" for i in range(950))
    sh = Shell(home)

    def accept(line):
        sh.drain()
        os.write(sh.fd, line.encode())
        time.sleep(0.1)
        os.write(sh.fd, END)
        out = sh.send("", timeout=2)
        return out[out.find("\n"):]

    try:
        check("the most used command is suggested", accept("echo "), "\nmost used\n")
        check("a command with utf-8 is suggested", accept("printf 'c"), "\ncafé latte")
        check("a command with a tab isn't suggested", accept("printf 'a"), absent=("ab",))
        sh.key(3)  # the quote that's still open
        sh.send("history rm print_secret")
        sh.drain()
        check("a removed command isn't suggested", accept("print_s"), "print_s", absent=("print_secret",))
        check("the others still are", accept("echo m"), "\nmost used\n")
    finally:
        sh.close()
        shutil.rmtree(home, ignore_errors=True)


def terminal_tests():
    """What builtins and startup options do with the terminal."""
    home = tempfile.mkdtemp(prefix="ncsh-terminal-")
    sh = Shell(home)
    try:
        sh.send("mkdir -p from to")
        check("z updates PWD and OLDPWD", sh.send("cd from; z ../to; echo \"${PWD##*/} ${OLDPWD##*/}\"; cd .."), "to from")
        check("z fails like cd does", sh.send("z zzz_no_such_dir; echo \"status $?\""), "status 1")
        check("z status", sh.send("z from; echo \"status $?\"; cd .."), "status 0")
        check("NCSH_Z_MAX", sh.send("NCSH_Z_MAX=3; z add /a; z add /b; z add /c; z add /d; z count"), "currently: 3")
        check("NCSH_Z_MAX can change", sh.send("NCSH_Z_MAX=300; z add /e; z count"), "currently: 4")
        check("a builtin that can't write keeps the shell", sh.send("help > /dev/full; echo still $?"), "still 1")

        def typed_to(line, keys):
            sh.drain()
            os.write(sh.fd, line.encode() + b"\r")
            time.sleep(0.3)
            sh.drain()
            os.write(sh.fd, keys)
            return sh.read_until(lambda t: PROMPT in t, 3)

        check("read -s doesn't show what's typed", typed_to("read -s x", b"hidden\r"), PROMPT, absent=("hidden",))
        check("read -s", sh.send("echo \"got $x\""), "got hidden")
        check("read -n 1 doesn't wait for Enter", typed_to("read -n 1 x; echo \"got [$x]\"", b"q"), "got [q]")
        check("read -d", typed_to("read -d ';' x; echo \"got [$x]\"", b"a b;"), "got [a b]")
        check("Ctrl-D in read -n", typed_to("read -n 5 x; echo \"got [$x] $?\"", b"ab\x04"), "got [ab] 1")
        check("read -t at a terminal", typed_to("read -t 0.5 x; echo \"got $?\"", b""), "got 142")
        check("Ctrl-C in read -s", typed_to("read -s x", b"\x03") + sh.send("echo $?; stty -a | grep -o ' -echo '"), "130",
              absent=(" -echo \r",))

        check("ncsh -ic", sh.send(f"{NCSH} -ic 'echo $-; sleep 0.1 | cat; echo in $?'; echo out $?"), "hi", "mBc", "in 0",
              "out 0")
        check("the terminal after ncsh -ic", sh.send("cat < /dev/tty & sleep 0.3; kill %1; echo back"), "back")

        out = sh.send("echo $(case a in", wait_for=CONTINUATION)
        out += sh.send("a) echo hit;; # it's )", wait_for=CONTINUATION)
        check("continuation of a case in $( )", out + sh.send("esac)"), "hit")
        out = sh.send("a=(1 # one )", wait_for=CONTINUATION)
        check("continuation of an array with a comment", out + sh.send("2); echo ${#a[@]}"), "2")
    finally:
        sh.close()
        shutil.rmtree(home, ignore_errors=True)

    # a signal that ends a script in read -s: the terminal shows what's typed again
    pid, fd = pty.fork()
    if pid == 0:
        signal.signal(signal.SIGINT, signal.SIG_DFL)  # ignored when the tests run in the background: it would stay so
        os.execv(NCSH, ["ncsh", "-c", "read -s x"])
    end = time.time() + 5
    while (during := termios.tcgetattr(fd)[3] & termios.ECHO) and time.time() < end:
        time.sleep(0.02)
    os.kill(pid, signal.SIGINT)
    while not (ended := os.waitpid(pid, os.WNOHANG))[0] and time.time() < end:
        time.sleep(0.02)
    if not ended[0]:
        os.kill(pid, signal.SIGKILL)
        ended = os.waitpid(pid, 0)
    status = ended[1]
    after = termios.tcgetattr(fd)[3] & termios.ECHO
    os.close(fd)
    check("read -s in a script that's interrupted", f"{bool(during)} {bool(after)} {os.WTERMSIG(status)}", "False True 2")


def job_tests():
    """Jobs, traps and history of what's typed over several lines, at a terminal."""
    home = tempfile.mkdtemp(prefix="ncsh-jobs-")
    history = os.path.join(home, ".config", "ncsh", "ncsh_history")

    def typed(*lines):
        for line in lines[:-1]:
            sh.send(line, wait_for=CONTINUATION)
        out = sh.send(lines[-1])
        with open(history) as f:
            return out, f.read().splitlines()[-1]

    def stopped(command):
        sh.drain()
        os.write(sh.fd, command + b"\r")
        time.sleep(0.4)
        sh.key(26)

    def ended():
        end = time.time() + 3
        while time.time() < end:
            if os.waitpid(sh.pid, os.WNOHANG)[0]:
                sh.ended = True
                return "ended"
            sh._read(0.05)
        return "running"

    sh = Shell(home)
    try:
        for name, lines, joined, output in (
            ("a function", ("f()", "{", "echo in f", "}; f"), "f() { echo in f; }; f", "in f"),
            ("case", ("case b in", "a)", "echo A;;", "(b|c)", "echo B", ";;", "esac"),
             "case b in a) echo A;; (b|c) echo B; ;; esac", "B"),
            ("comments", ("for i in 1 2 # two", "do # body", "# nothing", "echo \"i#$i\" # last", "done"),
             'for i in 1 2; do echo "i#$i"; done', "i#2"),
            ("an array", ("a=(1", "2 # two", "3); echo ${#a[@]}"), "a=(1 2 3); echo ${#a[@]}", "3"),
            ("a command substitution", ("echo $(echo x", "echo y)"), "echo $(echo x; echo y)", "x y"),
            ("a subshell", ("(echo p", "echo q", ")"), "(echo p; echo q; )", "q"),
        ):
            out, last = typed(*lines)
            check(f"{name} over several lines runs", out, "\n" + output + "\n")
            check(f"{name} over several lines in the history", repr(last), repr(joined))
            check(f"{name} from the history runs", sh.send(last), "\n" + output + "\n", absent=("syntax error",))

        sh.send("alias ls='ls -d /' b='echo no'")
        check("aliases aren't for case patterns", sh.send("case ls in b) ls;; ls) ls;; esac; case b in (x|b) echo yes; esac"),
              "\n/\n", "\nyes\n")
        check("aliases after a case", sh.send("case x in x) case y in y) :;; esac;; esac; ls"), "\n/\n")

        check("a trap interrupts wait", sh.send("trap 'echo usr' USR1; sleep 1 & (sleep 0.1; kill -USR1 $$) & wait; echo $?"),
              "usr\n138\n")
        sh.send("trap - USR1; wait")

        lost = []
        for i in range(25):
            sh.drain(0.05)
            os.write(sh.fd, b"while true; do /bin/true; done\r")
            time.sleep(0.12 + i * 0.003)
            os.write(sh.fd, b"\x03")
            if PROMPT not in sh.read_until(lambda t: t.endswith(PROMPT), 0.6, quiet=0.05)[-4:]:
                lost.append(i)
                sh.key(3)
                sh.key(3)
        check("one Ctrl-C ends a loop of short programs", str(lost), "[]")
        check("a program that handles Ctrl-C doesn't end the loop", sh.send(
            "for i in 1 2; do sh -c 'trap \"exit 0\" INT; kill -INT 0; sleep 1'; echo loop $i; done"), "loop 1", "loop 2")

        stopped(b"sleep 30")
        check("exit with a stopped job", sh.send("exit"), "There are stopped jobs.", PROMPT)
        check("the shell goes on", sh.send("echo on"), "\non\n")
        check("it's said again after another command", sh.send("exit"), "There are stopped jobs.")
        check("Ctrl-D after it", sh.key(4, wait_for="exit") + ended(), "ended")
    finally:
        sh.close()

    sh = Shell(home)
    stopped(b"sleep 30")
    check("Ctrl-D with a stopped job", sh.key(4), "There are stopped jobs.", PROMPT)
    sh.drain()
    os.write(sh.fd, b"exit\r")
    check("exit after it", ended(), "ended")

    for name, end in (("SIGHUP", lambda: os.kill(sh.pid, signal.SIGHUP)), ("closing the terminal", lambda: os.close(sh.fd))):
        sh = Shell(home)
        sh.send(f"trap 'echo bye > {home}/bye' EXIT")
        end()
        time.sleep(0.4)
        check(f"EXIT trap after {name}", str(os.path.exists(f"{home}/bye")), "True")
        shutil.rmtree(f"{home}/bye", ignore_errors=True)
        if os.path.exists(f"{home}/bye"):
            os.remove(f"{home}/bye")
        if name != "SIGHUP":
            sh.fd = os.open("/dev/null", os.O_RDWR)
        sh.close()
    shutil.rmtree(home, ignore_errors=True)


def login_tests():
    """What a login shell needs at the prompt: PS1, PS2, select, fc."""
    home = tempfile.mkdtemp(prefix="ncsh-login-")
    os.mkdir(os.path.join(home, "sub"))
    sh = Shell(home)

    def last_line(text):
        return text[text.rfind("\n") + 1:]

    try:
        # the prompt
        out = sh.send("PS1='<\\w|\\$>$ '", wait_for=">$ ")
        check("PS1", last_line(out), "<~|$>$ " if os.geteuid() else "<~|#>$ ")
        check("the directory in PS1", last_line(sh.send("cd sub", wait_for=">$ ")), "<~/sub|")
        sh.send("cd ..; PS1='[$?]$ '", wait_for="]$ ")
        check("$? in PS1", last_line(sh.send("(exit 7)", wait_for="]$ ")), "[7]$ ")
        check("$? after PS1", sh.send("echo s$?", wait_for="]$ "), "\ns7\n")
        sh.send("PS1='[$(false; echo sub)]$ '", wait_for="]$ ")
        check("a command in PS1", last_line(sh.send("(exit 3)", wait_for="]$ ")), "[sub]$ ")
        check("$? after a command in PS1", sh.send("echo s$?", wait_for="]$ "), "\ns3\n")
        out = sh.send("PS1='\\[\\e]0;title\\a\\]top \\#\\n\\[\\e[32m\\]>\\[\\e[0m\\]$ '", wait_for=">$ ")
        check("PS1 with two lines and a title", sh.out, "\x1b]0;title\x07", "\x1b[32m>\x1b[0m$ ")
        check("the first line of PS1", out[out.find("\n"):], "top ", absent=("\\[", "\\]"))
        sh.drain()
        start = len(sh.out)
        os.write(sh.fd, b"ec")
        time.sleep(0.2)
        os.write(sh.fd, b"ho typed")
        sh.drain()
        check("the first line of PS1 isn't drawn again", sh.out[start:], "typed", absent=("top", "title"))
        check("typing at PS1", sh.send("", wait_for=">$ "), "\ntyped\n")
        sh.send("PS2='more \\$ '", wait_for=">$ ")
        check("PS2", sh.send("if true", wait_for="more"), "more $ " if os.geteuid() else "more # ")
        check("after PS2", sh.send("then echo joined; fi", wait_for=">$ "), "\njoined\n")
        check("the built-in prompt without PS1", sh.send("unset PS1 PS2"), PROMPT)

        # select
        out = sh.send("select x in red green; do echo \"got $x\"; break; done", wait_for="#? ")
        check("the menu of select", out, "1) red\n2) green\n#? ")
        check("select", sh.send("2"), "got green")
        sh.send("select x in red green; do echo no; done", wait_for="#? ")
        check("Ctrl-C ends select", sh.key(3) + sh.send("echo $?"), "130", absent=("no\n",))
        sh.send("select x in red green; do echo no; done", wait_for="#? ")
        check("Ctrl-D ends select", sh.key(4) + sh.send("echo s$?"), "s1")

        # fc
        sh.send("echo first")
        sh.send("echo second")
        check("fc -l", sh.send("fc -l -2"), "\t echo first\n", "\t echo second\n", absent=("fc -l -2\n\n",))
        check("fc -ln with the start of a command", sh.send("fc -ln 'echo fir' 'echo fir'"), "\n\t echo first\n",
              absent=("\t echo second",))
        check("fc -s", sh.send("fc -s first=third 'echo first'"), "\necho third\nthird\n")
        check("fc -s runs the last command", sh.send("fc -s"), "\necho third\nthird\n")
        check("fc isn't in the history", sh.send("fc -s"), "\necho third\nthird\n")
        check("fc with an editor", sh.send("fc -e 'sed -i s/third/edited/'"), "\necho edited\nedited\n")
        check("fc with an editor that fails", sh.send("fc -e false; echo s$?"), "\ns1\n", absent=("\nedited",))
        with open(os.path.join(home, ".config/ncsh/ncsh_history")) as f:
            check("the command that fc ran is in the history file", f.read(), "\necho edited\n")

    finally:
        sh.close()
        shutil.rmtree(home, ignore_errors=True)


def shell_tests():
    """The directory stack, autocd, logout and suspend at the prompt."""
    home = tempfile.mkdtemp(prefix="ncsh-shells-")
    os.mkdir(os.path.join(home, "sub"))
    sh = Shell(home)
    try:
        check("pushd", sh.send("pushd sub"), "\n~/sub ~\n")
        check("popd", sh.send("popd"), "\n~\n")
        check("a directory isn't a command", sh.send("sub; pwd"), home + "\n", absent=("/sub\n",))
        check("autocd", sh.send("shopt -s autocd") + sh.send("sub") + sh.send("pwd"), "cd -- sub\n", home + "/sub\n")
        check("a command that isn't a directory", sh.send("no_such_command"), "not found")

        check("exec of a program that isn't there", sh.send("exec /no/such/program") + sh.send("echo alive"), "alive")
        check("logout of a shell that isn't a login shell", sh.send("logout"), "not login shell")

        # suspend, and a login shell
        sh.send("cd ~")
        check("a shell in the shell", sh.send(NCSH + " -l") + sh.send("shopt login_shell"), "on\n")
        check("a login shell isn't suspended", sh.send("suspend"), "cannot suspend")
        check("logout", sh.send("logout") + sh.send("shopt login_shell"), "off\n")
        sh.send(NCSH)
        sh.send("inner=yes")
        check("suspend", sh.send("suspend"), "Stopped")
        check("the shell that started it", sh.send("echo \"[$inner]\""), "\n[]\n")
        sh.send("fg", timeout=2)
        check("fg of a suspended shell", sh.send("echo \"[$inner]\""), "\n[yes]\n")
        check("it has the terminal", sh.send("sleep 0.1; echo ran"), "\nran\n")
        sh.send("exit")
        check("wait -n", sh.send("(sleep 0.1; exit 3) & sleep 5 & wait -n; echo s$?; kill %%"), "s3\n")
    finally:
        sh.close()
        shutil.rmtree(home, ignore_errors=True)


def main():
    home = tempfile.mkdtemp(prefix="ncsh-interactive-")
    os.makedirs(os.path.join(home, ".config", "ncsh"))
    with open(os.path.join(home, ".config", "ncsh", "ncshrc"), "w") as f:
        f.write(RC)
    sh = Shell(home)
    try:
        # the rc file
        check("rc alias", sh.send("ll"), "ll")
        check("rc export", sh.send("echo $RC_VAR"), "from_rc")
        check("rc function", sh.send("greet you"), "hi you")
        check("rc old ALIAS line", sh.send("oldstyle"), "old style")
        check("rc old PATH+= line", sh.send("echo $PATH"), "/opt/ncsh-interactive-test")

        # aliases
        check("alias with a trailing blank", sh.send("sudo2 inner"), "sudo2 echo inner")
        check("alias defined at the prompt", sh.send("alias up='echo abc | tr a-z A-Z'; true"), PROMPT)
        check("alias with a pipe", sh.send("up"), "ABC")
        check("alias listing", sh.send("alias up"), "alias up='echo abc | tr a-z A-Z'")
        check("alias not in argument position", sh.send("echo up"), "up", absent=("ABC",))
        check("quoted alias name", sh.send("'up'"), "command not found")
        # like bash, the whole line is read (and its aliases expanded) before any of it runs: unalias takes effect
        # on the next line
        check("unalias takes effect on the next line", sh.send("unalias up; up"), "ABC")
        check("unalias", sh.send("up"), "command not found")
        check("alias in eval", sh.send("eval ll"), "ll")

        # continuation lines
        out = sh.send("if true", wait_for=CONTINUATION)
        out += sh.send("then echo multi", wait_for=CONTINUATION)
        check("continuation of if", out + sh.send("fi"), "multi")
        out = sh.send("echo 'open", wait_for=CONTINUATION)
        check("continuation of a quote", out + sh.send("close'"), "open\nclose")
        out = sh.send("echo piped |", wait_for=CONTINUATION)
        check("continuation after |", out + sh.send("cat"), "piped")
        out = sh.send("cat <<EOF", wait_for=CONTINUATION)
        out += sh.send("here doc", wait_for=CONTINUATION)
        check("continuation of a here-document", out + sh.send("EOF"), "here doc")
        out = sh.send("f() {", wait_for=CONTINUATION)
        out += sh.send("echo in f", wait_for=CONTINUATION)
        check("continuation of a function", out + sh.send("}; f"), "in f")
        # a command typed over several lines is one line in the history, like bash
        sh.drain()
        os.write(sh.fd, b"\x1b[A")  # up: the function above
        time.sleep(0.3)
        check("multi-line command in the history", sh.send(""), "f() { echo in f; }; f", "in f")
        out = sh.send("for i in 1 2; do", wait_for=CONTINUATION)
        out += sh.send("echo i$i", wait_for=CONTINUATION)
        out += sh.send("done")
        sh.drain()
        os.write(sh.fd, b"\x1b[A")
        time.sleep(0.3)
        check("multi-line loop in the history", sh.send(""), "for i in 1 2; do echo i$i; done", "i2")
        check("syntax error at the prompt", sh.send("fi"), "syntax error")
        check("status after a syntax error", sh.send("echo $?"), "2")

        # job control
        sh.drain()
        os.write(sh.fd, b"sleep 30\r")
        time.sleep(0.5)
        check("Ctrl-Z stops the job", sh.key(26), "[1]+  Stopped                 sleep 30")
        check("status of a stopped job", sh.send("echo $?"), "148")
        check("jobs", sh.send("jobs"), "[1]+  Stopped                 sleep 30")
        check("jobs -l", sh.send("jobs -l"), "[1]+ ")
        check("bg", sh.send("bg"), "[1]+ sleep 30 &")
        check("jobs running", sh.send("jobs"), "Running                 sleep 30 &")
        check("kill %1", sh.send("kill %1; sleep 0.2; jobs"), "Terminated              sleep 30")
        check("background job", sh.send("sleep 0.2 &"), "[1] ")
        time.sleep(0.5)
        check("Done notice", sh.send("echo after"), "[1]+  Done                    sleep 0.2")
        sh.drain()
        os.write(sh.fd, b"cat\r")
        time.sleep(0.5)
        check("Ctrl-Z on cat", sh.key(26), "Stopped")
        sh.drain()
        os.write(sh.fd, b"fg\r")
        out = sh.read_until(lambda t: "cat" in t[t.find("\n"):], 5)
        os.write(sh.fd, b"back in cat\r")
        out += sh.read_until(lambda t: t.count("back in cat") >= 2, 5)
        check("fg", out + sh.key(4), "back in cat")
        check("no jobs left", sh.send("jobs; echo none"), "none", absent=("Stopped",))
        check("disown", sh.send("sleep 5 & disown; jobs; echo empty"), "empty", absent=("Running",))
        check("kill a job by name", sh.send("sleep 7 & kill %sleep; wait; echo killed"), "killed")
        check("wait for a job", sh.send("(exit 4) & wait %1; echo $?"), "4")
        check("fg without jobs", sh.send("fg"), "no such job")

        # traps and signals at the prompt
        check("trap at the prompt", sh.send("trap 'echo trapped' USR1; kill -USR1 $$"), "trapped")
        check("trap -p", sh.send("trap -p USR1"), "trap -- 'echo trapped' SIGUSR1")
        check("Ctrl-C at the prompt keeps the shell", sh.key(3) + sh.send("echo alive"), "alive")
        sh.drain()
        os.write(sh.fd, b"sleep 30\r")
        time.sleep(0.5)
        check("Ctrl-C ends the foreground job", sh.key(3) + sh.send("echo $?"), "130")

        # the rest of the language at the prompt
        check("arrays", sh.send("a=(x 'y z'); echo ${#a[@]} \"${a[1]}\""), "2 y z")
        check("associative arrays", sh.send("declare -A m=([k]=v); echo ${m[k]}"), "v")
        check("process substitution", sh.send("cat <(echo procsub)"), "procsub")
        check("type of a function", sh.send("type greet"), "greet () { echo \"hi $1\"; }")
        check("exit status", sh.send("false; echo $?"), "1")
    finally:
        sh.close()
        shutil.rmtree(home, ignore_errors=True)
    with ThreadPoolExecutor(4) as pool:  # they spend their time waiting
        for result in [pool.submit(t) for t in (history_tests, editor_tests, completion_tests, autocompletion_tests,
                                               list_tests, tab_tests, terminal_tests, job_tests, login_tests,
                                               shell_tests)]:
            result.result()
    ctrl_c_tests()

    print(f"interactive tests: {passed} passed, {failed} failed")
    return 0 if failed == 0 else 1


if __name__ == "__main__":
    sys.exit(main())
