# Bash parity roadmap

What ncsh needs to get closer to bash, in the order we plan to do it. Check items off as they land, and add the PR
next to them.

## Target

Full bash compatibility would take years. The target is **POSIX sh plus the bash features people actually use in
scripts and at the prompt**:

* `[[ ]]`, `$(( ))`, `${var:-x}` and the other `${}` forms, brace expansion, `local`
* maybe indexed arrays

Out of scope unless something changes: readline (ncsh has bestline and its own completion), `bind`/inputrc,
programmable completion (`complete`/`compgen`), associative arrays, coprocesses, and the locale/multibyte layer.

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
its quotes, backslashes, and `$` expressions raw, so `a"b c"$X` is one token. The VM expands each word every time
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

- [ ] any number of commands in `if`, `elif`, `else` and `for` bodies (`while` already allows several)
- [ ] nested constructs anywhere a command can go, `{ ...; }` groups, `( ... )` subshells
- [ ] `!` pipelines, `until` loops, `break`/`continue` (with N)
- [ ] `case ... esac`
- [ ] functions: `name() { ...; }`, `function name { ...; }`, `return`, `local`, `$1`.. inside functions
- [ ] here-documents: `<<EOF`, `<<-EOF`, `<<'EOF'`; here-strings `<<<` (bash)
- [ ] redirections per command, not per statement: `n>file`, `n>&m`, `n<&-`, `<>`, more than one per command
- [ ] `set` (`-e`, `-u`, `-x`, `-o pipefail`), `unset`, `export`, `readonly`, `shift`
- [ ] `.`/`source`, `eval`, `exec`, `command`, `type`, `wait`, `read` (`-r`, `-p`, `IFS=`)
- [ ] `$-` with the `set` options
- [ ] `$PIPESTATUS`, `$LINENO`, `$RANDOM`, `$SECONDS` (bash)
- [ ] scripts on stdin are read and run command by command, not read completely first (needed for `read` in scripts)

## Step 4: ported pieces

- [ ] pattern matching (`strmatch`): `case`, `${x#p}`, `[[ == ]]`, extglob later
- [ ] arithmetic (`expr.c`), if 2b's evaluator needs to grow
- [ ] `test`, `[`, `[[ ]]` with `-f -d -z -n = != < >`, `&&`/`||`/`!` inside `[[ ]]`, `=~`
- [ ] `printf` builtin
- [ ] brace expansion: `{a,b}`, `{1..10}`

## Step 5: job control and interactive

- [ ] `jobs`, `fg`, `bg`, `%N`, `wait`, terminal handover checked against `jobs.c`
- [ ] `trap`, signal handling in scripts
- [ ] aliases with spaces and arguments
- [ ] `.ncshrc` uses builtins (`alias`, `export`, `set`) instead of its own format

## Memory

Variables, functions, aliases, and the job table are long-lived and get reassigned and unset, which doesn't fit a
bump arena. Values reassigned in a loop are never reclaimed. Give these their own allocation (a free list, or one
allocation per table) before functions land in step 3.

Loops: the VM expands each command into the back half of scratch and resets it after the command (2a), so a
`while` loop can run 300,000 times. Still to do: very large expansions run out of scratch (16MB, half for a command),
like `for i in $(seq 100000)`, and every assignment in a loop leaves its old value in the shell arena.

## Known differences, not scheduled yet

* `if [ $X = foo ]`: conditions run their words as a command, so string comparisons in `[ ]` don't work. `test`
  arrives in step 4.
* The interactive line editor's handling of multi-line input.

## ncsh behavior that changed for parity

* Math is `$((1 + 1))`. `$(...)` is command substitution.
* Backticks run a command: `` echo `hello` `` used to print `hello`.
* `for ... do echo $i done` (no `;` before `done`) used to work. Like bash, `done` there is an argument now.
* `X = 1` used to assign. Like bash, it runs a command named `X`.
