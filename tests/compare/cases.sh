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

# known differences, see BASH_PARITY.md. Change xfail to same when one is fixed.
same 'echo ~root'
xfail "echo \$'a\\tb'"                                   # 2c: ANSI-C quoting
xfail 'X=abcdef; echo ${X:1:3}'                          # 2c: substrings
xfail 'X=abcabc; echo ${X/b/x} ${X//b/x}'                # 2c: replacement
xfail 'X=abc; echo ${X^^}'                               # 2c: case conversion
xfail 'if true; then echo a; echo b; fi'                 # 3: several commands in if bodies
xfail 'for i in 1 2; do echo $i; echo x; done'           # 3: several commands in for bodies
xfail 'f() { echo in f; }; f'                            # 3: functions
xfail 'case a in a) echo yes;; esac'                     # 3: case
xfail 'X=foo; if [ $X = foo ]; then echo yes; fi'        # 4: test with strings
xfail 'echo {a,b}'                                       # 4: brace expansion
xfail 'X=1; ((X++)); echo $X'                            # 2b: (( )) arithmetic command
xfail 'cat <<EOF
here
EOF'                                                     # 3: here-documents
