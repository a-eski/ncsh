#!/usr/bin/env bash
# End to end tests for noninteractive mode: ncsh -c, script files, scripts on stdin.
# Checks stdout and the exit status of the real ncsh binary.
# Usage: tests/noninteractive_tests.sh [path to ncsh], defaults to ./bin/ncsh

NCSH=$(realpath "${1:-./bin/ncsh}")
TMP=$(mktemp -d)
trap 'rm -rf "$TMP"' EXIT
cd "$TMP" || exit 1

passed=0
failed=0

# check NAME EXPECTED_STDOUT EXPECTED_STATUS COMMAND...
check() {
    local name=$1 expected_out=$2 expected_status=$3
    shift 3
    local out status
    out=$("$@" 2>"$TMP/stderr")
    status=$?
    if [[ "$out" == "$expected_out" && $status -eq $expected_status ]]; then
        passed=$((passed + 1))
    else
        failed=$((failed + 1))
        echo "FAILED: $name"
        echo "  expected status $expected_status, got $status"
        echo "  expected stdout: $(printf '%q' "$expected_out")"
        echo "  got stdout:      $(printf '%q' "$out")"
        echo "  stderr: $(head -c 2000 "$TMP/stderr")"
    fi
}

# check_stderr NAME PATTERN COMMAND...: stderr contains PATTERN
check_stderr() {
    local name=$1 pattern=$2
    shift 2
    "$@" >/dev/null 2>"$TMP/stderr"
    if grep -q -- "$pattern" "$TMP/stderr"; then
        passed=$((passed + 1))
    else
        failed=$((failed + 1))
        echo "FAILED: $name"
        echo "  expected stderr to contain: $pattern"
        echo "  stderr: $(head -c 2000 "$TMP/stderr")"
    fi
}

# -c and exit statuses
check "-c echo" "hi" 0 "$NCSH" -c 'echo hi'
check "-c false" "" 1 "$NCSH" -c 'false'
check "-c true" "" 0 "$NCSH" -c 'true'
check "exit status 2 of a command" "" 2 "$NCSH" -c "sh -c 'exit 2'"
check "exit status 3 of a command" "" 3 "$NCSH" -c "sh -c 'exit 3'"
check "exit N" "" 3 "$NCSH" -c 'exit 3; echo not printed'
check "exit uses last status" "" 1 "$NCSH" -c 'false; exit'
check "exit uses last status from earlier line" "" 1 "$NCSH" -c 'false
exit'
check "exit 256 wraps" "" 0 "$NCSH" -c 'exit 256'
check "exit non-numeric" "" 2 "$NCSH" -c 'exit foo'
check_stderr "exit non-numeric message" "numeric argument required" "$NCSH" -c 'exit foo'
check "command not found" "" 127 "$NCSH" -c 'nosuchcommand_ncsh_test'
printf 'kill -TERM $$\n' > killself.sh
check "killed by a signal" "" 143 "$NCSH" -c "sh $TMP/killself.sh"

# separators and conditionals
check "semicolons" $'one\ntwo\nthree' 0 "$NCSH" -c 'echo one; echo two; echo three'
check "trailing semicolon" "a" 0 "$NCSH" -c 'echo a;'
check "and" "and" 0 "$NCSH" -c 'true && echo and'
check "or" "or" 0 "$NCSH" -c 'false || echo or'
check "and short circuit then next command" "after" 0 "$NCSH" -c 'false && echo no; echo after'
check "status of last command" "" 1 "$NCSH" -c 'true; false'
check "pipe" $'a\nb' 0 "$NCSH" -c 'printf "b\na\n" | sort'
check "builtin and external output order" $'1\n2\n3' 0 "$NCSH" -c 'echo 1; printf "2\n"; echo 3'
check "if" "yes" 0 "$NCSH" -c 'if [ 1 -eq 1 ]; then echo yes; else echo no; fi'
check "if else" "no" 0 "$NCSH" -c 'if [ 1 -eq 2 ]; then echo yes; else echo no; fi'
check "if then more commands" $'yes\nafter' 0 "$NCSH" -c 'if [ 1 -eq 1 ]; then echo yes; fi; echo after'
check "for each" $'a\nb' 0 "$NCSH" -c 'for f in a b; do echo $f; done'
check "for status is last body command" "" 1 "$NCSH" -c 'for f in a; do false; done'
check "if without a branch taken" "" 0 "$NCSH" -c 'if [ 1 -eq 2 ]; then echo no; fi'
check "if status is the branch" "" 1 "$NCSH" -c 'if [ 1 -eq 1 ]; then false; fi'
check "while status" "" 0 "$NCSH" -c 'while [ 1 -eq 2 ]; do echo no; done'
check "for c style" $'1\n2\n3\nend' 0 "$NCSH" -c 'for ((i = 1; i <= 3; i++)); do echo $i; done; echo end'
check "while multiple commands" $'in\nin\nafter' 0 "$NCSH" -c 'X=0; while [ $X -lt 2 ]; do echo in; X=$(($X + 1)); done; echo after'
check "variables" "5" 0 "$NCSH" -c 'X=5; echo $X'
check "comments" "a#b" 0 "$NCSH" -c 'echo a#b # a comment | not a pipe'
check "redirection" "hi" 0 "$NCSH" -c "echo hi > $TMP/out.txt; cat $TMP/out.txt"
check "redirection failure continues" "b" 0 "$NCSH" -c 'cat < /nonexistent/file; echo b'
check "background job is quiet" "" 0 "$NCSH" -c 'sleep 0.1 &'
check "arithmetic assignment" "2 after" 0 "$NCSH" -c 'X=$((1 + 1)); echo $X after'
check "arithmetic error stops the script" "" 1 "$NCSH" -c 'echo $((1 / 0)); echo not printed'
check "command substitution status" "1" 0 "$NCSH" -c 'X=$(false); echo $?'
check_stderr "z is interactive only" "only available in interactive mode" "$NCSH" -c 'z somewhere'
check "z status" "" 1 "$NCSH" -c 'z somewhere'

# syntax errors: nothing on the line runs, status 2
check "syntax error runs nothing" "" 2 "$NCSH" -c 'echo not printed; if [ 1 -eq 1 ]; fi'
check "unterminated if" "" 2 "$NCSH" -c 'if [ 1 -eq 1 ]; then echo a'
check_stderr "unterminated message" "unexpected end of file" "$NCSH" -c 'if [ 1 -eq 1 ]; then echo a'
check "syntax error stops the script" "first" 2 "$NCSH" -c 'echo first
if [ 1 -eq 1 ]; fi
echo not printed'

# scripts
cat > script.sh <<'EOF'
#!/usr/bin/env ncsh
# a comment
echo "start # not a comment"
if [ 1 -eq 2 ]; then
    echo wrong
else
    echo else-branch   # trailing comment
fi

for i in 1 2 3
do
    echo item $i
done
X=5
echo x is $X
echo one \
  two
printf 'p\n' |
  wc -l
exit 4
echo unreachable
EOF
script_out=$'start # not a comment\nelse-branch\nitem 1\nitem 2\nitem 3\nx is 5\none two\n1'
check "script file" "$script_out" 4 "$NCSH" script.sh
check "script on stdin" "$script_out" 4 bash -c "\"$NCSH\" < script.sh"
check "script piped" "$script_out" 4 bash -c "cat script.sh | \"$NCSH\""
check "script from -" "$script_out" 4 bash -c "\"$NCSH\" - < script.sh"
check "crlf script" $'a\nb' 0 bash -c "printf 'echo a\r\necho b\r\n' | \"$NCSH\""
# a script on stdin is read as it runs: commands in it read the lines after them, like bash
check "stdin script with read" $'got [line one]\nline two' 0 bash -c "printf 'read a\nline one\necho \"got [\$a]\"\nhead -1\nline two\n' | \"$NCSH\""
check "stdin script here-document" $'body\nafter' 0 bash -c "printf 'cat <<EOF\nbody\nEOF\necho after\n' | \"$NCSH\""
check "set -e stops the script" "a" 1 "$NCSH" -c 'set -e; echo a; false; echo b'
check "EXIT trap at the end" $'a\nbye' 0 "$NCSH" -c 'trap "echo bye" EXIT; echo a'
check "EXIT trap after exit" $'bye' 4 "$NCSH" -c 'trap "echo bye" EXIT; exit 4; echo no'
check "EXIT trap in a script on stdin" "bye" 0 bash -c "printf 'trap \"echo bye\" EXIT\n' | \"$NCSH\""
check "background jobs read /dev/null" "" 0 bash -c "echo input | \"$NCSH\" -c 'cat & wait'"
# like bash 5.3: a job that ended before wait -n counts
check "wait -n for jobs that ended" $'5\n6\n6\n127' 0 "$NCSH" -c \
    '(exit 5) & sleep 0.1; wait -n; echo $?; (exit 6) & p=$!; sleep 0.1; wait -n $p; echo $?; wait $p; echo $?; wait -n; echo $?'
check "umask with the permissions of another class" $'0022\n0022\n0002' 0 "$NCSH" -c \
    'umask 023; umask o=g; umask; umask g-o; umask g=u; umask 027; umask g=u,o+g; umask 022; umask; umask g=u; umask' # bash 5.3
check "the name of the shell in a prompt" "ncsh" 0 "$NCSH" -c 'x="\s"; echo "${x@P}"'
check "PWD without an environment" "$PWD" 0 env -i "$NCSH" -c 'echo $PWD'
check "a broken exported function" "ok" 0 env 'BASH_FUNC_f%%=() { echo a; }; echo injected' "$NCSH" -c 'f 2>/dev/null; echo ok'
check "jobs and wait" $'[1]+  Running                 sleep 0.2 &\n0' 0 "$NCSH" -c 'sleep 0.2 & jobs; wait; echo $?'
check "set -u stops the script" "" 127 "$NCSH" -c 'set -u; echo $NOT_SET_ANYWHERE'

printf '#!%s\necho from shebang\nexit 7\n' "$NCSH" > shebang.sh
chmod +x shebang.sh
check "shebang" "from shebang" 7 ./shebang.sh

# positional parameters
printf 'echo $0 $# $1 "$2"\nshift\necho $@\n' > params.sh
check "script parameters" $'params.sh 2 a b c\nb c' 0 "$NCSH" params.sh a "b c"
check "-c parameters" $'name 2 a b c\nb c' 0 "$NCSH" -c 'echo $0 $# $1 "$2"; shift; echo $@' name a "b c"
printf 'echo $# $1\n' > stdin_params.sh
check "stdin parameters" "1 x" 0 bash -c "\"$NCSH\" - x < stdin_params.sh"

# more tokens than the lexer's old fixed limit of 128
{
    printf 'for i in 1; do echo'
    for n in $(seq 1 300); do printf ' w%s' "$n"; done
    printf '; done\n'
} > long.sh
check "long construct" "$(for n in $(seq 1 300); do printf 'w%s ' "$n"; done | sed 's/ $//')" 0 "$NCSH" long.sh

# loops reset their memory for every command: this ran out of memory after about 1000 iterations
check "long while loop" "20000" 0 "$NCSH" -c 'i=0; while [ $i -lt 20000 ]; do i=$((i + 1)); done; echo $i'
check "long for loop" "200010000" 0 "$NCSH" -c 'n=0; for i in $(seq 20000); do n=$((n + i)); done; echo $n'

# values larger than the 16 MB the arenas had
check "20 MB value" "20000000" 0 "$NCSH" -c 'x=$(head -c 20000000 /dev/zero | tr "\0" a); echo ${#x}'

# what a loop replaces is freed: the leak checker of the debug build fails these otherwise (exit status 23)
big='x=$(head -c 10000 /dev/zero | tr "\0" a)'
check "values are freed" "10002" 0 "$NCSH" -c "$big; for i in {1..20}; do y=\$x\$i; done; echo \${#y}"
check "array elements are freed" "10002 1" 0 "$NCSH" -c "$big; for i in {1..20}; do a[1]=\$x\$i; b=(\$x); done; echo \${#a[1]} \${#b[@]}"
check "associative array values are freed" "10002" 0 "$NCSH" -c "$big; declare -A m; for i in {1..20}; do m[k]=\$x\$i; done; echo \${#m[k]}"
check "locals are freed" "out" 0 "$NCSH" -c "$big; f() { local y=\$x z; z=\$y; }; y=out; for i in {1..20}; do f; done; echo \$y"
check "exported locals are freed" "out out" 0 "$NCSH" -c "$big; export y=out; f() { local y=\$x; }; for i in {1..20}; do f; y=2 true; done; echo \$y \$(printenv y)"
check "prefix assignments are freed" "out" 0 "$NCSH" -c "$big; y=out; for i in {1..20}; do y=\$x true; done; echo \$y"
check "positional parameters are freed" "2 10000" 0 "$NCSH" -c "$big; for i in {1..20}; do set -- b \"\$x\"; done; echo \$# \${#2}"
check "positional parameters of a function are freed" "1 q" 0 "$NCSH" -c "$big; f() { set -- \"\$x\"; shift; set -- \"\$x\"; }; set -- q; for i in {1..20}; do f 1; done; echo \$# \$1"

# many commands
seq 1 500 | sed 's/^/echo /' > many.sh
check "many commands" "$(seq 1 500)" 0 "$NCSH" many.sh

check "empty script" "" 0 bash -c ": | \"$NCSH\""
check "comment only script" "" 0 "$NCSH" -c '# nothing'

# command line
check "missing script" "" 127 "$NCSH" /nonexistent/script.sh
check_stderr "missing script message" "No such file or directory" "$NCSH" /nonexistent/script.sh
check "directory as script" "" 126 "$NCSH" "$TMP"
check "-c without argument" "" 2 "$NCSH" -c
check "invalid option" "" 2 "$NCSH" -Z
check "invalid option with others" "" 2 "$NCSH" -eZ -c 'echo no'

# options of the shell, alone and combined
check "-e" "a" 1 "$NCSH" -e -c 'echo a; false; echo b'
check "-ec" "a" 1 "$NCSH" -ec 'echo a; false; echo b'
check "-c with options after it" "a x" 1 "$NCSH" -c -e 'echo a $1; false; echo b' name x
check "-x" "a" 0 "$NCSH" -xc 'echo a'
check_stderr "-x traces" "+ echo a" "$NCSH" -x -c 'echo a'
check "-euo pipefail" "" 1 "$NCSH" -euo pipefail -c 'false | true; echo no'
check "+e" "b" 0 "$NCSH" -e +e -c 'false; echo b'
check "-o without a name" "" 2 "$NCSH" -o nope -c 'echo no'
check "-s with arguments" "2 b" 0 bash -c "echo 'echo \$# \$2' | \"$NCSH\" -s a b"
printf 'echo $1; false; echo no\n' > options.sh
check "options before a script" "arg" 1 "$NCSH" -e options.sh arg
check "builtin that can't write its output" "after 1" 0 "$NCSH" -c 'help > /dev/full; echo after $?'
check "echo that can't write its output" "after 1" 0 "$NCSH" -c 'echo x > /dev/full; echo after $?'

# login and interactive shells. HOME is a folder of the test, without a terminal
mkdir -p login/.config/ncsh
touch login/.hushlogin # no login banner from /etc/profile
printf 'PROFILE=home\necho profile\n' > login/.profile
printf 'alias hi="echo from rc"\nRC=rc\nhelp > /dev/full\nRC2=$RC2+\n' > login/.config/ncsh/ncshrc
in_home() { env -u XDG_CONFIG_HOME HOME="$TMP/login" "$@"; }
check "-l reads ~/.profile" $'profile\nhome' 0 in_home "$NCSH" -lc 'echo $PROFILE$RC'
check "--login" $'profile\nhome' 0 in_home "$NCSH" --login -c 'echo $PROFILE'
check "a login shell by its name" $'profile\nhome' 0 in_home bash -c "echo 'echo \$PROFILE' | exec -a -ncsh \"$NCSH\""
check "--noprofile" "[]" 0 in_home "$NCSH" -l --noprofile -c 'echo "[$PROFILE]"'
check "-i reads ncshrc, a failing builtin in it doesn't end it" $'from rc\nrc+' 0 in_home "$NCSH" -ic 'hi; echo $RC$RC2'
check "--norc" "[]" 0 in_home "$NCSH" -i --norc -c 'echo "[$RC]"'
check "-ilc" $'profile\nhomerc 3' 3 in_home "$NCSH" -ilc 'echo $PROFILE$RC 3; exit 3'
check "-i from a pipe" $'from rc\nx' 0 in_home bash -c "printf 'hi\necho x\n' | \"$NCSH\" -i"
check "-i without job control" $'1\nyes' 0 in_home "$NCSH" --norc -ic 'sleep 0.1 | false; echo $?; case $- in *m*) echo no;; *i*) echo yes;; esac'
check "no profile or ncshrc otherwise" "[]" 0 in_home "$NCSH" -c 'echo "[$PROFILE$RC]"'
printf 'if true; then\n' > login/.profile
check "a profile with a syntax error" "on" 0 in_home "$NCSH" -lc 'echo on'
printf 'PATH+=":$HOME/a"\nPATH+="$HOME/b"\nPATH+=/old/c\nPATH+=~/d\n' > login/.config/ncsh/ncshrc
check "PATH+= in ncshrc" "$TMP/login/a:$TMP/login/b:/old/c:$TMP/login/d" 0 in_home "$NCSH" -ic 'echo ${PATH#"'"$PATH"':"}'
printf 'ALIAS\r\nALIAS ll=echo "it'"'"'s"\r\nALIAS g=echo last' > login/.config/ncsh/ncshrc
check "ALIAS in an ncshrc with Windows line ends" $'it'"'"$'s\nlast' 0 in_home bash -c "printf 'll\ng\n' | \"$NCSH\" -i 2>/dev/null"
check "--version" "$("$NCSH" --version)" 0 "$NCSH" --version
check "--help" "$("$NCSH" --help)" 0 "$NCSH" --help

# environment: any number of variables (the table was fixed at 128 and a full one hung the shell)
many_vars=()
for ((i = 0; i < 1000; i++)); do many_vars+=("MANY_$i=v$i"); done
check "1000 environment variables" "v0 v999" 0 env "${many_vars[@]}" timeout 10 "$NCSH" -c 'echo $MANY_0 $MANY_999'
check "unset of many names" "done" 0 timeout 10 "$NCSH" -c 'unset $(seq -f "NAME_%g" 300); echo done'

# unicode escapes: UTF-8 whatever the locale, so not compared with bash
check "\$'\\u' escape" "c3 a9" 0 "$NCSH" -c "printf %s \$'\\u00e9' | od -An -tx1 | tr -s ' ' | sed 's/^ //'"
check "\$'\\U' escape" "f0 9f 98 80" 0 "$NCSH" -c "printf %s \$'\\U0001F600' | od -An -tx1 | tr -s ' ' | sed 's/^ //'"
check "\$'\\u' 3 bytes" "e2 82 ac" 0 "$NCSH" -c "printf %s \$'\\u20ac' | od -An -tx1 | tr -s ' ' | sed 's/^ //'"
check "printf \\u" "41 c3 a9 e2 82 ac f0 9f 98 80" 0 "$NCSH" -c 'printf "\u41\u00e9\u20ac\U0001F600" | od -An -tx1 | tr -s " " | sed "s/^ //"'
check "printf \\u without digits" '\u' 0 "$NCSH" -c 'printf "\u"'

# ncsh's own builtins
check "version builtin" "ncsh $("$NCSH" --version | head -1 | sed "s/.*: //")" 0 "$NCSH" -c 'version | head -1'
check "help builtin" "0" 0 "$NCSH" -c 'help > /dev/null; echo $?'
check "pwd builtin" "$TMP" 0 "$NCSH" -c "cd $TMP; pwd"
check "disable a builtin that changes the shell" $'[1]\n[]' 0 "$NCSH" -c \
    'x=1; disable unset >/dev/null; unset x 2>/dev/null; echo "[$x]"; enable unset >/dev/null; unset x; echo "[$x]"'
check "disable set and shift" $'127 127\n2' 0 "$NCSH" -c \
    'set -- 1 2; disable set >/dev/null; disable shift >/dev/null; set -- 3 2>/dev/null; a=$?; shift 2>/dev/null; echo $a $?; echo $#'
check "disable alias" 127 0 "$NCSH" -c 'disable alias >/dev/null; alias a=b 2>/dev/null; echo $?'
check "disable and enable a builtin" "disabled-echo" 0 "$NCSH" -c 'disable echo >/dev/null; echo disabled-echo; enable echo >/dev/null'
check "enable lists builtins" "1" 0 "$NCSH" -c 'enable | grep -cx exit'
check "z needs interactive mode" "" 1 "$NCSH" -c 'z'
check_stderr "z message" "only available in interactive mode" "$NCSH" -c 'z'
check "history needs interactive mode" "" 1 "$NCSH" -c 'history'
check "prompt without options" "1" 0 "$NCSH" -c "prompt | grep -c \"please pass in at least one option\""

# output that can't be written: a message, status 1, and nothing of it in the next command's output
for builtin in "type ls" umask "ulimit -n" "kill -l" "command -v ls" "export -p" alias "set -o"; do
    check "$builtin to a full disk" "1 next" 0 "$NCSH" -c "alias a=b; $builtin > /dev/full; echo \$? next"
    check_stderr "$builtin to a full disk, message" "write error: No space left on device" "$NCSH" -c "alias a=b; $builtin > /dev/full"
done
check_stderr "write error names the builtin" "ncsh: umask: write error: Bad file descriptor" "$NCSH" -c 'umask >&-'
check_stderr "printf write error" "ncsh: printf: write error: No space left on device" "$NCSH" -c 'printf hi > /dev/full'
check "one message for eval" "1" 0 bash -c '"$0" -c "eval type ls > /dev/full" 2>&1 | grep -c "write error"' "$NCSH"

# errors of the builtins name what's wrong
while IFS='|' read -r code message; do
    check_stderr "message: $code" "$message" "$NCSH" -c "$code"
done <<'EOF'
readonly r=1; for r in 2; do :; done|r: readonly variable
readonly r=1; printf -v r x|r: readonly variable
readonly r=1; r=2 env|r: readonly variable
printf -v 'a[' x|printf: `a\[': not a valid identifier
read 1x <<< a|read: `1x': not a valid identifier
mapfile -c 0 a <<< x|mapfile: 0: invalid callback quantum
mapfile -C|mapfile: -C: option requires an argument
umask u=r,|umask: `,': invalid symbolic mode character
umask 999|umask: 999: octal number out of range
ulimit -n x|ulimit: x: invalid number
ulimit -j|ulimit: -j: invalid option
hash nosuch|hash: nosuch: not found
hash -t nosuch|hash: nosuch: not found
shopt -s nosuch|shopt: nosuch: invalid shell option name
shopt -so nosuch|shopt: nosuch: invalid option name
shopt -su extglob|cannot set and unset
pushd|pushd: no other directory
popd|popd: directory stack empty
dirs +3|dirs: +3: directory stack index out of range
getopts a|getopts: usage
getopts a o -b|illegal option -- b
getopts a: o -a|option requires an argument -- a
let|let: expression expected
wait -p|wait: -p: option requires an argument
wait x|wait: `x': not a pid or valid job spec
wait 1|wait: pid 1 is not a child of this shell
fc -z|fc: -z: invalid option
suspend|suspend: cannot suspend
logout|logout: not login shell
builtin nosuch|builtin: nosuch: not a shell builtin
EOF

# variables of the environment that the shell itself uses
check_stderr "PS4 from the environment" "^> echo a" env PS4='> ' "$NCSH" -xc 'echo a'
check "PROMPT_DIRTRIM from the environment" ".../doc" 0 env PROMPT_DIRTRIM=1 "$NCSH" -c 'cd /usr/share/doc; p="\w"; echo ${p@P}'
check "IFS isn't taken from the environment of a prefix" "a:b" 0 "$NCSH" -c 'x=a:b; IFS=: true; echo $x'

# functions in the environment, from bash and from ncsh
check "function from bash" "hi there" 0 bash -c 'greet() { echo "hi $1"; }; export -f greet; "$0" -c "greet there"' "$NCSH"
check "function from ncsh" "hi there" 0 "$NCSH" -c "greet() { echo \"hi \$1\"; }; export -f greet; $NCSH -c 'greet there'"
check "nothing but a definition runs" "safe" 0 env 'BASH_FUNC_f%%=() { :; }; echo unsafe' "$NCSH" -c 'echo safe'

# nested deeper than the stack allows: an error, not a crash
nested() { printf "%0.s$1" {1..60000}; printf '%s' "$2"; printf "%0.s$3" {1..60000}; printf '%s\n' "$4"; }
for shape in '{ |:;| }|' '[[ ( |a| )| ]]' 'if |:;|then :; fi;|' '( |:| )|'; do
    IFS='|' read -r open middle close end <<<"$shape"
    [[ $open == '[[ ( ' ]] && { printf '[[ '; open='( '; } > nested.sh || : > nested.sh
    nested "$open" "$middle" "$close" "$end" >> nested.sh
    "$NCSH" nested.sh > /dev/null 2> nested.err
    status=$?
    check "nested too deeply: $open" "1" 0 bash -c "[ $status -le 2 ] && ! grep -q Sanitizer nested.err && echo 1"
done

echo "noninteractive tests: $passed passed, $failed failed"
[[ $failed -eq 0 ]]
