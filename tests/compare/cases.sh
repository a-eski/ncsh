# Cases for compare.sh: ncsh against bash. See BASH_PARITY.md.
# same: must match bash. xfail: a known difference, change it to same when it's fixed.
# The working directory has a.txt, b.txt and c.md.
# shellcheck shell=bash disable=SC2016

# basics
same 'echo hi'
same 'echo one; echo two'
same 'true && echo and'
same 'false || echo or'
same 'false'
same 'exit 3'
same 'printf "b\na\n" | sort'
same 'if [ 1 -eq 1 ]; then echo yes; else echo no; fi'
same 'for f in a b c; do echo $f; done'
same 'X=0; while [ $X -lt 2 ]; do echo $X; X=$(($X + 1)); done'
same 'nosuchcommand_compare'

# quoting
same 'echo "a  b"'
same "echo 'a  b'"
same 'echo a"b"c'
same "echo 'a;b' \"c|d\" 'e&f'"
same "echo 'it''s'"
same 'echo "it'"'"'s"'
same 'echo "a'"'"'b"'
same 'echo a\ b'
same 'echo \$HOME'
same 'echo "\$HOME"'
same "echo '\$HOME'"
same 'echo "a\\b"'
same 'echo "a\"b"'
same "echo ''"
same 'echo ""'
same 'echo a "" b'
same 'echo x=1'
same 'echo a=b=c'
same 'echo "if" then'

# parameters
same 'X=5; echo $X'
same 'X=5; echo "$X"'
same 'X=5; echo ${X}'
same 'X=5; echo "${X}y"'
same 'X=5; echo $Xy'
same "X=5; echo '\$X'"
same 'echo $HOME' # the harness sets HOME
same 'echo "$HOME/x"'
same 'echo $UNSET_VARIABLE end'
same 'echo "$UNSET_VARIABLE" end'
same 'false; echo $?'
same 'true; echo $?'
same 'echo $#'
same 'X="a b"; echo "$X"'
same 'X="a   b"; echo $X'
same 'X="a   b"; echo "$X"'
same 'X=""; echo a $X b'
same 'X="a b"; for i in $X; do echo $i; done'
same 'X="*.txt"; echo $X'
same 'X="*.txt"; echo "$X"'
same 'X=a; X=b; echo $X'
same 'X=hello; echo ${#X}'
same 'echo ${UNSET_VARIABLE:-default}'
same 'X=set; echo ${X:-default}'
same 'X=; echo ${X:-default} ${X-default}'
same 'echo ${UNSET_VARIABLE:=assigned}; echo $UNSET_VARIABLE'
same 'X=set; echo ${X:+alt} ${UNSET_VARIABLE:+alt}'
same 'X=file.tar.gz; echo ${X%.*} ${X%%.*} ${X#*.} ${X##*.}'
same 'X=/a/b/c; echo ${X##*/}'
same 'echo ${UNSET_VARIABLE:?missing}; echo not printed'
same 'X="a b"; echo "${X:-d}"'
same 'X=5 sh -c "echo \$X"'
same 'echo $$ > /dev/null'

# positional parameters

same 'set -- a b c; echo $# $1 $3'
same 'set -- a "b c"; for i in "$@"; do echo $i; done'
same 'set -- a "b c"; for i in $@; do echo $i; done'
same 'set -- a "b c"; echo "$*"'
same 'set -- a b c; shift; echo $@'

# globbing
same 'echo *.txt'
same 'echo "*.txt"'
same "echo '*.txt'"
same 'echo \*.txt'
same 'echo *.none'
same 'echo ?.md'
same 'echo [ab].txt'

# tilde
same 'echo ~ | sed "s|$HOME|HOME|"'
same 'echo "~"'
same 'echo ~/x | sed "s|$HOME|HOME|"'

# command substitution and arithmetic (2b)
same 'echo $(echo hi)'
same 'echo "$(echo a  b)"'
same 'X=$(printf "a\n\n"); echo "[$X]"'
same 'echo `echo hi`'
same 'echo $((1 + 2 * 3))'
same 'X=2; echo $((X * 4)) $(( $X + 1 ))'
same 'echo $(( (1 + 2) * 3 )) $((7 / 2)) $((7 % 3)) $((2 ** 10))'

# more parameter forms and quoting
same 'echo ${#}'
same 'set --; for i in "$@"; do echo x; done; echo end'
same 'set --; echo "[$@]" "[$*]"'
same 'set -- "" ""; echo $#; for i in "$@"; do echo "[$i]"; done'
same 'X=abcabc; echo ${X%%b*} ${X%b*} ${X#*b} ${X##*b}'
same 'X="a*b"; echo ${X#"a*"} ${X#a\*}'
same 'IFS=:; X="a:b::c"; for i in $X; do echo "[$i]"; done'
same 'IFS=; X="a b"; for i in $X; do echo "[$i]"; done'
same 'X="  a  b  "; for i in $X; do echo "[$i]"; done'
same 'A=1 B=2; echo $A$B'
same 'X=5 true; echo "[$X]"'
same 'X=1; X=$X$X; echo $X'
same 'echo "a\$b" "a\`b" "a\\b" "a\nb"'
same "echo 'a\\b'"
same 'echo \"a\"'
same 'echo "${UNSET_VARIABLE-"a b"}"'
same 'X=; echo ${X:+set} ${X+set}'

# command substitution
same 'echo $(echo $(echo nested))'
same 'echo "$(echo "a  b")"'
same 'X=$(echo a; echo b); echo "$X"'
same 'echo $(echo "a  b")'
same 'X=$(false); echo $?'
same 'X=$(exit 3); echo $?'
same 'echo "$(echo hi)" `echo there`'
same 'echo $(echo a)b$(echo c)'
same 'echo "$(printf "%s\n" a b)"'
same 'for f in $(echo a b c); do echo $f; done'

# arithmetic
same 'X=5; echo $((X++)) $X $((++X)) $X'
same 'echo $((1 + (2 * 3)))'
same 'X=3; echo $(( X > 2 ? 10 : 20 ))'
same 'echo $((0x10 + 010 + 2#11))'
same 'echo $((-5 / 2)) $((-5 % 2))'
same 'X=4; Y=$((X * X)); echo $Y'
same 'echo $((1 / 0)); echo not printed'
same 'i=0; while [ $i -lt 3 ]; do echo $i; i=$((i + 1)); done'

# remaining expansions (2c)
same 'X=abcdef; echo "${X:2}" "${X:2:2}" "${X: -2}" "${X:(-2):1}" "${X:1:-1}" "[${X:10}]" "[${X: -10}]"'
same 'X=abcdef; N=1; echo ${X:N+1:N}; echo ${X::2}'
same 'X=abcdef; echo ${X:2:-5}; echo after'
same 'set -- a b c d; echo "${@:2}" "|" "${@: -1}" "|" ${*:2:2}; printf "[%s]" "${@:2:2}"; echo'
same 'set -- a b; echo "[${@:5}]" "[${@: -5}]" "${@:1:1}"'
same 'X=hello.world.txt; echo ${X/o/0} ${X//o/0} ${X/#h/H} ${X/%txt/md} ${X/o} ${X//[lo]/}'
same 'X=hello.world.txt; echo ${X/x*/Q} ${X/*./&&} ${X/l/\&} ${X/l/"&"} "${X/l/&&}" "${X/l/\&}"'
same 'Y=; Z=abc; echo "[${Y/*/-}] [${Y//*/-}] ${Z/#/-} ${Z/%/-} ${Z//?/<&>} ${Z/*/x} ${Z//}"'
same 'X=abcabc; P=b; R=x; echo ${X/$P/$R} ${X//"b"/y} "${X//b/ }"'
same 'X="hello World"; echo "${X^} ${X^^} ${X,} ${X,,} ${X^^[lo]} ${X^[h]} ${X,,[W]}"'
same 'set -- ab cd; echo "${@^}"; printf "[%s]" "${@/b/X}" "${@#?}" "${*%d}"; echo'
same "echo \$'a\\tb\\n' \$'\\x41\\101\\'q' \"\$'x'\" | od -c"
same "echo \$'a\\0b'c \$'\\cA\\q\\\"\\e' | od -c"
same "X=\$'a b'; echo \"[\$X]\"; echo \$'it''s'"
same 'echo a=~ a=~/x b:~ c=x:~:y "d=~"'
same 'X=~:~/a; echo $X; Y=a:~; echo $Y; Z=~/bin:~root:"~"; echo $Z'

same 'echo "$(for i in 1 2; do echo "i$i"; done)"; echo $(for i in a b; do echo $i; done)'
same 'X=$(echo a
echo b); echo "$X"'
same 'Y="$(for i in 1 2; do
  echo "i$i"
done)"; echo $Y'
same "echo \$'multi
line'"

# arithmetic command and C style for (2b)
same 'x=2; ((x++, y = x * 2)); echo $x $y'
same '((0)); echo $?; ((5)); echo $?; (( )); echo $?; ((1 / 0)); echo $?'
same 'for ((i = 0; i < 3; i++)); do echo $i; done'
same 'for ((j = 0; j < 2; j++)) do echo j$j; done'
same 'for ((i = 10; i > 0; i -= 3)); do echo $i; done'
same 'for ((i = 5; ; i++)); do exit $i; done'
same 'n=3; for ((i = n * 2; i > n; i--)); do echo $i; done'
same 'for ((i = 1 / 0; ; )); do echo x; done; echo after'
same 'if ((1 < 2)); then echo yes; fi; if ((2 < 1)); then echo no; else echo else; fi'
same 'while ((n < 3)); do ((n++)); done; echo $n'
same 'i=6; while ((i)); do ((i -= 2)); echo $i; done'
same '((x = 3)) && echo and; ((0)) || echo or'
same 'X="1 + 2"; ((Y = X * 2)); echo $Y'

# loops keep going when a command in the body fails
same 'n=0; while [ $n -lt 3 ]; do n=$((n + 1)); false; echo $n; done'
same 'for i in 1 2; do ls /nonexistent; done; echo $?'
same 'for ((i = 0; i < 2; i++)); do ls /nonexistent; done; echo $?'

# known differences, see BASH_PARITY.md. Change xfail to same when one is fixed.
same 'echo ~root'
xfail 'if true; then echo a; echo b; fi'                 # 3: several commands in if bodies
xfail 'for i in 1 2; do echo $i; echo x; done'           # 3: several commands in for bodies
xfail 'f() { echo in f; }; f'                            # 3: functions
xfail 'case a in a) echo yes;; esac'                     # 3: case
xfail 'X=foo; if [ $X = foo ]; then echo yes; fi'        # 4: test with strings
xfail 'echo {a,b}'                                       # 4: brace expansion
same 'X=1; ((X++)); echo $X'
xfail 'cat <<EOF
here
EOF'                                                     # 3: here-documents
