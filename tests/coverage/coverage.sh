#!/usr/bin/env bash
# make coverage: line coverage of the shell from the unit tests and the end to end tests together.
# ncsh is built with --coverage, the end to end tests run it (scripts, comparisons with bash, the interactive tests),
# then the unit tests are linked with the same object files, so all the counts add up in obj/*.gcda.
# Prints the coverage of each source file and the functions that never ran.
set -e
cd "$(dirname "$0")/../.."

COV="-std=c2x -O0 -g --coverage -DNCSH_COVERAGE -DNDEBUG"
rm -f obj/*.o obj/*.d obj/*.gcda obj/*.gcno
make -j8 CFLAGS="$COV" > /dev/null

echo "== end to end"
tests/noninteractive_tests.sh ./bin/ncsh | tail -1
tests/compare/compare.sh ./bin/ncsh | tail -1
python3 tests/interactive_tests.py ./bin/ncsh | tail -1

echo "== unit"
objs=$(ls obj/*.o | grep -v '/main\.o$')
# (not the z tests: they need z.c built with -DZ_TEST, or they'd use the real z database)
for t in interpreter/lex interpreter/parse interpreter/script interpreter/arith interpreter/exec interpreter/jobs interpreter/scan interpreter/more vars alias conf env hash \
         io/ac eskilib/str arena; do
    name=$(basename "$t")
    # shellcheck disable=SC2086
    cc $COV -DTTY_USE_NEWLINE_FB "tests/${t}_tests.c" tests/coverage/globals.c $objs -o "bin/${name}_tests_cov"
    "./bin/${name}_tests_cov" 2>/dev/null | grep -a "Finished tests" | sed 's/\x1b\[[0-9;]*m//g'
    rm -f "bin/${name}_tests_cov"
done

echo "== line coverage"
cd obj
for o in *.o; do
    src=$(gcov -n "$o" 2>/dev/null | grep -m1 "^File '.*\.c'" | sed "s/File '//; s/'//")
    lines=$(gcov -n "$o" 2>/dev/null | grep -m1 -A1 "^File '.*\.c'" | grep Lines | sed 's/Lines executed://')
    [ -n "$src" ] && printf "%-36s %s\n" "${src#../}" "$lines"
done | sort

echo "== functions that never ran (interpreter)"
for o in exec parse lex word arith test printf jobs script interpreter builtins; do
    never=$(gcov -n -f "$o.o" 2>/dev/null | grep -B1 "Lines executed:0.00%" | grep "^Function" |
            sed "s/Function '//; s/'//" | grep -v "^\(sb_add\|sbuf_\|estr\|numtostr\|signal_\)" | tr '\n' ' ')
    [ -n "$never" ] && echo "$o: $never"
done
true
