# ncsh Compilation, Debugging, and Profiling Notes

## Compile

### Notes

I tried to have the makefile follow conventions as closely as possible. CC, CFLAGS, STD, DESTDIR, BUILDDIR, RELEASE, DEFINES can all be passed in from command line with make. Other standard options will eventually be added, but not all are supported at time of writing.

There are also shorthand versions of the commands to make it easier to iterate. For example, you can run `make test_readline` with `make tr`. If you are running ncsh as your shell, it has a builtin alias for `make`, `m`. So you can run `m tr` instead of `make test_readline`. This comes in handy when running tests over and over and making lots of changes.

### Compiling with clang

You can build any of the builds listed below with clang if you have a version of clang installed which supports C23 and constexpr (clang 19+). Simply add `CC=clang` to the end of any of the build commands.

``` sh

make release CC=clang

# on ubuntu/debian, you may have to explicitly use clang-19
sudo apt install clang clang-19 clang-tools-19
make release CC=clang-19
```

### Compile Debug Builds

``` sh
# debug build
make debug
make d # equivalent to make debug

# debug unity build
make unity_debug
make ud # equivalent to make unity_debug

# if running ncsh as your shell, you can use:
m d # equivalent to make debug
m ud #equivalent to make unity_debug
```

### Compile Release Builds

``` sh
# standard build (all 3 are equivalent)
make
make release
make r

# unity build (both are equivalent)
make unity
make u
```

## Debug

These are just notes so I don't have to lookup these all of the time.

### GDB

``` sh
gdb -tui ./bin/ncsh
# c - continue
# s - step
# n - step over
```

### Valgrind

``` sh
valgrind --leak-check=yes ./bin/ncsh
valgrind --leak-check=full ./bin/ncsh
valgrind --track-fds=yes ./bin/ncsh
valgrind --leak-check=yes --track-fds=yes ./bin/ncsh
```

## Profiling

### gprof

1. compile with -pg, -O3 and -DNDEBUG
2. run program
3. generate report: gprof gmon.out > analysis.txt
4. review analysis.txt

## Testing

There are shorthands for all of the commands in the makefile.

### Dependencies

There are unit tests, acceptance (end to end) tests, and fuzzers. `make check` runs all of the unit tests and the end to end tests that don't need a terminal emulator (noninteractive, comparisons with bash, interactive in a pseudo-terminal). `make check_local` aka `make l` runs the unit tests and the acceptance tests. The acceptance tests drive ncsh and ncsh-bash in a terminal and need ruby, tmux, and [ttytest2](https://github.com/a-eski/ttytest2). The fuzzers need clang 19.

Example for Ubuntu/Debian:

``` sh
sudo apt-get install ruby-full tmux
sudo gem install ttytest2
sudo apt install clang-19 # fuzzers
```

### Testing Local

``` sh
# run all unit tests (what CI runs)
make check # or make c

# run all tests: unit and acceptance tests
make check_local # or make l

# acceptance tests
make acceptance_tests # or make at, ncsh and ncsh-bash
make acceptance_tests_bash # or make atb, ncsh-bash only

# run unit tests individually
make test_ac # or make tac
make test_lex # or make tlx
make test_script # or make tsc, splitting scripts into commands for noninteractive mode
make test_parse # or make tp, the syntax tree
make test_exec # or make tex, running commands: control flow, functions, redirections
make test_arith # or make tari, $(( )) arithmetic
make test_conf # or make tc
make test_fzf # or make tf
make test_z # or make tz
make test_arena # or make ta
make test_ncsh_bash # or make tnb
make test_noninteractive # or make tni, end to end: ncsh -c, script files, scripts on stdin (builds debug first)
make test_compare # or make tcmp, compares ncsh -c with bash -c on the snippets in tests/compare/cases.sh
make test_interactive # or make ti, end to end: ncsh at a prompt in a pseudo-terminal (rc file, aliases, job control,
                      # traps, continuation lines), needs python 3
make test_jobs # the job table and signal names
make test_vars # variables, indexed and associative arrays

# line coverage of the unit and end to end tests together, per source file (gcc and gcov)
make coverage
```

Test executables exit with a failure when a test fails, so `make check` stops at the first failing suite.

### Fuzz Testing

Each fuzzer runs until stopped or it finds a crash (saved as crash-* in the repository root). Pass extra libFuzzer options with FUZZ_ARGS, i.e. `make fuzz_parse FUZZ_ARGS="-max_total_time=60"`.

``` sh
make fuzz_ac # or make fac, autocompletion trie
make fuzz_lex # or make fp, lexer
make fuzz_parse # or make fpa, lexer + parser
make fuzz_expand # or make fex, word expansion of every word in the syntax tree
make fuzz_vm_math # or make fvm, $(( )) arithmetic and test conditions
make fuzz_conf # or make fcf, rc file (ncshrc) processing
make fuzz_script # or make fsc, noninteractive mode: scripts split into commands, lexed and parsed (nothing runs)
make fuzz_history # or make fh, history file loading + autocompletion hints
make fuzz_z # or make fz, z directory matching
make fuzz_z_add # or make fza, z add/rm
make fuzz_ncsh_bash # or make fnb, ncsh-bash prompts, hints, tab completion

# build every fuzzer and run each one for FUZZ_TIME seconds (CI runs this)
make fuzz_smoke FUZZ_TIME=10 # or make fs
```

Fuzzers never run the VM: fuzzed input would be executed as shell commands.

### CI

CI (.github/workflows/ncsh.yml) runs on pushes and pull requests to main, and can be started on any branch from the Actions tab or with `gh workflow run ncsh.yml --ref <branch>`:

* build and unit tests: normal, debug, unity, and ncsh-bash builds plus `make check`, with gcc and clang 19.
* acceptance tests: `./acceptance_tests.sh` (ncsh and ncsh-bash).
* fuzz smoke tests: `make fuzz_smoke`, crashing inputs are uploaded as an artifact.
