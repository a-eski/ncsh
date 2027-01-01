#!/usr/bin/env bash
# Differential tests: run each snippet through ncsh -c and bash -c, compare stdout and the exit status.
# Usage: tests/compare/compare.sh [path to ncsh] [path to cases file]
#   defaults: ./bin/ncsh, tests/compare/cases.sh
#
# The cases file is a bash script that calls:
#   same 'snippet'    ncsh must match bash
#   xfail 'snippet'   a known difference (see BASH_PARITY.md). Fails when it starts matching, so it gets promoted.
# Both run with a clean environment (HOME, PATH, TERM=dumb) in an empty temporary directory.

NCSH=$(realpath "${1:-./bin/ncsh}")
CASES=$(realpath "${2:-$(dirname "$0")/cases.sh}")
BASH_BIN=$(command -v bash)
TMP=$(mktemp -d)
trap 'rm -rf "$TMP"' EXIT

passed=0
failed=0
xfailed=0
xpassed=0

# run_in SHELL SNIPPET: prints stdout, then a line with the exit status
run_in() {
    local dir="$TMP/run"
    rm -rf "$dir"
    mkdir -p "$dir/home"
    (
        cd "$dir" || exit 1
        touch a.txt b.txt c.md
        # SIGINT and SIGQUIT are ignored when the tests run in the background, and a shell can't change that
        env -i --default-signal=INT,QUIT HOME="$dir/home" PATH="$PATH" TERM=dumb "$1" -c "$2" 2>/dev/null
        echo "[status $?]"
    ) 2>/dev/null # bash prints which signal ended a shell
}

# compare SNIPPET: sets out_ncsh and out_bash, returns 0 when they match
compare() {
    out_bash=$(run_in "$BASH_BIN" "$1")
    out_ncsh=$(run_in "$NCSH" "$1")
    [[ "$out_ncsh" == "$out_bash" ]]
}

show() {
    echo "  snippet: $1"
    echo "  bash: $(printf '%q' "$out_bash")"
    echo "  ncsh: $(printf '%q' "$out_ncsh")"
}

same() {
    if compare "$1"; then
        passed=$((passed + 1))
    else
        failed=$((failed + 1))
        echo "FAILED"
        show "$1"
    fi
}

xfail() {
    if compare "$1"; then
        xpassed=$((xpassed + 1))
        echo "XPASS (now matches bash, change xfail to same)"
        show "$1"
    else
        xfailed=$((xfailed + 1))
    fi
}

# shellcheck source=cases.sh
source "$CASES"

echo "compare tests: $passed passed, $failed failed, $xfailed known differences (xfail), $xpassed xpass"
[[ $failed -eq 0 && $xpassed -eq 0 ]]
