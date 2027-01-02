STD = -std=c2x
CC ?= gcc
# $(info *** Using CC = $(CC))
DESTDIR ?= /bin
RELEASE ?= 1

main_flags = -Wall -Wextra -Werror -pedantic -pedantic-errors -Wsign-conversion -Wformat=2 -Wshadow -Wvla -fstack-protector-strong -fPIC -fPIE -Wundef -Wbad-function-cast -Wcast-align -Wstrict-prototypes -Wnested-externs -Wdisabled-optimization -Wunreachable-code -Wchar-subscripts
# -pg

debug_flags = $(main_flags) -D_FORTIFY_SOURCE=3 -fsanitize=address,undefined,leak -g
# -fprofile-arcs -ftest-coverage

test_flags =  $(debug_flags)

release_flags = $(main_flags) -flto -O3 -ffast-math -march=native -DNDEBUG
# clang 19 warns about -march=native on some CPUs (avx10.1-256 promoted to avx10.1-512), seen on CI runners
ifneq (,$(findstring clang,$(CC)))
	release_flags += -Wno-invalid-feature-combination
endif
# release_flags = $(main_flags) -flto -O3 -ffast-math -march=native -DNDEBUG

fuzz_flags = $(debug_flags) -fsanitize=fuzzer -DNDEBUG -O3 -DNCSH_FUZZ_NO_EXEC

objects = obj/main.o obj/bestline.o obj/arena.o obj/exec.o obj/fc.o obj/glob.o obj/more.o obj/ps1.o obj/shopt.o obj/jobs.o obj/test.o obj/printf.o obj/interpreter.o obj/script.o obj/word.o obj/arith.o obj/parse.o obj/prompt.o obj/efile.o obj/hash.o obj/history.o obj/complete.o obj/complete_programs.o obj/lex.o obj/scan.o obj/vars.o obj/builtins.o obj/ac.o obj/env.o obj/alias.o obj/conf.o obj/fzf.o obj/z.o obj/ttyio.o obj/tcaps.o obj/terminfo.o obj/unibilium.o obj/uninames.o obj/uniutil.o

target = ./bin/ncsh

ifeq ($(RELEASE), 1)
	CFLAGS ?= $(release_flags)
	cc_with_flags = $(CC) $(STD) $(CFLAGS) $(DEFINES)
else
	CFLAGS ?= $(debug_flags)
	cc_with_flags = $(CC) $(STD) $(CFLAGS) $(DEFINES)
endif

ifneq ($(OS),Windows_NT)
  	TERMINFO="$(shell ncursesw6-config --terminfo 2>/dev/null || \
                         ncurses6-config  --terminfo 2>/dev/null || \
                         ncursesw5-config --terminfo 2>/dev/null || \
                         ncurses5-config  --terminfo 2>/dev/null || \
                         echo "/usr/share/terminfo")"
  	TERMINFO_DIRS="$(shell ncursesw6-config --terminfo-dirs 2>/dev/null || \
                         ncurses6-config  --terminfo-dirs 2>/dev/null || \
                         ncursesw5-config --terminfo-dirs 2>/dev/null || \
                         ncurses5-config  --terminfo-dirs 2>/dev/null || \
                         echo "/etc/terminfo:/lib/terminfo:/usr/share/terminfo:/usr/lib/terminfo:/usr/local/share/terminfo:/usr/local/lib/terminfo")"
else
  	TERMINFO_DIRS=""
  	TERMINFO=""
endif
TTYIO_DEFINES ?= -DTERMINFO='$(TERMINFO)' -DTERMINFO_DIRS='$(TERMINFO_DIRS)'
TTYIO_FILES = ./src/ttyio/lib/unibilium.c ./src/ttyio/lib/uninames.c ./src/ttyio/lib/uniutil.c ./src/ttyio/tcaps.c ./src/ttyio/terminfo.c ./src/ttyio/ttyio.c
TTYIO_IN = $(TTYIO_DEFINES) $(TTYIO_FILES)

$(target): $(objects)
	$(cc_with_flags) -o $(target) $(objects)

# objects are rebuilt when a header they include changes (-MMD writes the dependencies to obj/*.d)
-include $(objects:.o=.d)

obj/%.o: src/ttyio/lib/%.c
	$(cc_with_flags) -MMD -MP $(TTYIO_DEFINES) -c $< -o $@

obj/%.o: src/ttyio/%.c
	$(cc_with_flags) -MMD -MP -DTTY_USE_NEWLINE_FB -c $< -o $@

obj/%.o: src/io/%.c
	$(cc_with_flags) -MMD -MP -c $< -o $@

obj/%.o: src/interpreter/%.c
	$(cc_with_flags) -MMD -MP -c $< -o $@

obj/%.o: src/eskilib/%.c
	$(cc_with_flags) -MMD -MP -c $< -o $@

obj/%.o: src/z/%.c
	$(cc_with_flags) -MMD -MP -c $< -o $@

obj/%.o: src/%.c
	$(cc_with_flags) -MMD -MP -c $< -o $@

# ncsh-bash: ncsh's line editor (ghost text autocompletions), history, and z for bash
# Use with: eval "$$(ncsh-bash init bash)" in ~/.bashrc
bash_target = ./bin/ncsh-bash
bash_init_header = ./obj/ncsh_bash_init.h
bash_sources = ./src/bash/ncsh_bash.c ./src/arena.c ./src/io/ac.c ./src/io/complete.c ./src/io/complete_programs.c ./src/io/bestline.c ./src/io/history.c ./src/z/fzf.c ./src/z/z.c ./src/conf.c ./src/env.c ./src/hash.c ./src/alias.c ./src/vars.c ./src/eskilib/efile.c

$(bash_init_header): src/bash/ncsh.bash makefile
	@mkdir -p obj
	{ echo '/* generated from src/bash/ncsh.bash by the makefile, do not edit */'; \
	  echo 'static const char* const ncsh_bash_init_script[] = {'; \
	  sed -e 's/\\/\\\\/g' -e 's/"/\\"/g' -e 's/^/"/' -e 's/$$/\\n",/' src/bash/ncsh.bash; \
	  echo 'NULL};'; } > $@

$(bash_target): $(bash_sources) $(bash_init_header) src/bash/ncsh.bash
	@mkdir -p bin
	$(cc_with_flags) -Iobj -DTTY_USE_NEWLINE_FB $(TTYIO_DEFINES) $(bash_sources) $(TTYIO_FILES) -o $(bash_target)

.PHONY: ncsh_bash
ncsh_bash: $(bash_target)
nb:
	make ncsh_bash

# Debug build of ncsh-bash
ncsh_bash_debug:
	rm -f $(bash_target)
	make ncsh_bash RELEASE=0
nbd:
	make ncsh_bash_debug

# Run ncsh-bash unit tests (end to end tests: make acceptance_tests_bash)
bash_test_sources = $(filter-out ./src/bash/ncsh_bash.c,$(bash_sources))
test_ncsh_bash: $(bash_init_header)
	$(CC) $(STD) $(test_flags) -Iobj -DTTY_USE_NEWLINE_FB $(TTYIO_DEFINES) ./tests/bash/ncsh_bash_tests.c $(bash_test_sources) $(TTYIO_FILES) -o ./bin/ncsh_bash_tests
	./bin/ncsh_bash_tests
tnb:
	make test_ncsh_bash

# Interactive end to end tests of ncsh-bash: bash in a pseudo-terminal (pasted text, keys typed ahead, traps, jobs)
.PHONY: test_ncsh_bash_interactive
test_ncsh_bash_interactive: $(bash_target)
	python3 ./tests/bash/interactive_bash_tests.py $(bash_target)
tnbi:
	make test_ncsh_bash_interactive

# Install ncsh-bash locally to DESTDIR
.PHONY: install_bash
install_bash: $(bash_target)
	strip --strip-all $(bash_target)
	install -C $(bash_target) $(DESTDIR)

# Normal release build
release:
	make RELEASE=1
r:
	make release

# Normal debug build
debug:
	make RELEASE=0
d:
	make debug

# Unity/jumbo release build
unity:
	$(CC) $(STD) $(release_flags) -DTTY_USE_NEWLINE_FB $(TTYIO_DEFINES) src/unity.c -o $(target)

u:
	make unity

# Unity/jumbo debug build
unity_debug:
	$(CC) $(STD) $(debug_flags) -DTTY_USE_NEWLINE_FB $(TTYIO_DEFINES) src/unity.c -o $(target)
ud:
	make unity_debug

# TODO: finish impl
# Unity/jumbo debug build, with history, z database, rc file in place
in_place_debug:
	$(CC) $(STD) $(debug_flags) -DNCSH_IN_PLACE -DTTY_USE_NEWLINE_FB $(TTYIO_DEFINES) src/unity.c -o $(target)

# TODO: finish impl
# Unity/jumbo release build, with history, z database, rc file in place
in_place_release:
	$(CC) $(STD) $(release_flags) -DNCSH_IN_PLACE -DTTY_USE_NEWLINE_FB $(TTYIO_DEFINES) src/unity.c -o $(target)

# Install locally to DESTDIR (default /usr/bin/)
.PHONY: install
install: $(target)
	strip --strip-all $(target)
	install -C $(target) $(DESTDIR)

# Run the tests that get ran in CI
# Run all unit tests (CI runs this). Each line stops make when its tests fail.
.PHONY: check
check:
	make test_fzf
	make test_str
	make test_arena
	make test_alias
	make test_ac
	make test_complete
	make test_hash
	make test_history
	make test_lex
	make test_script
	make test_parse
	make test_arith
	make test_exec
	make test_jobs
	make test_scan
	make test_more
	make test_vars
	make test_env
	make test_conf
	make test_z
	make test_ncsh_bash
	make test_ncsh_bash_interactive
	make test_noninteractive
	make test_compare
	make test_interactive
.PHONY: c
c:
	make check

# Line coverage of the unit and end to end tests together (gcc, gcov): tests/coverage/coverage.sh
.PHONY: coverage
coverage:
	./tests/coverage/coverage.sh
	rm -f obj/*.o obj/*.d obj/*.gcda obj/*.gcno $(target)

# Interactive end to end tests: ncsh in a pseudo-terminal (rc file, aliases, continuation lines, job control, traps)
.PHONY: test_interactive
test_interactive:
	make debug
	python3 ./tests/interactive_tests.py ./bin/ncsh
ti:
	make test_interactive

# Run User Acceptance Tests
.PHONY: acceptance_tests
acceptance_tests:
	chmod +x ./acceptance_tests.sh
	./acceptance_tests.sh
.PHONY: at
at:
	make acceptance_tests

# Run ncsh-bash end to end tests (bash + ncsh-bash in a terminal, uses ttytest2 and tmux)
.PHONY: acceptance_tests_bash
acceptance_tests_bash:
	rm -f $(bash_target)
	make ncsh_bash RELEASE=0
	ruby ./acceptance_tests/bash_acceptance_test_runner.rb
.PHONY: atb
atb:
	make acceptance_tests_bash

# Run all tests: unit tests and acceptance tests (ncsh and ncsh-bash)
.PHONY: check_local
check_local:
	make check
	make at
.PHONY: l
l:
	make check_local

# Run autocompletion tests
test_ac:
	 $(CC) $(STD) $(test_flags) ./src/arena.c ./src/io/ac.c ./tests/io/ac_tests.c -o ./bin/ac_tests
	 ./bin/ac_tests
tac:
	make test_ac

# Run tab completion tests
.PHONY: test_complete
test_complete:
	$(CC) $(STD) $(test_flags) ./src/arena.c ./src/io/complete.c ./src/io/complete_programs.c ./src/io/bestline.c ./tests/io/complete_tests.c -o ./bin/complete_tests
	./bin/complete_tests
tco:
	make test_complete

# Run completion benchmarks: the time of autocompletions and of tab completion, with your PATH
.PHONY: bench_complete
bench_complete:
	$(CC) $(STD) $(release_flags) ./src/arena.c ./src/io/ac.c ./src/io/complete.c ./src/io/complete_programs.c ./src/io/bestline.c ./tests/bench/complete_bench.c -o ./bin/complete_bench
	./bin/complete_bench
bco:
	make bench_complete

# Run autocompletion fuzzer
fuzz_ac:
	chmod +x ./create_corpus_dirs.sh
	./create_corpus_dirs.sh
	clang-19 $(STD) $(fuzz_flags) ./tests/fuzz/ac_fuzzing.c ./src/arena.c ./src/io/ac.c -o ./bin/ac_fuzz
	./bin/ac_fuzz AUTOCOMPLETIONS_CORPUS/ -detect_leaks=0 -rss_limit_mb=8192 $(FUZZ_ARGS)
fac:
	make fuzz_ac

# Run autocompletions benchmarks
bench_ac:
	$(CC) $(STD) $(test_flags) -DNDEBUG ./src/arena.c ./src/io/ac.c ./tests/bench/ac_bench.c -o ./bin/ac_bench
	hyperfine --warmup 1000 --shell=none './bin/ac_bench'
bac:
	make bench_ac

bench_acr:
	$(CC) $(STD) $(release_flags) -DNDEBUG ./src/arena.c ./src/io/ac.c ./tests/bench/ac_bench.c -o ./bin/ac_bench
	hyperfine --warmup 1000 --shell=none './bin/ac_bench'
bacr:
	make bench_acr

bench_ac_tests:
	$(CC) $(STD) $(test_flags) -DNDEBUG ./src/arena.c ./src/io/ac.c ./tests/io/ac_tests.c -o ./bin/ac_tests
	hyperfine --warmup 1000 --shell=none './bin/ac_tests'
bact:
	make bench_ac_tests

# Run lexer tests
test_lex:
	$(CC) $(STD) $(test_flags) ./src/arena.c ./src/interpreter/lex.c ./src/interpreter/scan.c ./tests/interpreter/lex_tests.c -o ./bin/lex_tests
	./bin/lex_tests
tlx:
	make test_lex

# Run script tests (splitting scripts into commands for noninteractive mode)
test_script:
	$(CC) $(STD) $(test_flags) ./src/arena.c ./src/interpreter/lex.c ./src/interpreter/scan.c ./src/interpreter/parse.c ./src/interpreter/script.c ./tests/interpreter/script_tests.c -o ./bin/script_tests
	./bin/script_tests
tsc:
	make test_script

# Run noninteractive mode end to end tests (ncsh -c, script files, scripts on stdin) against a debug build
test_noninteractive:
	make -B debug
	./tests/noninteractive_tests.sh ./bin/ncsh
tni:
	make test_noninteractive

# Compare ncsh with bash: the same snippets through ncsh -c and bash -c (tests/compare/cases.sh, see BASH_PARITY.md)
test_compare:
	make debug
	./tests/compare/compare.sh ./bin/ncsh
tcmp:
	make test_compare

# Run lexer fuzzer
# Fuzz noninteractive mode: split scripts into commands, then lex and parse them (nothing is run)
fuzz_script:
	chmod +x ./create_corpus_dirs.sh
	./create_corpus_dirs.sh
	clang-19 $(STD) $(fuzz_flags) $(TTYIO_IN) ./tests/fuzz/script_fuzzing.c ./src/arena.c ./src/alias.c ./src/env.c ./src/hash.c ./src/interpreter/lex.c ./src/interpreter/scan.c ./src/interpreter/parse.c ./src/interpreter/script.c -o ./bin/script_fuzz
	./bin/script_fuzz $(CURDIR)/tests/fuzz/corpus/script/ -artifact_prefix=$(CURDIR)/ -detect_leaks=0 -rss_limit_mb=4096 $(FUZZ_ARGS)
fsc:
	make fuzz_script

fuzz_lex:
	chmod +x ./create_corpus_dirs.sh
	./create_corpus_dirs.sh
	clang-19 $(STD) $(fuzz_flags) ./tests/fuzz/lex_fuzzing.c ./src/arena.c ./src/interpreter/lex.c ./src/interpreter/scan.c -o ./bin/lex_fuzz
	./bin/lex_fuzz LEXER_CORPUS/ -detect_leaks=0 -rss_limit_mb=4096 $(FUZZ_ARGS)
fp:
	make fuzz_lex

# Run parser tests
.PHONY: test_parse
test_parse:
	$(CC) $(STD) $(test_flags) ./src/arena.c ./src/interpreter/lex.c ./src/interpreter/scan.c ./src/interpreter/parse.c ./tests/interpreter/parse_tests.c -o ./bin/parse_tests
	./bin/parse_tests
.PHONY: tp
tp:
	make test_parse

bench_parse:
	$(CC) $(STD) $(test_flags) ./src/arena.c ./src/interpreter/lex.c ./src/interpreter/scan.c ./src/interpreter/parse.c ./tests/interpreter/parse_tests.c -o ./bin/parse_tests
	hyperfine --warmup 1000 --shell=none './bin/parse_tests'
bp:
	make bench_parse

# Run z tests
test_z:
	$(CC) $(STD) $(test_flags) -DTTY_USE_NEWLINE_FB $(TTYIO_IN) ./src/arena.c ./src/z/fzf.c ./src/z/z.c ./tests/z/z_tests.c -o ./bin/z_tests
	./bin/z_tests
tz:
	make test_z

# Run z benchmarks: the time of each part of z with a full database
.PHONY: bench_z
bench_z:
	$(CC) $(STD) $(release_flags) -DTTY_USE_NEWLINE_FB $(TTYIO_IN) ./src/arena.c ./src/z/fzf.c ./src/z/z.c ./tests/bench/z_bench.c -o ./bin/z_bench
	./bin/z_bench
bz:
	make bench_z

# Run z fuzzer
fuzz_z:
	chmod +x ./create_corpus_dirs.sh
	./create_corpus_dirs.sh
	clang-19 $(STD) $(fuzz_flags) $(TTYIO_IN) ./src/arena.c ./tests/fuzz/z_fuzzing.c ./src/z/fzf.c ./src/z/z.c -o ./bin/z_fuzz
	./bin/z_fuzz Z_CORPUS/ -detect_leaks=0 -rss_limit_mb=8192 $(FUZZ_ARGS)
fz:
	make fuzz_z

# Run z add fuzzer
fuzz_z_add:
	chmod +x ./create_corpus_dirs.sh
	./create_corpus_dirs.sh
	clang-19 $(STD) $(fuzz_flags) $(TTYIO_IN) ./src/arena.c ./tests/fuzz/z_add_fuzzing.c ./src/z/fzf.c ./src/z/z.c -o ./bin/z_add_fuzz
	./bin/z_add_fuzz Z_ADD_CORPUS/ -detect_leaks=0 -rss_limit_mb=8192 $(FUZZ_ARGS)
fza:
	make fuzz_z_add

# Run fzf tests
test_fzf:
	$(CC) $(STD) -fsanitize=address,undefined,leak -g ./src/arena.c ./src/z/fzf.c ./tests/lib/examiner.c ./tests/z/fzf_tests.c -o ./bin/fzf_tests
	@LD_LIBRARY_PATH=/usr/local/lib:./bin/:${LD_LIBRARY_PATH} ./bin/fzf_tests
tf:
	make test_fzf

# Run alias tests
test_alias:
	$(CC) $(STD) $(test_flags) -DNCSH_HISTORY_TEST $(TTYIO_IN) ./src/arena.c ./src/alias.c ./src/hash.c ./tests/alias_tests.c -o ./bin/alias_tests
	./bin/alias_tests
tal:
	make test_alias

# Run arena tests
test_arena:
	$(CC) $(STD) $(test_flags) -DNCSH_HISTORY_TEST ./src/arena.c ./tests/arena_tests.c -o ./bin/arena_tests
	./bin/arena_tests
ta:
	make test_arena

# Run str tests
test_str:
	$(CC) $(STD) $(test_flags) ./src/arena.c ./tests/eskilib/str_tests.c -o ./bin/str_tests
	./bin/str_tests
ts:
	make test_str

.PHONY: bench_str
bench_str:
	$(CC) $(STD) $(release_flags) ./src/arena.c ./tests/bench/str_bench.c -o ./bin/str_bench
	hyperfine --warmup 10000 --shell=none './bin/str_bench'

# Run VM sanity tests


# Run $(( )) arithmetic tests
test_arith:
	$(CC) $(STD) $(test_flags) -DTTY_USE_NEWLINE_FB $(TTYIO_IN) ./src/arena.c ./src/env.c ./src/hash.c ./src/vars.c ./src/interpreter/arith.c ./tests/interpreter/arith_tests.c -o ./bin/arith_tests
	./bin/arith_tests
tari:
	make test_arith

# Run hash table tests
test_hash:
	$(CC) $(STD) $(test_flags) ./src/arena.c ./src/hash.c ./tests/hash_tests.c -o ./bin/hash_tests
	./bin/hash_tests
ths:
	make test_hash

# Run history file tests
test_history:
	$(CC) $(STD) $(test_flags) ./src/io/history.c ./tests/io/history_tests.c -o ./bin/history_tests
	./bin/history_tests
thi:
	make test_history

# Run exec tests: commands run by the executor, checked through the shell's variables and exit status
test_exec:
	$(CC) $(STD) $(test_flags) -DTTY_USE_NEWLINE_FB $(TTYIO_IN) $(interp_sources) ./tests/interpreter/exec_tests.c -o ./bin/exec_tests
	./bin/exec_tests

# Run job table tests
.PHONY: test_scan
test_scan:
	$(CC) $(STD) $(test_flags) ./src/arena.c ./src/interpreter/scan.c ./tests/interpreter/scan_tests.c -o ./bin/scan_tests
	./bin/scan_tests

.PHONY: test_more
test_more:
	$(CC) $(STD) $(test_flags) -DTTY_USE_NEWLINE_FB $(TTYIO_IN) $(interp_sources) ./tests/interpreter/more_tests.c -o ./bin/more_tests
	./bin/more_tests

.PHONY: test_jobs
test_jobs:
	$(CC) $(STD) $(test_flags) -DTTY_USE_NEWLINE_FB $(TTYIO_IN) $(interp_sources) ./tests/interpreter/jobs_tests.c -o ./bin/jobs_tests
	./bin/jobs_tests

# Run variable, array and associative array tests
.PHONY: test_vars
test_vars:
	$(CC) $(STD) $(test_flags) -DTTY_USE_NEWLINE_FB $(TTYIO_IN) $(interp_sources) ./tests/vars_tests.c -o ./bin/vars_tests
	./bin/vars_tests
tex:
	make test_exec
	make test_jobs
	make test_scan
	make test_more
	make test_vars

# Run environment tests
test_env:
	$(CC) $(STD) $(test_flags) ./src/arena.c ./src/env.c ./src/hash.c ./tests/env_tests.c -o ./bin/env_tests
	./bin/env_tests
ten:
	make test_env

# Run conf tests
test_conf:
	$(CC) $(STD) $(test_flags) $(TTYIO_IN) ./src/arena.c ./src/alias.c ./src/env.c ./src/hash.c ./src/vars.c ./src/conf.c ./src/eskilib/efile.c ./tests/conf_tests.c -o ./bin/conf_tests
	./bin/conf_tests
tc:
	make test_conf

# Run lexer + parser fuzzer
# (there is no interpreter fuzzer: it would execute the fuzzed input as shell commands, it reuses its corpus)
fuzz_parse:
	chmod +x ./create_corpus_dirs.sh
	./create_corpus_dirs.sh
	clang-19 $(STD) $(fuzz_flags) $(TTYIO_IN) ./tests/fuzz/parse_fuzzing.c ./src/arena.c ./src/alias.c ./src/env.c ./src/hash.c ./src/interpreter/lex.c ./src/interpreter/scan.c ./src/interpreter/parse.c -o ./bin/parse_fuzz
	./bin/parse_fuzz INTERPRETER_CORPUS/ -detect_leaks=0 -rss_limit_mb=8192 $(FUZZ_ARGS)
fpa:
	make fuzz_parse

# Run history loading + autocompletion hints fuzzer
fuzz_history:
	chmod +x ./create_corpus_dirs.sh
	./create_corpus_dirs.sh
	clang-19 $(STD) $(fuzz_flags) ./tests/fuzz/history_fuzzing.c ./src/arena.c ./src/io/ac.c ./src/io/bestline.c -o ./bin/history_fuzz
	./bin/history_fuzz HISTORY_CORPUS/ -detect_leaks=0 -rss_limit_mb=8192 $(FUZZ_ARGS)
fh:
	make fuzz_history

# Run ncsh-bash fuzzer (prompts, hints, tab completion)
fuzz_ncsh_bash: $(bash_init_header)
	chmod +x ./create_corpus_dirs.sh
	./create_corpus_dirs.sh
	clang-19 $(STD) $(fuzz_flags) -Iobj -DTTY_USE_NEWLINE_FB $(TTYIO_DEFINES) ./tests/fuzz/ncsh_bash_fuzzing.c $(bash_test_sources) $(TTYIO_FILES) -o ./bin/ncsh_bash_fuzz
	./bin/ncsh_bash_fuzz $(CURDIR)/tests/fuzz/corpus/ncsh_bash/ -artifact_prefix=$(CURDIR)/ -detect_leaks=0 -rss_limit_mb=8192 $(FUZZ_ARGS)
fnb:
	make fuzz_ncsh_bash

interp_sources = ./src/arena.c ./src/interpreter/lex.c ./src/interpreter/scan.c ./src/eskilib/efile.c ./src/io/bestline.c ./src/z/fzf.c ./src/z/z.c ./src/env.c ./src/hash.c ./src/alias.c ./src/conf.c ./src/vars.c ./src/io/prompt.c ./src/interpreter/parse.c ./src/interpreter/builtins.c ./src/interpreter/exec.c ./src/interpreter/fc.c ./src/interpreter/glob.c ./src/interpreter/more.c ./src/interpreter/ps1.c ./src/interpreter/shopt.c ./src/interpreter/jobs.c ./src/interpreter/test.c ./src/interpreter/printf.c ./src/interpreter/word.c ./src/interpreter/arith.c ./src/interpreter/interpreter.c ./src/interpreter/script.c

# Run variable/home/glob/alias expansion fuzzer
fuzz_expand:
	chmod +x ./create_corpus_dirs.sh
	./create_corpus_dirs.sh
	clang-19 $(STD) $(fuzz_flags) $(TTYIO_IN) ./tests/fuzz/expand_fuzzing.c $(interp_sources) -o ./bin/expand_fuzz
	./bin/expand_fuzz tests/fuzz/corpus/expand/ INTERPRETER_CORPUS/ -detect_leaks=0 -rss_limit_mb=8192 $(FUZZ_ARGS)
fex:
	make fuzz_expand

# Run math expression and condition fuzzer
fuzz_vm_math:
	chmod +x ./create_corpus_dirs.sh
	./create_corpus_dirs.sh
	clang-19 $(STD) $(fuzz_flags) $(TTYIO_IN) ./tests/fuzz/vm_math_fuzzing.c $(interp_sources) -o ./bin/vm_math_fuzz
	./bin/vm_math_fuzz tests/fuzz/corpus/vm_math/ -detect_leaks=0 -rss_limit_mb=8192 -close_fd_mask=2 $(FUZZ_ARGS)
fvm:
	make fuzz_vm_math

# Run rc file (ncshrc) processing fuzzer
fuzz_conf:
	chmod +x ./create_corpus_dirs.sh
	./create_corpus_dirs.sh
	clang-19 $(STD) $(fuzz_flags) $(TTYIO_IN) ./tests/fuzz/conf_fuzzing.c ./src/arena.c ./src/alias.c ./src/env.c ./src/hash.c ./src/vars.c ./src/conf.c ./src/eskilib/efile.c -o ./bin/conf_fuzz
	./bin/conf_fuzz tests/fuzz/corpus/conf/ -detect_leaks=0 -rss_limit_mb=8192 $(FUZZ_ARGS)
fcf:
	make fuzz_conf

# Build every fuzzer and run each one briefly, catches fuzzers that stopped building and shallow crashes.
# FUZZ_TIME: seconds per fuzzer.
FUZZ_TIME ?= 10
.PHONY: fuzz_smoke
fuzz_smoke:
	make fuzz_ac FUZZ_ARGS="-max_total_time=$(FUZZ_TIME)"
	make fuzz_lex FUZZ_ARGS="-max_total_time=$(FUZZ_TIME)"
	make fuzz_parse FUZZ_ARGS="-max_total_time=$(FUZZ_TIME)"
	make fuzz_z FUZZ_ARGS="-max_total_time=$(FUZZ_TIME)"
	make fuzz_z_add FUZZ_ARGS="-max_total_time=$(FUZZ_TIME)"
	make fuzz_history FUZZ_ARGS="-max_total_time=$(FUZZ_TIME)"
	make fuzz_ncsh_bash FUZZ_ARGS="-max_total_time=$(FUZZ_TIME)"
	make fuzz_expand FUZZ_ARGS="-max_total_time=$(FUZZ_TIME)"
	make fuzz_vm_math FUZZ_ARGS="-max_total_time=$(FUZZ_TIME)"
	make fuzz_conf FUZZ_ARGS="-max_total_time=$(FUZZ_TIME)"
	make fuzz_script FUZZ_ARGS="-max_total_time=$(FUZZ_TIME)"
fs:
	make fuzz_smoke

# Format the project
clang_format:
	find . -regex '.*\.\(c\|h\)' -exec clang-format -style=file -i {} \;
cf:
	make clang_format

# Perform static analysis on the project
.PHONY: scan_build
scan_build:
	scan-build-19 -analyze-headers make

.PHONY: checksec
checksec:
	checksec --file=./bin/ncsh --output=json

.PHONY: dumpdot
dumpdot:
	$(CC) $(STD) $(test_flags) ./src/arena.c ./src/io/ac.c ./src/io/bestline.c ./tests/io/ac_dump_dot.c -o ./bin/ac_dump_dot
	./bin/ac_dump_dot
	dot -Tpng trie -o trie.png
	dot -Tsvg trie -o trie.svg

# Clean-up
.PHONY: clean
clean:
	rm -f $(bash_target) $(bash_init_header)
	rm -f $(target) $(objects) $(objects:.o=.d)
.PHONY: cl
cl :
	make clean

# obj/*.gcno obj/*.gcda
