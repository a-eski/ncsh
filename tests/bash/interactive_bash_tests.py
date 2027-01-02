#!/usr/bin/env python3
"""Interactive end to end tests for ncsh-bash: bash in a pseudo-terminal, with the script from `ncsh-bash init bash`.

What acceptance_tests/bash_acceptance_test_runner.rb can't do with tmux: pasted text, keys typed while a command runs,
closing the terminal. Uses a temporary HOME.

Usage: tests/bash/interactive_bash_tests.py [path to ncsh-bash] [names of tests, all without any]
"""

import fcntl
import os
import pty
import re
import shutil
import struct
import sys
import tempfile
import termios
import time
import warnings
from concurrent.futures import ThreadPoolExecutor

sys.path.insert(0, os.path.join(os.path.dirname(os.path.abspath(__file__)), ".."))
sys.dont_write_bytecode = True
import interactive_tests as it  # noqa: E402

NCSH_BASH = os.path.realpath(sys.argv[1] if len(sys.argv) > 1 else "./bin/ncsh-bash")
PROMPT = "$ "
BASH_VERSION = tuple(int(n) for n in os.popen("bash -c 'echo ${BASH_VERSINFO[@]:0:2}'").read().split())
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
        out = self.send(line, wait_for=PROMPT, timeout=5)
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


def completion_list(sh, home):
    it.list_files(home)
    it.list_checks("ncsh-bash", sh, PROMPT)


def tab(sh, home):
    it.list_files(home)
    it.tab_checks("ncsh-bash", sh, PROMPT)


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


def finished_jobs(sh, _):
    def lines(line, *expected):
        """The lines about jobs, without the process ids. Waits for another prompt when some are missing."""
        out = sh.output(line)
        if out.count("\n") < len(expected):
            out += sh.output("")
        out = "".join(re.sub(r"^(\[\d+\]) \d+$", r"\1 PID", row).rstrip() + "\n" for row in out.splitlines())
        check(f"jobs of: {line}", repr(re.sub("  +", "  ", out)), repr("".join(e + "\n" for e in expected)))

    lines("true & sleep 0.2", "[1] PID", "[1]+  Done  true")
    lines("(sleep 0.1; exit 1) & sleep 0.2 & sleep 0.5", "[1] PID", "[2] PID",
          "[1]-  Exit 1  ( sleep 0.1; exit 1 )", "[2]+  Done  sleep 0.2")
    lines("echo x | (exit 4) & sleep 0.2", "[1] PID", "[1]+  Exit 4  echo x | ( exit 4 )")
    # a path: for a name, Ubuntu's command_not_found_handle runs a program that can take longer
    lines("/no/such/program 2>/dev/null & sleep 0.2", "[1] PID", "[1]+  Exit 127  /no/such/program 2> /dev/null")
    lines("sleep 0.2 & sleep 0.5", "[1] PID", "[1]+  Done  sleep 0.2")
    lines("sleep 0.4 &", "[1] PID")
    lines("sleep 0.6", "[1]+  Done  sleep 0.4")  # finished while another command ran
    lines("sleep 0.3 | true & sleep 0.1", "[1] PID")  # its last process ended, the job didn't
    lines("sleep 0.4", "[1]+  Done  sleep 0.3 | true")
    lines("/bin/true; ls /dev/null | cat; (exit 3)", "/dev/null")
    lines("sleep 5 & /bin/true", "[1] PID")
    lines("/bin/false; /bin/true")  # with a job in the background
    lines("kill $!; sleep 0.2", "[1]+  Terminated  sleep 5")
    for fg in ("fg", "fg %1", "%1", "%%"):
        lines("sleep 0.5 &", "[1] PID")
        lines(fg, "sleep 0.5")
        lines("true")
    out = sh.output("true & false & (exit 2) & /bin/true; sleep 0.2")
    check("several short jobs on a line", re.sub(r"\][-+ ] +(\w+( \d)?) +", r"] \1 ", re.sub(r"\] \d+", "]", out)),
          "[1]\n[2]\n[3]\n[1] Done true\n[2] Exit 1 false\n[3] Exit 2 ( exit 2 )\n")
    # bash 5.3 forgets jobs that ended in the foreground
    lines("sleep 0.3 & fg", "sleep 0.3", *(["[1] PID"] if BASH_VERSION < (5, 3) else []))
    lines("IFS=:0; sleep 0.1 & sleep 0.3", "[1] PID", "[1]+  Done  sleep 0.1")
    lines("unset IFS; set -u; sleep 0.1 & sleep 0.3", "[1] PID", "[1]+  Done  sleep 0.1")
    lines("set +u")

    def stop(line):
        sh.drain()
        os.write(sh.fd, line + b"\r")
        time.sleep(0.3)
        out = sh.key(26, wait_for="Stopped")
        check(f"stopped: {line}", str(out.count("Stopped")), "1")
        sh.drain()

    def killed_stopped(command):
        # bash sometimes prints - for the only job, when it was stopped before
        out = re.sub(r"^\[1\][-+] +Terminated +", "[1] Terminated ", sh.output("kill %1; sleep 0.2"))
        check(f"kill of a stopped job: {command}", out.rstrip(), f"[1] Terminated {command}")

    stop(b"sleep 2.5")
    lines("/bin/true")
    stop(b"fg")
    lines("bg", "[1]+ sleep 2.5 &")
    lines("sleep 2.2", "[1]+  Done  sleep 2.5")
    stop(b"sleep 9")
    killed_stopped("sleep 9")
    stop(b"f() { /bin/sleep 9 | cat; }; f")  # in a function
    check("the end of it", str(sh.output("kill %1; sleep 0.2").count("Terminated ")), "1")
    # runs again without bg or fg. kill of a stopped job does that for a moment too, before the job ends
    sh.drain()
    os.write(sh.fd, b"sleep 8\r")
    time.sleep(0.4)
    sh.key(26)
    sh.output("kill -CONT %1")
    killed_stopped("sleep 8")
    stop(b"sleep 9")
    sh.drain()
    os.write(sh.fd, b"fg\r")
    time.sleep(0.3)
    out = sh.key(3, wait_for="^C")
    out += sh.output("")
    check("Ctrl-C after fg", out, "^C", absent=("Interrupt", "[1]"))
    lines("cat & sleep 0.2", "[1] PID", "[1]+  Stopped  cat")
    lines("/bin/true")
    lines("kill -9 $!; sleep 0.2", "[1]+  Killed  cat")
    lines("{ sleep 0.4; read -r x; } &", "[1] PID")
    lines("sleep 0.6", "[1]+  Stopped  { sleep 0.4; read -r x; }")
    lines("kill -9 $!; sleep 0.2", "[1]+  Killed  { sleep 0.4; read -r x; }")
    lines("[[ abc =~ b ]]; true & sleep 0.2; echo $? ${BASH_REMATCH[0]}", "0 b", "[1] PID", "[1]+  Done  true")


def waited_jobs(sh, _):
    """What wait prints about the jobs it waits for, like at bash's own prompt."""
    def lines(line, *expected):
        out = sh.output(line)
        if BASH_VERSION < (5, 0):  # only the process ids are printed, and not for jobs that ended before wait
            out = "".join(row + "\n" for row in out.splitlines() if not row.startswith("["))
            expected = [e for e in expected if not e.startswith("[")]
        out = "".join(re.sub(r"^(\[\d+\]) \d+$", r"\1 PID", row).rstrip() + "\n" for row in out.splitlines())
        check(f"jobs of: {line}", repr(re.sub("  +", "  ", out)), repr("".join(e + "\n" for e in expected)))

    lines("sleep 0.2 & wait", "[1] PID", "[1]+  Done  sleep 0.2")
    lines("(exit 6) & sleep 0.2; wait $!; echo $?", "[1] PID", "[1]+  Exit 6  ( exit 6 )", "6")
    lines("sleep 0.1 & sleep 0.3 & wait; echo $?", "[1] PID", "[2] PID", "[1]-  Done  sleep 0.1",
          "[2]+  Done  sleep 0.3", "0")
    lines("(sleep 0.2; exit 3) & wait %1; echo $?", "[1] PID", "[1]+  Exit 3  ( sleep 0.2; exit 3 )", "3")
    lines("sleep 0.5 & sleep 0.1 & wait -n; echo r", "[1] PID", "[2] PID", "[2]+  Done  sleep 0.1", "r")
    lines("wait; echo r", "[1]+  Done  sleep 0.5", "r")
    lines("sleep 0.3 &", "[1] PID")
    lines("wait $!; echo $?", "[1]+  Done  sleep 0.3", "0")
    lines("wait; echo $?", "0")
    lines("sleep 5 & kill $!; wait $!; echo $?", "[1] PID", "[1]+  Terminated  sleep 5", "143")
    check("wait of a process that isn't a job", sh.output("wait 1; echo $?"), "wait: pid 1 is not a child", "127\n")
    check("wait in a subshell", sh.output("(true & wait; echo sub)"), "sub\n", absent=("[1]",))
    check("a trap interrupts wait",
          sh.output("trap 'echo usr' USR1; sleep 1 & (sleep 0.2; kill -USR1 $$) & wait; echo $?; trap - USR1"),
          "usr\n138\n")
    # when the trap interrupts wait as the other job ends, bash can list that job as running forever
    sh.output("disown -a")
    sh.drain()
    os.write(sh.fd, b"sleep 3 & wait\r")
    time.sleep(0.3)
    sh.key(3, wait_for=PROMPT)
    check("Ctrl-C ends wait, not the job", sh.output("echo $?; jobs -r"), "130\n", "sleep 3")
    lines("sleep 3", "[1]+  Done  sleep 3")
    lines("set -u; sleep 0.1 & wait; set +u", "[1] PID", "[1]+  Done  sleep 0.1")
    sh.send("NCSH_BASH_DISABLE=1", wait_for=PROMPT)
    check("wait in bash's line editor", sh.output("sleep 0.2 & wait; echo $?"), "Done", "\n0\n")


def last_argument(sh, _):
    def last(line, expected):
        sh.output(line)
        check(f"$_ after {line}", sh.output('echo "<$_>"'), f"<{expected}>\n")

    last("echo a b", "b")
    last("f() { echo x; }; f 1 2", "2")
    last("x=1", "")
    last("for i in 1 2; do :; done", ":")
    last("true 'two words' # comment", "two words")
    last("cat <<EOF\necho\nEOF", "cat")
    for key, name in ((3, "Ctrl-C"), (26, "Ctrl-Z")):
        sh.drain()
        os.write(sh.fd, b"sleep 9 8\r")
        time.sleep(0.3)
        sh.key(key, wait_for=PROMPT)
        check(f"$_ after {name}", sh.output('echo "<$_>"'), "<8>\n")
        sh.output("two='a b'")
        sh.drain()
        os.write(sh.fd, b'for i in 1 2; do /bin/sleep 9 "${i}" "$two" 2>/dev/null; done\r' if key == 26 else
                 b'x=1 sleep 9 "$two" # comment\r')
        time.sleep(0.3)
        sh.key(key, wait_for=PROMPT)
        check(f"$_ after {name} in other commands", sh.output('echo "<$_>"'), "<a b>\n" if key == 3 else "<")
    sh.output("kill -9 %1")
    sh.output("/bin/true")
    sh.output("echo kept")
    sh.output("")
    check("$_ after an empty line", sh.output("echo $_"), "kept\n")
    sh.output("echo kept")
    sh.output("echo )")
    check("$_ after a syntax error", sh.output("echo $_"), "kept\n")
    check("$? after a syntax error", sh.output("echo )\necho $?"), "\n2\n" if BASH_VERSION >= (5, 0) else "\n1\n")
    sh.output("PS1='<$_>$ '")
    check("$_ in the prompt", sh.send("echo in prompt", wait_for=PROMPT), "\n<prompt>$ ")
    check("$? stays", sh.output("(exit 5)\necho $? $?"), "5 5\n")


def syntax_errors(sh, _):
    sh.drain()
    os.write(sh.fd, b"cat <<EOF\rtext\r")
    time.sleep(0.2)
    out = sh.key(4, wait_for=PROMPT)  # Ctrl-D
    check("an unfinished here-document", out[out.find("bash:"):], "\ntext\n", absent=("ncsh_bash",))
    check("the command after it", sh.output("echo $?"), "0\n")
    check("a syntax error with here-document in it", sh.output("echo ) here-document"), "syntax error")
    check("the next command", sh.output("echo fine"), "fine\n")


# completion functions like those of programs, so that the tests don't need any installed
COMPLETIONS = r"""
_vcs() {
    calls=$((calls + 1))
    local cur=${COMP_WORDS[COMP_CWORD]}
    case ${COMP_WORDS[1]} in
        checkout) COMPREPLY=($(compgen -W 'main feature/one feature/two' -- "$cur") $(compgen -W 'main' -- "$cur")) ;;
        commit) COMPREPLY=($(compgen -W '--amend --all' -- "$cur")) ;;
        nospace) compopt -o nospace; COMPREPLY=('key=') ;;
        files) compopt -o filenames; mapfile -t COMPREPLY < <(compgen -f -- "${cur//\\/}") ;;
        args) COMPREPLY=("args:$#:$1:$2:$3:$COMP_CWORD:${#COMP_WORDS[@]}:$COMP_LINE:$COMP_POINT") ;;
        slow) command sleep 30; COMPREPLY=(never) ;;
        wait) command sleep 0.5; COMPREPLY=(waited) ;;
        noisy) echo noise; echo noise >&2; read -r x; COMPREPLY=(quiet) ;;
        nothing) COMPREPLY=() ;;
        *) COMPREPLY=($(compgen -W 'checkout commit' -- "$cur")) ;;
    esac
}
complete -F _vcs vcs
complete -W 'alpha beta' words
complete -o default -F _vcs filesafter
complete -C 'printf "%s\n" from-command #' runs
_load() { loads=$((loads + 1)); [[ $1 == lazy ]] || return 1; complete -W 'loaded' lazy; return 124; }
complete -o default -D -F _load
vcs() { echo "vcs[$*]"; }; words() { echo "words[$*]"; }; runs() { echo "runs[$*]"; }; lazy() { echo "lazy[$*]"; }
filesafter() { echo "filesafter[$*]"; }; other() { echo "other[$*]"; }
alias v=vcs
MY_UNIQUE_VAR=value
"""


def completion(sh, home):
    with open(os.path.join(home, "a file"), "w"):
        pass

    def tab(line, tabs=1):
        sh.drain()
        # enter keeps what more tabs choose from the list
        os.write(sh.fd, line.encode() + b"\t" * tabs + (b"\r" if tabs > 1 else b""))
        time.sleep(0.25)
        out = sh.send("", wait_for=PROMPT, timeout=2)
        return out[out.find("\n"):]

    check("completion function", tab("vcs comm"), "\nvcs[commit]\n")
    check("common part of options", tab("vcs commit --"), "\nvcs[commit --a]\n")
    check("option", tab("vcs commit --am"), "\nvcs[commit --amend]\n")
    check("common part of branches", tab("vcs checkout f"), "\nvcs[checkout feature/]\n")
    check("tab again for the first one", tab("vcs checkout f", 2), "\nvcs[checkout feature/one]\n")
    check("duplicates are removed", tab("vcs checkout m"), "\nvcs[checkout main]\n")
    check("in a pipeline", tab("true && vcs checkout m"), "\nvcs[checkout main]\n")
    check("in a command substitution", tab("echo $(vcs checkout m") + sh.send(")", wait_for=PROMPT),
          "\nvcs[checkout main]\n")
    check("an alias of the command", tab("v comm"), "\nvcs[commit]\n")
    check("compopt -o nospace", tab("vcs nospace k") + tab("vcs nospace kx\x7f"), "\nvcs[nospace key=]\n")
    check("compopt -o filenames escapes", tab("vcs files a\\ f"), "\nvcs[files a file]\n")
    check("compopt -o filenames, a directory", tab("vcs files a_d"), "\nvcs[files a_directory/]\n")
    check("arguments and variables of the function", tab("true; vcs args x"),
          "args:3:vcs:x:args:2:3:vcs args x:10]\n")
    check("output and input of the function", tab("vcs noisy q"), "\nvcs[noisy quiet]\n", absent=("noise",))
    check("nothing to complete", tab("vcs nothing a_d"), "\nvcs[nothing a_d]\n")
    check("-o default: files", tab("filesafter nothing a_d"), "\nfilesafter[nothing a_directory/]\n")
    check("no completion for the command: files", tab("other a_d"), "\nother[a_directory/]\n")
    check("complete -W", tab("words al"), "\nwords[alpha]\n")
    check("complete -C", tab("runs f"), "\nruns[from-command]\n")

    check("completion loaded on the first tab", tab("lazy lo"), "\nlazy[loaded]\n")
    check("it stays loaded", sh.output("complete -p lazy"), "complete -W 'loaded' lazy\n")
    before = sh.output("echo $loads")
    tab("lazy lo")
    check("loaded once", sh.output("echo $loads"), before)
    check("completions run in a copy of the shell", repr(sh.output("echo calls=$calls")), "calls=\\n")

    check("variable", tab("echo $MY_UNI"), "\nvalue\n")
    check("variable in braces", tab("echo ${MY_UNI"), "\nvalue\n")
    check("variable in quotes", tab('echo "a $MY_UNI') + sh.send('"', wait_for=PROMPT), "\na value")
    check("variable set at the prompt", sh.output("NEW_AT_PROMPT=now") + tab("echo $NEW_AT"), "\nnow\n")
    check("no variables in single quotes", tab("echo '$MY_UNI") + sh.send("'", wait_for=PROMPT), "$MY_UNI")

    # a slow completion: keys wait for it, Ctrl-C ends it
    sh.drain()
    os.write(sh.fd, b"vcs wait w\t")
    time.sleep(0.2)
    os.write(sh.fd, b"XY\r")
    out = sh.read_until(lambda t: "]\n" in t, 3)
    check("keys typed while it completes", out, "\nvcs[wait waited XY]\n")
    sh.drain()
    os.write(sh.fd, b"v wait q\t")
    time.sleep(0.2)
    os.write(sh.fd, b"\recho second\recho third\recho fou")
    out = sh.read_until(lambda t: "\nthird\n" in t and t.endswith("fou"), 4)
    check("lines typed while it completes", out + sh.send("rth", wait_for=PROMPT), "\nvcs[wait waited]\n",
          "\nsecond\n", "\nthird\n", "\nfourth\n")
    sh.drain()
    os.write(sh.fd, b"vcs slow \t")
    time.sleep(0.3)
    start = time.time()
    sh.key(3, wait_for="$ ", timeout=5)
    check("Ctrl-C ends a slow completion", sh.output("echo status=$?"), "status=130\n")
    check("without waiting for it", "fast" if time.time() - start < 2 else "slow", "fast")
    check("its programs too", os.popen(f"pgrep -s {os.getsid(sh.pid)} -x sleep; echo end").read(), "end",
          absent=("\nend",))
    check("completion after it", tab("vcs comm"), "\nvcs[commit]\n")
    sh.output("set -u")
    check("with set -u", tab("vcs comm"), "\nvcs[commit]\n")
    sh.output("set +u; coproc cat")
    check("with a coproc of yours", tab("vcs comm"), "\nvcs[commit]\n", absent=("warning",))
    sh.output("kill $COPROC_PID")
    sh.drain()
    check("no processes are left", os.popen(f"pgrep -s {os.getsid(sh.pid)} -xc bash").read(), "2\n")


def z_database(sh, _):
    """NCSH_Z_MAX doesn't have to be exported."""
    sh.output("NCSH_Z_MAX=2; set -u")
    check("NCSH_Z_MAX", sh.output("z add /a; z add /b; z add /c; z count"), "currently: 2")
    check("without NCSH_Z_MAX", sh.output("unset NCSH_Z_MAX; z add /d; z count"), "currently: 3")


def main():
    warnings.simplefilter("ignore", DeprecationWarning)  # forking with threads: the child only calls exec
    tests = [(editor, ""), (history, "HISTCONTROL=ignorespace"), (prompt_status, ""), (int_trap, ""),
             (background_jobs, ""), (finished_jobs, ""), (waited_jobs, ""), (last_argument, ""),
             (finished_jobs, "PROMPT_COMMAND='/bin/true; /bin/sleep 0.05'"), (last_argument, "PROMPT_COMMAND='true pc'"),
             (waited_jobs, "PROMPT_COMMAND='true'"), (syntax_errors, ""), (completion, COMPLETIONS), (completion_list, ""), (tab, ""), (z_database, ""),
             (prompt_status, "PROMPT_COMMAND='true'")]
    only = sys.argv[2:]
    with ThreadPoolExecutor(len(tests)) as pool:  # they spend their time waiting
        for result in [pool.submit(with_shell, *t) for t in tests if not only or t[0].__name__ in only]:
            result.result()
    print(f"ncsh-bash interactive tests: {it.passed} passed, {it.failed} failed")
    return 0 if it.failed == 0 else 1


if __name__ == "__main__":
    sys.exit(main())
