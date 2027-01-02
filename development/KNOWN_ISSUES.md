# Known issues

Findings from the review of the bash compatibility work (#215 to #220), December 2026. ncsh was compared with bash 5.2.
Planned features and deliberate differences are in [BASH_PARITY.md](../BASH_PARITY.md).

Check items off as they're fixed, with a regression test for each. All were reproduced, except where noted.

## 1. Hangs, crashes and lockouts

Fix these before using ncsh as a login shell.

- [x] More than about 128 environment variables hang `ncsh` and `ncsh-bash` at startup, and `unset` of many names hangs a
  running shell. The table in `env.c` had 128 slots, and looking for a slot in a full table never ended.
- [x] Ctrl-C doesn't stop loops, the rest of a `;`, `&&` or `||` list, `wait`, `read` or `mapfile`.
- [x] Ctrl-C sometimes needs a second press in a loop of very short programs (`while true; do /bin/true; done`). It goes to
  the program's process group, and is lost when that program is already exiting. Measured: 22 to 25% of the first
  presses, 18% in bash, which has the same race. Now 0 of 150: a process in the same group notes it (`watch` in `exec.c`).
  On Linux only.
- [x] Long loops ended with "ran out of memory" and killed the shell: `i=0; while ((i<3000000)); do ((i++)); done`. Each
  assignment copied its value into the 16 MB shell arena, old values were never freed. `set --` in a loop did the same.
  See [VARIABLE_MEMORY_DESIGN.md](VARIABLE_MEMORY_DESIGN.md).
- [x] A single large value did the same: `x=$(head -c 20000000 /dev/zero | tr '\0' a)`.
- [x] More than 512 variables: the script stopped with status 1 and no message.
- [x] Defining a function, trap or alias again left the old one in the shell arena. They're on the heap now.
- [x] A builtin in ncshrc that can't write its output crashes ncsh before the first prompt: `help > /dev/full`. The
  `longjmp` for it is gone, the builtin fails with status 1.
- [x] `-l`, `-i`, `-s`, `-lc`, `-ic`, `-ec` and `-x` were rejected as invalid options.

- [x] `[[ ( ( ( ...` nested very deeply crashed, other commands had a limit of 200 levels that bash doesn't have. The limit
  is the size of the stack now (`stack.h`).
- [ ] Ctrl-C doesn't stop a redirection that waits for the other end of a named pipe: `mkfifo p; echo x > p`, or
  `read x < p`. The prompt is back when another process opens the pipe, bash returns at once. The handlers of the shell
  use `SA_RESTART` (`signals.h`, `exec_trap.c`), so `open` starts again. Writing to a full pipe and reading do stop.

## 2. Wrong results without an error

- [x] `x=$*` and `x=$@` join the parameters without a separator (`wb_to_str` drops `M_SOFT_BREAK`). Also `case $* in`.
- [x] `[[ x =~ regex ]]` loses backslashes: `[[ 1x2 =~ ^[0-9]+\.[0-9]+$ ]]` matches. Quoted parts are treated as regex.
- [x] `[[ $((n++)) -lt 5 ]]` expands its left side twice (`cond_primary`), so side effects happen twice.
- [x] `NAME=value` before a function, `command`, `eval` or `exec` doesn't reach the programs they run (`exec_command`).
- [x] `export X; X=1` doesn't export `X`. `export -n X` leaves it exported. `Var` needs an exported flag.
- [x] `declare` accepts `-i -l -u -n -f -F` and ignores them. `declare -F nope` succeeds, `local -n` doesn't write to its
  target.
- [x] `x="1 2"; a=($x [5]=foo)` lost `[5]=foo`.
- [x] `local a+=(9)` in a function changed the caller's array, and `a=9 cmd` changed element 0 of `a` for good.
  `local x+=b` appended to the caller's value, bash starts from nothing.
- [x] `${x/a/$((x=1))}`, `${x:$((x=1))}` and the other operators used the value `x` got during the expansion.
- [x] `x+=2 cmd` runs `cmd` with `x=2`: the `+=` of a prefix assignment is ignored (`exec_simple`).
- [x] `export X=a; f() { local X; echo "$X"; }` prints `a`, bash nothing: an unset local falls back to the environment.
- [x] `set --` in a file sourced with arguments (`. file x`) doesn't change the caller's parameters, in bash it does.
- [x] `z DIR` doesn't update `$PWD` and `$OLDPWD`, so `rm "$PWD"/*.o` uses the old directory.
- [x] `echo -e`, `-E` and `-ne` print the option.
- [x] `${#x}` and `${x:1:1}` count bytes, not characters: `é` has length 2.
- [x] `$(printf 'a\0b')` keeps the NUL byte.
- [ ] `shift x` returns 2, bash 1. The message is the same.

## 3. Valid scripts that fail

- [x] `set -euo pipefail`: `-o` only works as an argument of its own.
- [x] `read -rp`, `-rs`: options can't be combined. `-d`, `-n`, `-t` and `-s` are missing, so
  `find -print0 | while IFS= read -r -d '' f` reads nothing.
- [x] `$( )` and `a=( )` with an apostrophe in a comment, and `$(case a in a) echo hi;; esac)`. One scanner finds
  the end of these now, for the lexer and the word expansion (`scan.c`).
- [x] `exec 3< <(cmd)`: the pipe is closed when `exec` ends.

## 4. Jobs and traps

- [x] `wait $pid` returns 127 when the job finished before an earlier command ran: `jobs_notify` in `exec_run` forgets it.
- [x] `wait` returns early with more than 100 background jobs: `jobs_add` fails and `exec_background` ignores it.
- [x] `( ... ) & kill $!` leaves the commands running, `$!` is a process that only waits for the subshell.
- [x] `trap ... EXIT` doesn't run when a signal ends a script (Ctrl-C, `SIGTERM`, `SIGHUP`).
- [x] A signal with a trap doesn't interrupt `wait`: bash returns 128+N at once. (from the code review, not rerun)
- [x] Background jobs ignore a signal that the parent shell has a trap for (`exec_traps_child`).
- [x] In scripts, Ctrl-C ended background jobs. Like in bash, they ignore `SIGINT` and `SIGQUIT` without job control.
- [x] `exit` with stopped jobs exits without the "There are stopped jobs." warning.
- [ ] `trap | cat` and `$(trap)` print nothing: a subshell forgets the traps before `trap` can print them. Bash prints
  those of its parent, scripts use it to save and restore traps (`old=$(trap)`).

## 5. History and ncshrc

- [x] The history of other sessions was lost: `cleanup` rewrote the file from what this shell loaded, over what other
  `ncsh` and `ncsh-bash` sessions added. Commands are appended as they're run now, `history clean` and `history rm`
  change the lines that are in the file (`src/io/history.c`).
- [x] Nothing was saved when the terminal was closed (`SIGHUP`).
- [x] `history_join_lines` saves commands that don't run: a newline after `f()` or a `case` pattern becomes `;`, and lines
  after a `#` comment are joined to it. (from the code review, not rerun)
- [x] `PATH+=":$HOME/bin"` in ncshrc added a broken entry: `rc_translate_line` quoted everything after `PATH+=`.
- [x] Aliases are expanded in `case` patterns: with an alias for `ls`, a function with the pattern `ls)` is a syntax error.
  (from the code review, not rerun)

## 6. ncsh-bash

- [x] `$?` in `PS1` was always 0: it's replaced before `${PS1@P}` is expanded in `__ncsh_bash_read`.
- [x] A trap for `INT` was replaced by `:` after a Ctrl-C.
- [x] `echo ) here-document` asked for more lines forever: `nb_needs_more_input` searched bash's error output, which has
  the command in it.
- [x] Pasted tabs completed and ran other commands, pasted newlines removed history entries (ncsh too). Commands typed
  while another one runs waited for another Enter (ncsh too). `~/.bash_history` wasn't saved when the terminal was
  closed. `&` didn't print the job.
- [x] No programmable completion (git branches, options) and no completion of variables. A copy of the user's bash
  answers the line editor (`__ncsh_bash_complete_server`), `nb_split_command` splits the line like bash does.
- [x] Tab accepted ghost text first, so it hid completions. Right, End and Ctrl-Right accept it now, also in ncsh, where
  Tab completes commands, paths and variables (`src/io/complete.c`, shared with ncsh-bash).
- [x] Several completions were only shown one by one. They're in a list below the line now (`bestlineCompleteLine`).
- [x] The list had one column when one of the names is very long: when the list has to scroll because of a few long
  names, those are cut (`ListColumns`).
- [x] A stopped job that `kill` ended sometimes had no `Terminated` line: it runs again for a moment, and the loop then
  forgot that it was stopped (`__ncsh_bash_report_jobs`).
- [x] `$_` was the last argument of the loop's own commands. It's saved in the same `eval` as the command
  (`__ncsh_bash_save`).
- [x] A job that ended before the next prompt had no `Done` line (`__ncsh_bash_report_jobs`). Bash 5.1 and newer only
  keep the status of jobs that ran in the background, `wait` tells which ones did.
- [x] Before bash 5.1 a job that `fg` ended had a `Done` line, and of several short jobs on one line only the last had
  one. A function `fg` remembers the job, and a job's text with an `&` after it in the command ran in the background.
- [x] `sleep 1 & wait` had no lines about the job before bash 5.3: bash forgets it in `wait`, before the loop can look.
  A function `wait` waits with `wait -n`, which prints them. It's bash's own `wait` outside of the loop.
- [x] `$_` kept its earlier value when Ctrl-C or Ctrl-Z ended a command. It's worked out from the text of the job
  (`__ncsh_bash_interrupted_arg`).
- [x] A job that Ctrl-Z stopped in a function had two `Stopped` lines.
- [ ] `sleep 1 & wait` has no lines about the job in bash 4.4: a signal doesn't end `wait` in a function there.
- [ ] Before bash 5.1, several short jobs that a function or a loop starts: only the last one has a `Done` line.
- [ ] `$_` after Ctrl-C keeps its earlier value for commands that can't be expanded a second time, like those with
  `$( )`, and when no program was running (`while :; do :; done`).

## 7. Missing for a login shell

- [x] Login shells (`-ncsh`, `-l`): read `/etc/profile` and `~/.profile`
- [x] Builtins: `umask`, `ulimit`, `getopts`, `let`, `shopt`, `hash`, `times`, `builtin`, `pushd`/`popd`/`dirs`, `fc`,
  `logout`, `suspend`; the `select` command
- [x] `wait -n`, `|&`, `{fd}>`, `export -f`, `${x@Q}` and the other `@` forms, `exec -a`, `printf '%(...)T'`, extglob
- [x] Variables: `UID`, `EUID`, `PPID`, `HOSTNAME`, `FUNCNAME`, `DIRSTACK`; `SHLVL` is incremented, `PWD` is set when the
  environment doesn't have it
- [x] Prompt: path completion with Tab, `PS1` and `PS2`
- [x] `time` was only the program: `time { ...; }`, `time a | b` and functions didn't work. `type` had no options.
- [x] `{ (a); }` was a syntax error
- [ ] `PROMPT_COMMAND`, `PS0`, `TIMEFORMAT`, `GLOBIGNORE`, `coproc`
- [ ] Programmable completion (`complete`, `compgen`), which ncsh-bash has through bash

## 8. Speed

- [ ] A command that doesn't exist is looked for in `$PATH` twice: by the shell, then again by `execvp` in
  `exec_replace`. On WSL with 60 directories of Windows in `$PATH` it takes 250 ms, bash 110 ms.

## 9. Tests

- [ ] The acceptance tests fail on WSL with the directories of Windows in `$PATH` (`lss 2> t4.txt` in `syntax.rb` takes
  longer than `SLEEP_TIME`, see above). They pass without them:
  `PATH=$(echo "$PATH" | tr : '\n' | grep -v '^/mnt/' | paste -sd:) ./acceptance_tests.sh`.

## Direction

- A rewrite in C++ wouldn't help much. Rust would remove the fixed limits and arena crashes, but not the differences
  from bash, which are most of this list.
- For daily use inside bash, a loadable builtin (`enable -f`) looks better than a fork of bash: bash exports the readline
  hooks that ghost text needs, and programmable completion would keep working. It could replace the `PROMPT_COMMAND`
  loop of ncsh-bash. Not prototyped, and it would have to be built for each bash version.
