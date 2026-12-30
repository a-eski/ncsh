# Known issues

Findings from the review of the bash compatibility work (#215 to #220), December 2026. ncsh was compared with bash 5.2.
Planned features and deliberate differences are in [BASH_PARITY.md](../BASH_PARITY.md).

Check items off as they're fixed, with a regression test for each. All were reproduced, except where noted.

## 1. Hangs, crashes and lockouts

Fix these before using ncsh as a login shell.

- [x] More than about 128 environment variables hang `ncsh` and `ncsh-bash` at startup, and `unset` of many names hangs a
  running shell. The table in `env.c` had 128 slots, and looking for a slot in a full table never ended.
- [x] Ctrl-C doesn't stop loops, the rest of a `;`, `&&` or `||` list, `wait`, `read` or `mapfile`.
- [ ] Long loops end with "ran out of memory" and kill the shell: `i=0; while ((i<3000000)); do ((i++)); done`. Each
  assignment copies its value into the 16 MB shell arena (`vars_set_str`, `array_set`), old values are never freed.
  `set --` in a loop does the same. Design: [VARIABLE_MEMORY_DESIGN.md](VARIABLE_MEMORY_DESIGN.md).
- [ ] A single large value does the same: `x=$(head -c 20000000 /dev/zero | tr '\0' a)`.
- [ ] More than 512 variables: the script stops with status 1 and no message (`vars_find`). Belongs to the same design.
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
- [ ] `x="1 2"; a=($x [5]=foo)` loses `[5]=foo` (`exec_assign` stops when the arrays are full).
- [ ] `local a+=(9)` in a function changes the caller's array, and `a=9 cmd` changes element 0 of `a` for good:
  `var_save` shares the array (see the design). `local x+=b` appends to the caller's value, bash starts from nothing.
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

- [ ] The history of other sessions is lost: `cleanup` rewrites the file from what this shell loaded, over what other
  `ncsh` and `ncsh-bash` sessions added.
- [ ] Nothing is saved when the terminal is closed (`SIGHUP`).
- [ ] `history_join_lines` saves commands that don't run: a newline after `f()` or a `case` pattern becomes `;`, and lines
  after a `#` comment are joined to it. (from the code review, not rerun)
- [ ] `PATH+=":$HOME/bin"` in ncshrc adds a broken entry: `rc_translate_line` quotes everything after `PATH+=`. (from the
  code review, not rerun)
- [ ] Aliases are expanded in `case` patterns: with an alias for `ls`, a function with the pattern `ls)` is a syntax error.
  (from the code review, not rerun)

## 6. ncsh-bash

- [ ] `$?` in `PS1` is always 0: it's replaced before `${PS1@P}` is expanded in `__ncsh_bash_read`.
- [ ] A trap for `INT` is replaced by `:` after a Ctrl-C.
- [ ] `echo ) here-document` asks for more lines forever: `nb_needs_more_input` searches bash's error output, which has
  the command in it.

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
