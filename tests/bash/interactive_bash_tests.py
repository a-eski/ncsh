#!/usr/bin/env python3
"""Interactive end to end tests for ncsh-bash: bash in a pseudo-terminal, with the script from `ncsh-bash init bash`.

What acceptance_tests/bash_acceptance_test_runner.rb can't do with tmux: pasted text, keys typed while a command runs,
closing the terminal. Uses a temporary HOME.

Usage: tests/bash/interactive_bash_tests.py [path to ncsh-bash]
"""

import fcntl
import os
import pty
import shutil
import struct
import sys
import tempfile
import termios
import time

sys.path.insert(0, os.path.join(os.path.dirname(os.path.abspath(__file__)), ".."))
sys.dont_write_bytecode = True
import interactive_tests as it  # noqa: E402

NCSH_BASH = os.path.realpath(sys.argv[1] if len(sys.argv) > 1 else "./bin/ncsh-bash")
PROMPT = "$ "
check = it.check


class Bash(it.Shell):
    def __init__(self, home, rc=""):
        with open(os.path.join(home, "rc"), "w") as f:
            f.write(f"PS1='{PROMPT}'\nHISTFILE={home}/bash_history\n{rc}\n"
                    f'eval "$({NCSH_BASH} init bash)"\n')
        self.pid, self.fd = pty.fork()
        if self.pid == 0:
            env = {"HOME": home, "TERM": "xterm", "PATH": os.environ.get("PATH", "/usr/bin:/bin"), "LANG": "C.UTF-8",
                   "ASAN_OPTIONS": "detect_leaks=0"}
            os.chdir(home)
            os.execvpe("bash", ["bash", "--noprofile", "--rcfile", home + "/rc", "-i"], env)
        fcntl.ioctl(self.fd, termios.TIOCSWINSZ, struct.pack("HHHH", 50, 200, 0, 0))
        self.out = ""
        self.read_until(lambda text: PROMPT in text, 5)

    def output(self, line):
        """What a command prints, without the line itself and the next prompt."""
        out = self.send(line, wait_for=PROMPT)
        out = out[out.find("\n") + 1:]
        return out[:out.rfind("\n") + 1]


def with_shell(test, rc=""):
    home = tempfile.mkdtemp(prefix="ncsh-bash-interactive-")
    os.mkdir(os.path.join(home, "a_directory"))
    sh = Bash(home, rc)
    try:
        test(sh, home)
    finally:
        sh.close()
        shutil.rmtree(home, ignore_errors=True)


def editor(sh, _):
    it.editor_checks("ncsh-bash", sh, PROMPT)


def history(sh, home):
    def read(name):
        with open(os.path.join(home, name)) as f:
            return f.read()

    ncsh_history = ".config/ncsh/ncsh_history"
    sh.output("echo saved")
    check("bash's history is saved when a command runs", read("bash_history"), "echo saved\n")
    sh.output(" echo private")
    sh.drain()
    os.write(sh.fd, it.PASTE % b"echo pasted line\r")
    time.sleep(0.2)
    sh.send("", wait_for=PROMPT)
    check("a pasted line with a newline is in ncsh's history", read(ncsh_history), "\necho pasted line\n")
    os.write(sh.fd, b"sleep 5\r")
    time.sleep(0.3)
    os.close(sh.fd)  # the terminal is closed
    time.sleep(0.5)
    text = read("bash_history")
    check("bash's history after the terminal is closed", text, "\necho pasted line\nsleep 5\n",
          absent=("echo private", "saved\necho saved"))
    sh.fd = os.open("/dev/null", os.O_RDWR)


def prompt_status(sh, _):
    sh.send("PS1='<$?>$ '", wait_for=PROMPT)
    check("$? in the prompt", sh.send("(exit 7)", wait_for=PROMPT), "\n<7>$ ")
    check("$? in the prompt, after the prompt", sh.send("echo status=$?", wait_for=PROMPT), "\nstatus=7\n<0>$ ")
    sh.send("PS1='[$(echo s$?)]$ '", wait_for=PROMPT)
    check("$? in a command in the prompt", sh.send("(exit 4)", wait_for=PROMPT), "\n[s4]$ ")
    check("$? after a command in the prompt", sh.send("echo status=$?", wait_for=PROMPT), "\nstatus=4\n")
    check("Ctrl-C at the prompt", sh.key(3, wait_for=PROMPT), "[s130]$ ")


def int_trap(sh, _):
    def interrupt(line):
        sh.drain()
        os.write(sh.fd, line + b"\r")
        time.sleep(0.3)
        return sh.key(3, wait_for=PROMPT)

    sh.output("trap 'echo my trap' INT")
    for i in (1, 2):
        interrupt(b"sleep 9")  # like in bash, the trap doesn't run when Ctrl-C ends a program
        check(f"a trap for INT stays ({i})", sh.output("trap -p INT"), "trap -- 'echo my trap' SIGINT\n")
    sh.output("trap - INT")
    for i in (1, 2):
        interrupt(b"while true; do sleep 9; done")
        check(f"Ctrl-C without a trap ({i})", sh.output("echo status=$?"), "status=130\n")
    sh.output("trap 'echo my trap' INT")
    sh.send("NCSH_BASH_DISABLE=1", wait_for=PROMPT)
    check("the trap stays in bash's line editor", sh.output("trap -p INT"), "my trap")


def background_jobs(sh, _):
    out = sh.output("sleep 5 &")
    pid = sh.output("echo $!").strip()
    number = out[out.find("[") + 1:out.find("]")]
    check("number and process id of a background job", out, f"[{number}] {pid}\n")
    out = sh.output("true | sleep 6 &")
    pid = sh.output("echo $!").strip()
    check("the last process of a pipeline", out, f"] {pid}\n")
    out = sh.output("sleep 7 & sleep 8 &")
    check("two jobs on a line", repr(out), "2 lines" if out.count("\n") != 2 else "")
    check("nothing without a new job", repr(sh.output("true")), "''")
    os.write(sh.fd, b"sleep 9\r")
    time.sleep(0.3)
    sh.key(26, wait_for="Stopped")
    sh.drain()
    out = sh.output("bg")
    check("bg only prints its own line", out, "sleep 9 &\n")
    check("one line", str(out.count("\n")), "1")
    sh.output("kill $(jobs -p); wait")
    sh.output("set -u")
    check("with set -u", sh.output("sleep 5 &"), "] ")
    sh.output("kill $!")


def syntax_errors(sh, _):
    check("a syntax error with here-document in it", sh.output("echo ) here-document"), "syntax error")
    check("the next command", sh.output("echo fine"), "fine\n")


def main():
    with_shell(history, rc="HISTCONTROL=ignorespace")
    for test in (editor, prompt_status, int_trap, background_jobs, syntax_errors):
        with_shell(test)
    with_shell(prompt_status, rc="PROMPT_COMMAND='true'")
    print(f"ncsh-bash interactive tests: {it.passed} passed, {it.failed} failed")
    return 0 if it.failed == 0 else 1


if __name__ == "__main__":
    sys.exit(main())
