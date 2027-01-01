# Known issues

Findings from the review of the bash compatibility work (#215 to #220), December 2026. ncsh was compared with bash 5.2.
Planned features and deliberate differences are in [BASH_PARITY.md](../BASH_PARITY.md).

Check items off as they're fixed, with a regression test for each. All were reproduced, except where noted.

## 1. Hangs, crashes and lockouts

Fix these before using ncsh as a login shell.

- [x] More than about 128 environment variables hang `ncsh` and `ncsh-bash` at startup, and `unset` of many names hangs a
  running shell. The table in `env.c` had 128 slots, and looking for a slot in a full table never ended.
- [x] Ctrl-C doesn't stop loops, the rest of a `;`, `&&` or `||` list, `wait`, `read` or `mapfile`.
- [ ] Ctrl-C sometimes needs a second press in a loop of very short programs (`while true; do /bin/true; done`). It goes to
  the program's process group, and is lost when that program is already exiting. Measured: 25% of the first presses, 18%
  in bash, which has the same race.
- [x] Long loops ended with "ran out of memory" and killed the shell: `i=0; while ((i<3000000)); do ((i++)); done`. Each
  assignment copied its value into the 16 MB shell arena, old values were never freed. `set --` in a loop did the same.
  See [VARIABLE_MEMORY_DESIGN.md](VARIABLE_MEMORY_DESIGN.md).
- [x] A single large value did the same: `x=$(head -c 20000000 /dev/zero | tr '\0' a)`.
- [x] More than 512 variables: the script stopped with status 1 and no message.
- [ ] Defining a function, trap or alias again still leaves the old one in the shell arena (256 MB). Only a loop that
  does nothing else would notice.
- [ ] A builtin in ncshrc that can't write its output crashes ncsh before the first prompt: `help > /dev/full`. `rc_run`
  runs before `setjmp(env_jmp_buf)`. (from the code review, not rerun)
- [ ] `-l`, `-i`, `-s`, `-lc`, `-ic`, `-ec` and `-x` are rejected as invalid options.

## 2. Wrong results without an error

- [ ] `x=$*` and `x=$@` join the parameters without a separator (`wb_to_str` drops `M_SOFT_BREAK`). Also `case $* in`.
- [ ] `[[ x =~ regex ]]` loses backslashes: `[[ 1x2 =~ ^[0-9]+\.[0-9]+$ ]]` matches. Quoted parts are treated as regex.
- [ ] `[[ $((n++)) -lt 5 ]]` expands its left side twice (`cond_primary`), so side effects happen twice.
- [ ] `NAME=value` before a function, `command`, `eval` or `exec` doesn't reach the programs they run (`exec_command`).
- [ ] `export X; X=1` doesn't export `X`. `export -n X` leaves it exported. `Var` needs an exported flag.
- [ ] `declare` accepts `-i -l -u -n -f -F` and ignores them. `declare -F nope` succeeds, `local -n` doesn't write to its
  target.
- [x] `x="1 2"; a=($x [5]=foo)` lost `[5]=foo`.
- [x] `local a+=(9)` in a function changed the caller's array, and `a=9 cmd` changed element 0 of `a` for good.
  `local x+=b` appended to the caller's value, bash starts from nothing.
- [x] `${x/a/$((x=1))}`, `${x:$((x=1))}` and the other operators used the value `x` got during the expansion.
- [ ] `x+=2 cmd` runs `cmd` with `x=2`: the `+=` of a prefix assignment is ignored (`exec_simple`).
- [ ] `export X=a; f() { local X; echo "$X"; }` prints `a`, bash nothing: an unset local falls back to the environment.
- [ ] `set --` in a file sourced with arguments (`. file x`) doesn't change the caller's parameters, in bash it does.
- [ ] `z DIR` doesn't update `$PWD` and `$OLDPWD`, so `rm "$PWD"/*.o` uses the old directory.
- [ ] `echo -e`, `-E` and `-ne` print the option.
- [ ] `${#x}` and `${x:1:1}` count bytes, not characters: `é` has length 2.
- [ ] `$(printf 'a\0b')` keeps the NUL byte.

## 3. Valid scripts that fail

- [ ] `set -euo pipefail`: `-o` only works as an argument of its own.
- [ ] `read -rp`, `-rs`: options can't be combined. `-d`, `-n`, `-t` and `-s` are missing, so
  `find -print0 | while IFS= read -r -d '' f` reads nothing.
- [ ] `$( )` and `a=( )` with an apostrophe in a comment, and `$(case a in a) echo hi;; esac)` (`scan_nested` in `lex.c`,
  `match_close` in `word.c`).
- [ ] `exec 3< <(cmd)`: the pipe is closed when `exec` ends.

## 4. Jobs and traps

- [ ] `wait $pid` returns 127 when the job finished before an earlier command ran: `jobs_notify` in `exec_run` forgets it.
- [ ] `wait` returns early with more than 100 background jobs: `jobs_add` fails and `exec_background` ignores it.
- [ ] `( ... ) & kill $!` leaves the commands running, `$!` is a process that only waits for the subshell.
- [ ] `trap ... EXIT` doesn't run when a signal ends a script (Ctrl-C, `SIGTERM`, `SIGHUP`).
- [ ] A signal with a trap doesn't interrupt `wait`: bash returns 128+N at once. (from the code review, not rerun)
- [ ] Background jobs ignore a signal that the parent shell has a trap for (`exec_traps_child`).
- [ ] `exit` with stopped jobs exits without the "There are stopped jobs." warning.

## 5. History and ncshrc

- [x] The history of other sessions was lost: `cleanup` rewrote the file from what this shell loaded, over what other
  `ncsh` and `ncsh-bash` sessions added. Commands are appended as they're run now, `history clean` and `history rm`
  change the lines that are in the file (`src/io/history.c`).
- [x] Nothing was saved when the terminal was closed (`SIGHUP`).
- [ ] `history_join_lines` saves commands that don't run: a newline after `f()` or a `case` pattern becomes `;`, and lines
  after a `#` comment are joined to it. (from the code review, not rerun)
- [ ] `PATH+=":$HOME/bin"` in ncshrc adds a broken entry: `rc_translate_line` quotes everything after `PATH+=`. (from the
  code review, not rerun)
- [ ] Aliases are expanded in `case` patterns: with an alias for `ls`, a function with the pattern `ls)` is a syntax error.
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
- [x] `$_` was the last argument of the loop's own commands. It's saved in the same `eval` as the command
  (`__ncsh_bash_save`).
- [x] A job that ended before the next prompt had no `Done` line (`__ncsh_bash_report_jobs`). Bash 5.1 and newer only
  keep the status of jobs that ran in the background, `wait` tells which ones did.
- [ ] Before bash 5.1 it's a guess: a job that `fg` ended has a `Done` line, and of several short jobs on one line only
  the last has one.
- [ ] `sleep 1 & wait` has no lines about the job before bash 5.3: bash forgets it in `wait`, before the loop can look.
- [ ] `$_` keeps its earlier value when Ctrl-C or Ctrl-Z ends a command.

## 7. Missing for a login shell

- [ ] Login shells (`-ncsh`, `-l`): read `/etc/profile` and `~/.profile`
- [ ] Builtins: `umask`, `ulimit`, `getopts`, `let`, `shopt`, `hash`, `times`, `builtin`, `pushd`/`popd`/`dirs`, `fc`,
  `logout`, `suspend`; the `select` command
- [ ] `wait -n`, `|&`, `{fd}>`, `export -f`, `${x@Q}` and the other `@` forms, `exec -a`, `printf '%(...)T'`, extglob
- [ ] Variables: `UID`, `EUID`, `PPID`, `HOSTNAME`, `FUNCNAME`; `SHLVL` isn't incremented
- [ ] Prompt: path completion with Tab (ncsh-bash has it), `PS1`

## Direction

- A rewrite in C++ wouldn't help much. Rust would remove the fixed limits and arena crashes, but not the differences
  from bash, which are most of this list.
- For daily use inside bash, a loadable builtin (`enable -f`) looks better than a fork of bash: bash exports the readline
  hooks that ghost text needs, and programmable completion would keep working. It could replace the `PROMPT_COMMAND`
  loop of ncsh-bash. Not prototyped, and it would have to be built for each bash version.
