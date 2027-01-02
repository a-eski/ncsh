# Bash parity roadmap

What ncsh needs to get closer to bash, in the order we plan to do it. Check items off as they land, and add the PR
next to them.

## Target

Full bash compatibility would take years. The target is **POSIX sh plus the bash features people actually use in
scripts and at the prompt**:

* `[[ ]]`, `$(( ))`, `${var:-x}` and the other `${}` forms, brace expansion, `local`
* indexed arrays (done, see "Arrays" below), associative arrays and `mapfile` (done, step 6)

Out of scope unless something changes: readline (ncsh has bestline and its own completion), `bind`/inputrc,
programmable completion (`complete`/`compgen`), coprocesses, and locales other than UTF-8 and C.

ncsh's own features stay: autosuggestions, z, the history trie, and the prompt options. Where bash parity means
changing ncsh syntax (like `$(1 + 1)` math becoming `$((1 + 1))`), parity wins and the change is called out in the
README.

## How we use bash

bash is a **behavior reference and a test oracle**, not code to translate file by file. ncsh keeps its own lexer,
parser, VM, arenas, and `Str`.

* **Port:** self-contained algorithms that fit `Str` and arenas. bash and ncsh are both GPLv3, so this is allowed.
  Credit the original file in a comment.
  * pattern matching: `lib/glob/sm_loop.c`, `strmatch.c`
  * arithmetic: `expr.c`
  * brace expansion: `braces.c`
  * `test`/`[`/`[[`: `test.c`
  * `printf`: `builtins/printf.def`
  * terminal and process group handling: the relevant parts of `jobs.c`
* **Reference only:** the parser, word expansion (`subst.c`), variables, functions.
* **Also read dash.** It's a much smaller POSIX shell with a cleaner structure, and often the easier reference for the
  core POSIX parts.
* **Compare:** `tests/compare/compare.sh` runs each snippet through `ncsh -c` and `bash -c` and compares stdout and
  the exit status. Every bash difference we find becomes one line there.
  * Cases that don't match yet are marked `xfail`, so the harness also measures progress. An `xfail` that starts
    passing fails the run, so it gets promoted to `same`.
  * `make test_compare` (part of `make check`).

## Step 1: noninteractive mode (done, #216)

- [x] `ncsh -c CMD [NAME]`, `ncsh FILE`, scripts on stdin, `-`, `--`, `--help`, `--version`
- [x] exit statuses:
  * 127 not found, 126 not executable, 2 syntax error, 128+N signals
  * `exit N`; the status of if/for/while
- [x] `;`, comments, and multi-line constructs in scripts (`script.c`)
- [x] no job control when not interactive
- [x] comparison harness (done in step 2a)

## Step 2: words and expansion

Today the lexer turns quotes into separate tokens and the parser glues the quoted tokens back together with single
spaces. So `"a  b"` becomes `a b`, `a"b"c` becomes three arguments, `'a;b'` becomes `a ; b`, and `echo x=1` is
treated as an assignment. Variables are only ncsh variables: `$HOME` and other environment variables don't expand.

The fix is a real **word**. The lexer splits only on unquoted blanks and operators (`| & ; ( ) < >`). A word keeps
its quotes, backslashes, and `$` expressions raw, so `a"b c"$X` is one token. The executor expands each word every time
the command runs, in bash's order:

1. tilde expansion
2. parameter expansion, command substitution, arithmetic expansion
3. field splitting of unquoted expansion results on `IFS`
4. pathname expansion (globbing) of unquoted `* ? [`
5. quote removal

The parsed commands aren't modified, so loops expand their words again on every iteration.

### 2a: words, quoting, parameters (done)

- [x] comparison harness, `make test_compare`
- [x] lexer produces words:
  * quotes and backslashes stay inside the word
  * `=`, `+`, `-`, `/`, `%`, `[`, `]` no longer split words
  * operators split only in `(( ))`
  * reserved words only in command position: `echo if` prints `if`
- [x] single quotes, double quotes, backslash escapes
- [x] `$NAME`, `${NAME}`, special parameters `$? $$ $# $0 $!`
- [x] environment variables expand (`$HOME`, `$PATH`), not only ncsh variables
- [x] positional parameters: `$1`..`$9`, `${10}`, `$@`, `$*`, `"$@"`
  * `ncsh script.sh a b`, `ncsh -c 'echo $1' name a`, `ncsh - a b`
  * `shift`, `set --`
- [x] `${#NAME}`, `${NAME:-w}`, `${NAME-w}`, `${NAME:=w}`, `${NAME:?w}`, `${NAME:+w}`
- [x] `${NAME#p}`, `${NAME##p}`, `${NAME%p}`, `${NAME%%p}`
  * uses `fnmatch` until pattern matching is ported in step 4
- [x] field splitting on `IFS`, empty unquoted expansions removed
- [x] globbing only on unquoted pattern characters; `"*"` stays literal
- [x] tilde expansion: `~`, `~/x`, `~user`
- [x] assignments are words of the form `NAME=value` in command position
  * no field splitting or globbing of the value
  * `echo x=1` prints `x=1`, `X = 1` runs a command named `X`
  * `X=1 cmd` sets `X` only in `cmd`'s environment (external commands, not builtins yet)
  * assigning a variable that's in the environment (like `PATH`) updates the environment
- [x] redirection targets are expanded: `> "$dir/out.txt"`
- [x] the variable table:
  * lookups don't insert keys (a lookup used to store a key pointing into scratch memory)
  * FNV-1a hash (the old one returned the same value for every key)
  * no infinite loop when the table is full
- [x] `unset` removes ncsh variables and environment variables
- [x] expansion errors (`${X:?}`, `$((1 / 0))`, bad substitutions) stop scripts like bash

### 2b: command substitution and arithmetic (done)

- [x] `$(...)` and backticks: run in a forked child, capture stdout, remove trailing newlines
  * `X=$(cmd)` has `cmd`'s exit status
- [x] `$((...))` arithmetic expansion (`arith.c`): bash precedence, assignment operators, `++`/`--`, `?:`,
  hex, octal, `base#n`, 64 bit
  * **Breaking:** replaces ncsh's `$(1 + 1)` math, which conflicts with command substitution
- [x] `((...))` arithmetic command, also as an `if`/`while` condition. The lexer reads `(( ... ))` as one token
  (`T_ARITH`), evaluated with `arith.c`
- [x] C-style `for ((init; cond; step))` uses the same evaluator (any expression, empty parts, `for (( )) do`). The
  old per-operator math in the parser and `vm_math.c` is gone
- [x] `script.c` keeps `$( ... )` that spans lines as one command, also inside double quotes
- [x] `$(for ...; done)`: the subshell got the command's null terminator as part of its source
- [x] arithmetic errors point at the same token as bash (`division by 0 (error token is "0")`)
- [x] a failing command in a `while` or C-style `for` body no longer ends the loop
- `$-` moved to step 3, it needs `set` options

### 2c: remaining expansions (done)

- [x] tilde after `=` and `:` in assignments (`PATH=~/bin:~/.local/bin`), and after the `=` of a word like an
  assignment (`echo a=~/x`), like bash
- [x] `${NAME/p/r}`, `${NAME//p/r}`, `${NAME/#p/r}`, `${NAME/%p/r}`; an unquoted `&` in the replacement is the
  match (`patsub_replacement`, on by default since bash 5.2)
- [x] `${NAME:off}`, `${NAME:off:len}`, negative offsets and lengths, arithmetic in both
- [x] `${NAME^}`, `${NAME^^}`, `${NAME,}`, `${NAME,,}`, with an optional pattern
- [x] `$'...'` ANSI-C quoting: `\n \t \e \xHH \nnn \uHHHH \cX`, a NUL ends the string
  * `\u` is always UTF-8. bash in the C locale prints it as `\u00E9`
- [x] `"${@:2}"`, `${@: -1}` and other parameter slicing
- [x] `${@/p/r}`, `${@#p}`, `${@^}` and the other forms apply to each parameter

## Step 3: language

The parser builds a syntax tree (`parse.c`, the node types are in `parse.h`) and `exec.c` runs it recursively. It
replaced the statement list and the VM's state machine (`vm.c`, `vm_math.c`, `expand.c`, `pipe.c`,
`redirection.c`), which couldn't nest constructs or have more than one command in most bodies.

- [x] syntax tree parser and executor
  * reserved words are recognized by the parser where a command starts, newlines separate commands like `;`
  * a script is split into commands by asking the parser whether more lines are needed (`script.c`), so newlines
    are kept (here-documents need them)
  * pipelines run all their commands at once, in one process group with job control: `yes | head` ends instead of
    waiting for `yes`
- [x] any number of commands in `if`, `elif`, `else`, `for`, `while` bodies
- [x] nested constructs anywhere a command can go, `{ ...; }` groups, `( ... )` subshells
- [x] `!` pipelines, `until` loops, `break`/`continue` (with N)
- [x] `case ... esac`, with `|` patterns, quoted patterns matched literally, `;;&`
- [x] functions: `name() { ...; }`, `function name { ...; }`, `return`, `local`, `$1`.. inside functions
- [x] here-documents: `<<EOF`, `<<-EOF`, `<<'EOF'`; here-strings `<<<` (bash)
- [x] redirections per command, on compound commands too: `n>file`, `n>&m`, `n<&-`, `<>`, `>|`, `&>`, several per
  command, `exec 3>file`
  * **Breaking:** `sort | wc -c < file` redirects `wc`, like bash, not the whole line
- [x] `test` and `[` (`test.c`, POSIX rules by argument count, `-a -o ! ( )`, file tests), and `[[ ]]` with `&&`,
  `||`, `!`, `( )`, `==`/`!=` patterns, `=~`, arithmetic operands for `-eq` and the others
- [x] `.`/`source`, `eval`, `exec`, `command` (`-v`), `type`, `wait`, `read` (`-a -d -n -N -p -r -s -t -u`, `IFS=`), `export`
- [x] `NAME=value` before a builtin or function applies only while it runs
- [x] `set -e` (not in conditions, `&&`/`||` lists, `!`, or `$( )`), `-u`, `-x` (with `PS4`), `-f`, `-C`, `-a`,
  `-o pipefail`, `-o NAME`/`+o NAME`, `set -o` listing
- [x] `readonly`, `unset -f`; assigning a readonly variable stops a script, like bash
- [x] `$-` with the `set` options
- [x] `$LINENO`, `$RANDOM`, `$SECONDS` (bash)
- [x] scripts on stdin are read as they run, a line at a time: commands in the script can read the lines after them
- [x] `;&` in `case`
- [x] the interactive prompt continues an unfinished command on the next line with `> ` (`if` without `fi`, a
  trailing `|`, `&&` or `||`, an open quote, a here-document)
- [x] `cd -`, `PWD`/`OLDPWD`, a failing `cd` returns 1; `command not found` messages like bash
- [x] `$PIPESTATUS` (with arrays)
- [x] `type` with a function's body, and `-a -f -p -P -t`

## Step 4: ported pieces

- [x] pattern matching: `case`, `${x#p}`, `[[ == ]]`, extglob
- [ ] arithmetic (`expr.c`), if 2b's evaluator needs to grow
- [x] `test`, `[`, `[[ ]]` (done in step 3, `test.c`), `BASH_REMATCH`, quoted parts of a `[[ =~ ]]` regex are literal
- [x] `printf` builtin (`printf.c`): `-v` (also an element, `-v 'a[1]'`), flags, width and precision with `*`, `d i o u x X e f g a c s b q`,
  escapes, `%(FORMAT)T`, the format reused for the remaining arguments
- [x] brace expansion: `{a,b}`, nested, `{1..10}`, `{a..e}`, `{1..10..2}`, `{05..10}`, before the other expansions

## Arrays (bash's indexed arrays)

- [x] `a=(x "y z" w)`, `a=([3]=c [1]=a)`, `a+=(more)`, `a[i+1]=v`, `a[0]+=x`, `NAME+=value` for strings
  * the words in `( )` are expanded like arguments (split, globbed, brace expanded)
  * subscripts are arithmetic, negative ones count back from the end
- [x] `${a[i]}`, `$a` (element 0), `${a[@]}`, `${a[*]}`, `"${a[@]}"`, `${#a[@]}`, `${#a[i]}`, `${!a[@]}`
- [x] `${a[@]:off:len}` (by index), `${a[@]/p/r}`, `${a[@]#p}`, `${a[@]^}` and the other forms per element
- [x] `${!name}` indirection
- [x] arrays in arithmetic: `$(( a[i] + 1 ))`, `(( a[i]++ ))`, `(( a[2] = 5 ))`
- [x] `unset 'a[i]'`, `unset a`, `local -a`, `local a=(...)`, `declare` (`typeset`) with `-a -r -x -p -g`,
  `declare -p`, `readonly a=(...)`; assignment arguments of these builtins aren't split, like bash
- [x] `read -a`, `BASH_REMATCH`, `$PIPESTATUS`
- associative arrays and `mapfile`/`readarray`: step 6

## Step 5: job control and interactive

- [x] a job table (`jobs.c`): Ctrl-Z stops the foreground job (`[1]+  Stopped  cmd`), `jobs` (`-l -p`), `fg`, `bg`,
  `disown`, `kill` with signal names, `-s`, `-l` and `%N`/`%%`/`%-`/`%string` job specs, `wait %N`
  * background jobs print `[1] PID`, finished ones `[1]+  Done  cmd` at the next prompt, like bash
  * the terminal's modes are saved around foreground jobs and restored for `fg`
  * without job control (scripts), background jobs read `/dev/null`, like POSIX says
- [x] `trap`: signals (they run between commands), `EXIT` (also in subshells and `$( )`), `ERR`, `trap - SIG`,
  `trap '' SIG` (stays ignored in children), `trap -p`, `trap -l`. `ERR` doesn't run for commands in functions, like
  bash without `errtrace`
- [x] a builtin whose output can't be written (a full disk, a closed descriptor) prints an error and returns 1. Also
  where bash returns 0 for it: `pushd`, `kill -l`, `command -v`, `ulimit -n`
- [x] aliases are expanded in the lexemes before parsing, like bash: an alias can have pipes, `;`, quotes; the
  first word of a replacement can be an alias; a replacement ending in a blank makes the next word one too
  * `alias name=value`, `alias name`, `alias` (`alias name='value'`), `unalias name`, `unalias -a`; ncsh's own
    `alias add/rm/print` still work
  * only in interactive shells (and the rc file), like bash
- [x] the rc file (`ncshrc`) is a script run at startup: `alias`, `export`, `set`, functions ... The older
  `PATH+=dir` and `ALIAS name=value` lines still work
- [x] `type NAME` prints a function's body (the syntax tree printed back, `ast_text`)

## Step 6: associative arrays and mapfile (done)

- [x] associative arrays: `declare -A m`, `m=([key]=value [other]="x y")`, `m=(k1 v1 k2 v2)`, `m[key]=v`,
  `m[key]+=v`, `m+=([k]=v)`
  * keys are strings, expanded but not evaluated as arithmetic (`m[$k]`, `m["a b"]`)
  * `${m[key]}`, `$m` (`${m[0]}`), `${m[@]}`, `"${m[@]}"`, `${!m[@]}` (the keys), `${#m[@]}`, the `${}` forms
    per element, `unset 'm[key]'`, `m[key]` in arithmetic
  * `local -A`, `declare -A`, `declare -p` for them
  * a new variable type next to `V_ARRAY` (`Assoc` in `vars.c`): the keys in the order they were added, in a table
    from `hash.c`. `${!m[@]}` lists them in that order, bash in its hash order (neither is specified)
- [x] `test -v NAME`, `[[ -v NAME ]]`, also `a[i]` and `m[key]`
- [x] `mapfile`/`readarray`: `-t`, `-n COUNT`, `-s COUNT`, `-O ORIGIN`, `-d DELIM`, `-u FD`, `-C CALLBACK -c COUNT`; with `-n` the input is
  read a byte at a time so the rest is left for the commands after it
- [x] process substitution `<(cmd)` and `>(cmd)` (bash): `/dev/fd/N` for a pipe to `cmd`, closed when the command
  that used it finishes; works in redirections (`done < <(cmd)`) and in the middle of a word, like bash

## Memory

Variables and positional parameters are on the heap: a value belongs to one variable and is freed when it's replaced
(`vars.h` has the rules, [the design](development/VARIABLE_MEMORY_DESIGN.md) the reasons). Functions, traps and aliases are
copied into the shell arena, and their old version isn't reclaimed when they're redefined.

Loops: the executor takes the scratch arena by value, so whatever a command expands is dropped when it finishes. A
`while` loop runs 300,000 times in 0.2s, and `for i in $(seq 100000)` works.

## Known differences, not scheduled yet

Bugs found by comparing with bash are in [development/KNOWN_ISSUES.md](development/KNOWN_ISSUES.md).

* `$LINENO` in a command whose quoted word spans lines is the first line, bash uses the line where the word ends.
* Multi-line commands are added to the history with their newlines.

## ncsh behavior that changed for parity

* Math is `$((1 + 1))`. `$(...)` is command substitution.
* Backticks run a command: `` echo `hello` `` used to print `hello`.
* `for ... do echo $i done` (no `;` before `done`) used to work. Like bash, `done` there is an argument now.
* `X = 1` used to assign. Like bash, it runs a command named `X`.
* Redirections belong to the command they're written on: `sort | wc -c < file` used to redirect the whole line.
* `[ ... ]` is the `test` command: `if [ true ]` is true because `true` is a non-empty string, it used to run `true`.
* `ls & ss` runs `ls` in the background and then `ss`, it used to be a syntax error.
* At the prompt, `ls |`, `ls &&` and `if true; then` continue on the next line, they used to be syntax errors.
* A command that isn't found prints `ncsh: NAME: command not found`, it used to print `ncsh: Could not run command`.
