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

# language (step 3): the syntax tree parser and executor
same 'if true; then echo a; echo b; elif false; then echo c; else echo d; fi'
same 'for i in 1 2 3; do if [ $i = 2 ]; then continue; fi; echo $i; done'
same 'for i in a b; do for j in 1 2; do [ $j = 2 ] && continue 2; echo $i$j; done; done'
same 'i=0; while true; do i=$((i + 1)); [ $i -gt 3 ] && break; echo $i; done'
same 'for i in 1 2; do for j in 1 2; do echo $i$j; break 2; done; done; echo after'
same 'n=0; until [ $n -ge 3 ]; do n=$((n + 1)); done; echo $n'
same '! false; echo $?; ! true; echo $?'
same '{ echo a; echo b; } | tr a-z A-Z'
same 'x=1; { x=2; }; echo $x; (x=3; echo in $x); echo $x'
same '(exit 3); echo $?'
same 'case foo.c in *.h) echo h;; *.c | *.cc) echo c;; *) echo other;; esac'
same 'case x in y) echo y;; esac; echo $?'
same 'p="*"; case abc in "$p") echo quoted;; $p) echo pattern;; esac'
same 'case abc in a*) echo first;;& *c) echo second;; esac'
same 'case 5 in [0-9]) echo digit;; esac'
same 'f() { echo "f: $# $1 $2"; }; f a "b c"'
same 'f() { local x=in; echo $x; }; x=out; f; echo $x'
same 'f() { return 3; }; f; echo $?'
same 'function g { echo g $1; }; g x'
same 'fact() { if [ $1 -le 1 ]; then echo 1; else echo $(( $1 * $(fact $(( $1 - 1 ))) )); fi; }; fact 6'
same 'f() { echo in; }; f | tr a-z A-Z'
same 'set -- a b; f() { echo $1; }; f c; echo $1'
same 'count() { n=0; for i; do n=$((n + 1)); done; echo $n; }; count a b c'
same 'cat <<EOF
x $HOME
EOF'
same 'cat <<-EOF
	tab
	EOF'
same "cat <<'EOF'
\$HOME \`x\`
EOF"
same 'cat <<< "here string"'
same 'echo err >&2 2>/dev/null; echo two 2>&1 | cat'
same 'ls /nonexistent 2>&1 | wc -l'
same 'echo a > f1; echo b >> f1; cat < f1; cat f1 | wc -l'
same 'for i in 1 2; do echo $i; done > f2; cat f2'
same 'if true; then echo yes; fi > f3; cat f3'
same 'exec 3>f4; echo three >&3; exec 3>&-; cat f4'
same '[ abc = abc ] && echo eq; [ 3 -lt 5 ] && echo lt; [ -d . ] && echo dir; [ ! -f nope ] && echo none'
same '[ -n "" ] || echo empty; [ x ] && echo nonempty; [ 1 -eq 1 -a 2 -gt 1 ] && echo and'
same '[ x -eq 1 ]; echo $?'
same '[[ abc == a* ]] && echo glob; [[ abc == "a*" ]] || echo literal; [[ x =~ ^x$ ]] && echo re'
same '[[ -n x && ( 1 -lt 2 || -z y ) ]] && echo grouped; [[ 2+3 -eq 5 ]] && echo arith'
same 'x="a b"; [[ $x == "a b" ]] && echo nosplit'
same 'eval "y=5; echo \$y"; cmd="echo hi"; eval $cmd'
same 'type cd; type if'
same 'command echo hi; f() { echo f; }; command -v f'
same 'yes | head -3'
same 'true | false; echo $?; false | true; echo $?'
same 'echo a && echo b || echo c; false && echo d || echo e'
same 'sleep 0.1 & echo bg; wait 2>/dev/null; echo done'
same 'x=$(for i in 1 2; do echo $i; done); echo $x'
same 'for f in *.txt; do echo $f; done'
same 'while read_line=x; [ -z "$done" ]; do done=1; echo once; done'

same 'printf "a b c\nd e\n" | while read x y; do echo "[$x][$y]"; done'
same 'printf "  lead  trail  \n" | { read l; echo "[$l]"; }'
same 'IFS=: read a b c <<< "1:2:3:4"; echo $a $b $c'
same 'printf "x\\\\y\n" | { read v; echo $v; }; printf "x\\\\y\n" | { read -r v; echo $v; }'
same 'echo -n last | { read v; echo "$? $v"; }'
same 'read <<< "reply line"; echo "$REPLY"'
same 'export FOO=bar; sh -c "echo \$FOO"; X=1; export X; sh -c "echo \$X"'
same 'sleep 0.1 & wait $!; echo $?; (exit 4) & wait $!; echo $?'
same 'printf "1\n2\n3\n" > nums; while read n; do echo "n=$n"; done < nums'

# set options, readonly, dynamic variables (step 3)
same 'set -e; false || echo or; if false; then :; fi; ! true; false && echo x; echo before; f() { false; echo inf; }; f; echo after'
same 'set -e; x=$(false; echo sub); echo "x=$x"; (false); echo after'
same 'set -e; while false; do :; done; until true; do :; done; echo loops; false; echo no'
same 'set -e; { false; echo in; }; echo out'
same 'set -e; true | false; echo no'
same 'set -e; set +e; false; echo continues'
same 'set -u; echo ${X-def}; echo "$@"; echo $X; echo after'
same 'set -u; echo ${#Y}'
same 'set -o pipefail; false | true; echo $?; true | false | true; echo $?; true | true; echo $?'
same 'set -f; echo *.txt; set +f; echo *.txt'
same 'set -a; Y=exported; sh -c '"'"'echo $Y'"'"''
same 'set -- a b; set -e; echo $#; set --; echo $#'
same 'set -C; echo a > nc; echo b > nc; echo $?; echo c >| nc; cat nc'
same 'set -x; echo traced' 
same 'set -o errexit -o nounset; set +o errexit; false; echo still'
same 'readonly X=1; echo $X; readonly -p | grep X='
same 'readonly X=1; X=2; echo not reached'
same 'readonly R=1; f() { local R=2; }; f; echo $R'
same 'f() { echo f; }; unset -f f; f; echo $?'
same 'echo $LINENO; echo $LINENO
echo $LINENO'
same 'x=$RANDOM; [ $x -ge 0 ] && [ $x -lt 32768 ] && echo random'
same '[ $SECONDS -lt 5 ] && echo seconds'
same 'case a in a) echo 1;& b) echo 2;& c) echo 3;; d) echo 4;; esac'
same 'cd /nonexistent 2>/dev/null; echo $?; cd /; cd - >/dev/null; echo ok'

# brace expansion (step 4)
same 'echo {a,b} x{1,2}y {a,{b,c}}d {1..5} {5..1} {a..e} {1..10..3} {05..10} {-05..3}'
same 'echo {a} {} {x,} "{a,b}" \{a,b\} ${HOME:+{q,r}} {1..3}{a,b} a{,}b {z..w} {1..a} {a,b}{c..d}'
same 'x=1; echo {$x,2} {a,b,"c d"} {"x","y"}z; for i in {1..3}; do echo $i; done'
same 'echo {1..2..-1} {1..5..0} {a..c..2}'
same 'touch f{1,2,3}.log; echo f*.log; echo {f1,nope}.log'

# printf (step 4)
same 'printf "%s-%d|%5.2f|%-4s|%x|%o|%c|%e|%%|%b|%q\n" a 42 3.14159 ab 255 8 xyz 1234.5 "a\tb" "a b'"'"'c"'
same 'printf "%s\n" 1 2 3; printf "%s %s\n" a b c; printf "%s %s\n" only; printf "%s\n"; printf "no newline"; echo'
same 'printf "%d\n" abc; echo $?; printf "%d %i %u\n" 0x10 010 -1; printf "%d\n" "'"'"'A"'
same 'printf "%3d|%-3d|%03d|%+d|% d\n" 5 5 5 5 5; printf "%.3s|%*d|%-*d|\n" abcdef 4 7 3 8'
same 'printf "a\tb\x41\101\n"; printf "\c not an escape\n"; printf "%b\n" "x\cy"; echo'
same 'printf -v V "%s=%s" k v; echo $V; printf "%q\n" "" "tab	x" "~home" "a*b"'
same 'printf "%x %X %#x %#o\n" 255 255 255 8; printf "%.2e %g %G\n" 12345.678 0.0001 1e20'
same 'printf "%5s|%-5s|%.1s\n" ab cd ef; printf "%c%c" hello | od -c | head -1'
same 'for f in a b; do printf "[%s]" "$f"; done; echo; printf "%s\n" "$(printf "%03d" 7)"'

# arrays
same 'a=(x "y z" w); echo ${a[1]} $a ${#a[@]} ${#a[1]} "${a[@]}"; printf "[%s]" "${a[@]}" "${a[*]}"; echo'
same 'a=(x y); a[5]=five; echo ${!a[@]}; echo ${a[-1]} ${a[@]:1:2}; a+=(more); echo ${a[@]} ${#a[@]}'
same 'a=(x y z w); unset "a[1]"; echo ${!a[@]} ${a[@]}; unset a[-1]; echo ${a[@]}; unset a; echo "[${a[@]}]"'
same 'b=([3]=c [1]=a); echo ${b[@]} ${!b[@]}; i=2; c[i+1]=v; echo ${!c[@]} ${c[3]}'
same 's=str; s+=(arr); echo ${s[@]}; t=1; t+=2; echo $t; z=(1 2); z[0]+=x; echo ${z[@]}'
same 'a=(foo bar); echo ${a[@]/o/0} ${a[@]^} ${a[@]#f} ${a[*]%r}; printf "[%s]" "${a[@]/a/A}"; echo'
same 'e=(); echo ${#e[@]} "[${e[@]}]"; set -- "${e[@]}"; echo $#'
same 'a=(1 "2 3" 4); for v in "${a[@]}"; do echo "<$v>"; done; for v in ${a[@]}; do echo "[$v]"; done'
same 'g=(*.txt); echo ${#g[@]} ${g[0]}; n=($(echo a b c)); echo ${n[2]}'
same 'a=(5 6 7); echo $((a[1] + a[-1])) $((a[0]++)) ${a[0]} $((a[3] = 9)) ${a[@]}; i=0; ((a[i++] += 10)); echo $i ${a[0]}'
same 'x=a; a=val; echo ${!x}; arr=(p q); echo ${!arr[@]}; y=arr; echo ${!y}'
same 'a=(x y z); echo ${a[@]:1} ${a[@]: -1} ${a[*]:0:2}; unset "a[1]"; echo ${a[@]:1}'
same 'f() { local -a l=(1 2); local m="a b" n; echo ${l[1]} "$m" ${n-unset}; declare d=(p q); echo ${d[1]}; }; f; echo "[${l[@]}][${d[@]}]"'
same 'declare -a d=(p "q r"); declare -p d; x="v\"w"; declare -p x; declare -r Q=1; declare -p Q'
same 'export E="1 2"; sh -c "echo \$E"; declare -x XX=x; sh -c "echo \$XX"; declare -i ii=3; echo $ii'
same 'readonly R=(1 2); R[0]=5; echo not reached'
same 'read -a r <<< "  1 2  3 "; echo ${#r[@]} ${r[2]}; IFS=: read -a q <<< "a:b::c"; echo ${#q[@]} "${q[2]}"'
same '[[ abc123 =~ ([a-z]+)([0-9]+) ]]; echo ${BASH_REMATCH[0]} ${BASH_REMATCH[2]} ${#BASH_REMATCH[@]}; [[ x =~ y ]]; echo ${#BASH_REMATCH[@]}'
same '[[ ab =~ a|c ]] && echo alt; re="^(x+)$"; [[ xxx =~ $re ]] && echo ${BASH_REMATCH[1]}'
same 'true | false | true; echo ${PIPESTATUS[@]}; false; echo ${PIPESTATUS[0]}; (exit 3) | true; echo ${PIPESTATUS[*]} ${#PIPESTATUS[@]}'
same 'a=(1 2); a=3; echo ${a[@]}; b=(x); echo ${b} ${b[0]} ${b[1]-unset}'
same 'a=(x y); set | grep "^a="'
same 'a=1 b=$a; echo $b'
same 'm=(); for i in {1..5}; do m+=($i); done; echo ${m[@]} ${#m[@]}'

# trap, kill, wait, jobs (step 5)
same 'trap "echo bye" EXIT; echo hi'
same 'trap "echo bye \$?" EXIT; false'
same 'trap "echo bye; exit 3" EXIT; echo hi'
same 'trap "echo got usr1" USR1; kill -USR1 $$; echo after'
same 'trap "echo int" INT; kill -INT $$; echo after; trap - INT; trap'
same 'trap "echo err \$?" ERR; false; true; ! false; false || true; echo end'
same 'trap "" TERM; kill -TERM $$; echo survived'
same 'trap "echo t" TERM HUP; trap -p; trap -p TERM'
same 'trap "echo in sub" EXIT; (trap "echo sub exit" EXIT; echo sub); echo main'
same 'trap "echo x" NOSUCH; echo $?; trap "echo x" KILL; echo $?'
same 'x=$(trap "echo inner" EXIT; echo out); echo "[$x]"'
same 'trap "echo usr2 \$x" USR2; x=1; kill -USR2 $$; x=2; kill -USR2 $$'
same 'set -e; trap "echo cleanup" EXIT; false; echo no'
same 'kill -l 15; kill -l TERM; kill -l 143; trap -l | head -1'
same 'sleep 5 & kill %1; wait %1; echo $?'
same 'sleep 0.1 & jobs | tr -s " "; wait; jobs; echo done'  # the padding of jobs depends on the system
same 'sleep 5 & sleep 5 & jobs | tr -s " "; kill %1 %2; wait; echo $?'
same 'sleep 0.1 & wait $!; echo $?; (exit 7) & wait $!; echo $?; wait 999999; echo $?'
same 'kill %1; echo $?; kill -s NOSIG $$; echo $?'
same 'f() { echo hi; }; type f | head -1'

# associative arrays, mapfile, process substitution (step 6). Keys are listed sorted: their order is a hash order.
same 'declare -A m=([a]=1 [b]="x y" ["c d"]=3); echo ${m[a]} "${m[b]}" ${m["c d"]} ${#m[@]}; k=b; echo ${m[$k]}'
same 'declare -A m=([a]=1); m[e]=5; m[a]+=0; echo ${m[a]} ${m[e]}; unset "m[a]"; echo ${#m[@]} ${!m[@]}'
same 'declare -A m=([x]=1 [y]=2 [z]=3); printf "%s\n" "${!m[@]}" | sort; printf "%s\n" "${m[@]}" | sort'
same 'declare -A n; n[x]=1; echo $((n[x] + 1)); ((n[x]++)); echo ${n[x]}; ((n[new] = 7)); echo ${n[new]}'
same 'declare -A m=([a]=1); [[ -v m[a] ]] && echo set; [[ -v m[zz] ]] || echo unset; z=1; [[ -v z ]] && echo zset; test -v nope || echo nope'
same 'arr=(1 2); [[ -v arr[1] ]] && echo arr1; [[ -v arr[5] ]] || echo noarr5; [ -v arr ] && echo arr0'
same 'f() { local -A l=([q]=1); echo ${l[q]}; }; f; echo "[${l[q]}]"'
same 'declare -A p=(k1 v1 k2 v2); echo ${p[k2]}; declare -A e; echo ${#e[@]}; declare -A s; s[0]=zero; echo $s'
same 'declare -A m=([old]=1); m=([new]=1); echo ${!m[@]}; m+=([more]=2); echo ${#m[@]}'
same 'declare -A q=([x]=1); declare -p q; declare -A r=(["a b"]="c"); declare -p r'
same 'declare -A m=([k]=hello); echo ${m[k]^} ${m[k]:1:2} ${m[k]/l/L} ${#m[k]}'
same 'declare -A m=([a]=1); for k in "${!m[@]}"; do echo "$k=${m[$k]}"; done'
same 'mapfile -t lines <<< $'"'"'a\nb\nc'"'"'; echo ${#lines[@]} ${lines[1]}; mapfile x <<< "one"; printf "[%s]" "${x[0]}"; echo'
same 'printf "1\n2\n3\n4\n" | { mapfile -t -s 1 -n 2 y; echo ${y[@]}; }; printf "a,b,c" | { mapfile -t -d , z; echo ${z[2]} ${#z[@]}; }'
same 'readarray -t -O 5 w <<< "q"; echo ${!w[@]}; echo hi | { mapfile; echo ${MAPFILE[0]}; }; mapfile -t e < /dev/null; echo ${#e[@]}'
same 'printf "x\ny\n" | { mapfile -n 1 -t one; cat; echo ${one[0]}; }'
same 'cat <(echo hi); diff <(echo a) <(echo a) && echo same; echo <(true) | grep -c /dev/fd'
same 'while read l; do echo "got $l"; done < <(printf "1\n2\n"); mapfile -t arr < <(printf "p\nq\n"); echo ${arr[1]}'
same 'echo x > >(cat); sleep 0.1; v=$(cat <(echo inner)); echo $v; echo "<(x)"'
same 'paste <(printf "a\nb\n") <(printf "1\n2\n"); for i in 1 2 3; do cat <(echo $i); done; wc -l < <(seq 5)'

# test and [ ]: file tests, comparisons, the POSIX rules by argument count, errors
same 'touch f; ln -s f l; mkfifo p; chmod 600 f; [ -e f ] && [ -a f ] && [ -f f ] && [ -L l ] && [ -h l ] && [ -p p ] && [ -r f ] && [ -w f ] && [ ! -x f ] && [ ! -s f ] && echo files'
same 'echo x > s; [ -s s ] && [ -O s ] && [ -G s ] && [ ! -u s ] && [ ! -g s ] && [ ! -k s ] && [ ! -b s ] && [ ! -c s ] && [ -c /dev/null ] && [ ! -S s ] && [ -d . ] && echo more'
same 'touch -d "2020-01-01" old; touch new; [ new -nt old ] && [ old -ot new ] && [ new -nt nope ] && [ ! nope -nt new ] && [ new -ef new ] && [ ! new -ef old ] && echo times'
same '[ a != b ] && [ a \< b ] && [ b \> a ] && [ 1 -ne 2 ] && [ " 3 " -eq 3 ] && [ -5 -lt 3 ] && [ +2 -ge 2 ] && echo compare'
same '[ ! x ]; echo $?; [ ! "" ]; echo $?; [ x -a "" ]; echo $?; [ x -o "" ]; echo $?; [ \( x \) ]; echo $?; [ ! a = b ]; echo $?'
same '[ \( a = a \) -a \( b = b -o c = d \) ] && echo grouped; [ ! \( a = b \) ] && echo not; [ a = a -o b ]; echo $?; [ "" -o "" -o x ]; echo $?'
same '[ -t 0 ]; echo $?; [ -N nope ]; echo $?; [ -e nope ]; echo $?'
same '[ a b ]; echo $?; [ a b c ]; echo $?; [ x -eq 1 ]; echo $?; [ 1 -eq y ]; echo $?; [ \( a ]; echo $?; test a b c d e; echo $?; [ a; echo $?; [ ]; echo $?'
same 'touch -d "2020-01-01" old; touch new; [[ new -nt old && old -ot new && ! new -ef old ]] && echo cond-times; [[ -f new && ! -d new ]] && echo cond-files'
same '[[ a < b && b > a && a != b ]] && echo cond; re="["; [[ x =~ $re ]]; echo $?; [[ ( a == a ) ]] && echo paren; [[ ! ( a == b ) || x ]] && echo orparen'
same '[[ 3 -ne 4 && 2 -le 2 && 5 -ge 1 ]] && echo arith-ops; [[ -z "" && -n x ]] && echo zn; [[ x ]]; echo $?; [[ "" ]]; echo $?'

# printf: escapes, %q, numbers, errors
same 'printf "\a\b\e\f\r\v\"\?\x41|\101\n" | od -c | head -2'
same 'printf "%q\n" "a\$b" "x'"'"'y" "" "*"; printf "%q" "new
line"; echo'
same 'printf "%f %.1f %e %G\n" 1 2.25 3 1e20; printf "%f\n" abc; echo $?; printf "%u\n" 18446744073709551615'
same 'printf "%*.*s|\n" 6 2 abcdef; printf "%.*d\n" 4 7; printf "%-5d|%5x|%#o\n" 3 255 8; printf "%s %c %d|\n"'
same 'printf "%z\n"; echo $?; printf; echo $?; printf -v; echo $?'
same 'printf "%b\n" "a\tb\\\\c\0101" "\x41\c"; echo; printf "%s\n" "%d" | head -1'

# type, command, ., source
same 'type sh; command -v sh; command -v nosuch; echo $?; type nosuch 2>/dev/null; echo $?; command -V cd >/dev/null; echo $?'
same 'f() { echo f; }; command f 2>/dev/null; echo $?; command -v f; command echo via-command; command -- echo dashes'
same 'echo "echo sourced \$1; return 3; echo no" > s.sh; . ./s.sh arg; echo $?; PATH=.:$PATH; . s.sh other; . nosuch 2>/dev/null; echo $?; .; echo $?'
same 'echo "x=from_file" > v.sh; source ./v.sh; echo $x; echo "return 7" > r.sh; . ./r.sh; echo $?'

# read, declare, export, readonly
same 'printf "a:b:c\n" | { IFS=: read x y; echo "$x|$y"; }; printf "  a  b  \n" | { read -r x; echo "[$x]"; }; read -z 2>/dev/null; echo $?'
same 'printf "x\\\\\n y\n" | { read v; echo "[$v]"; }; printf "1 2 3\n" | { read a b c d; echo "$a|$b|$c|$d"; }; printf "a,,b\n" | { IFS=, read x y z; echo "[$x][$y][$z]"; }'
same 'read 1bad <<< x; echo $?; read -p "prompt" v <<< typed; echo "$v"; read -r -- dd <<< dashes; echo $dd'
same 'declare -x DX=1; sh -c "echo \$DX"; declare +x DX; sh -c "echo [\$DX]"; declare -z x 2>/dev/null; echo $?; declare 1x=2 2>/dev/null; echo $?; declare -p nosuch 2>/dev/null; echo $?'
same 'f() { declare -g G=global; local L=1; declare -p L; }; f; echo $G; local outside 2>/dev/null; echo $?'
same 'readonly A=1; readonly -p | grep -c "A="; export E1=e; export -p | grep -c "E1="; export 1bad 2>/dev/null; echo $?'
same 'declare -a da; declare -p da; declare -r -x RX=1; declare -p RX; typeset T=t; echo $T'

# mapfile, kill, jobs options and errors
same 'mapfile -q x 2>/dev/null; echo $?; mapfile -t 1bad < /dev/null 2>/dev/null; echo $?; mapfile -t -u 3 fromfd 3< <(printf "a\nb\n"); echo ${fromfd[1]}'
same 'sleep 5 & kill -n 9 $!; wait $!; echo $?; kill abc 2>/dev/null; echo $?; kill 2147483647 2>/dev/null; echo $?; kill -l 999 2>/dev/null; echo $?; kill 2>/dev/null; echo $?'
same 'sleep 0.3 & jobs -p | grep -c .; jobs -z 2>/dev/null; echo $?; jobs %1 | tr -s " "; jobs %9 2>/dev/null; wait; echo $?'

# redirections: large here-documents, errors, file descriptors
same 'x=$(printf "%070000d" 0); cat <<EOF | wc -c
$x
EOF'
same 'x=$(printf "%070000d" 0); cat <<< "$x" | wc -c'
same 'echo a 2>&9; echo $?; echo b >&both.txt; cat both.txt; exec 3<> rw; echo hi >&3; exec 3>&-; cat rw'
same 'cat < nofile 2>/dev/null; echo $?; echo x > /nonexistent/f 2>/dev/null; echo $?; { echo out; echo err >&2; } 3>&1 1>&2 2>&3 2>/dev/null'
same 'echo a 1>&- 2>/dev/null; echo $?; cat 0<&- 2>/dev/null; echo $?; echo x >> app; echo y >> app; cat app'

# set -x output, PS4
same '{ set -x; X="a b"; echo $X "c d" '"'"'e'"'"'; f() { :; }; f 1; ((1+1)); [[ x ]]; for i in 1; do :; done; } 2>&1'
same '{ PS4=">> "; set -x; echo traced; } 2>&1'

# expansion edges: bad substitutions, lists, ANSI-C escapes, indirection
same 'echo ${x!}; echo after'
same 'echo ${}; echo after'
same 'set -- a b; echo ${@:-def} ${*:+alt}; set --; echo ${@:-def} "[${*:+alt}]"; a=(x); echo ${a[@]:+set}'
same 'x=abc; echo ${x:2:-10}; echo after'
same 'echo $'"'"'\cA\cz\c?'"'"' | od -c | head -1; echo $'"'"'\x4G\q\'"'"''"'"' | od -c | head -1'
same 'echo ${!nosuch}; echo after'
same 'v=x; x=y; y=z; echo ${!v} ${!v:-d}'
same 'echo {a,"b,c"}d {"{x,y}"} \{a,b}'
same 'x=1; echo $((x)) ${#}; sleep 0.1 & echo $! | grep -c .; wait; echo $-'

# set, unset, cd, shift, alias in scripts
same 'set -o | grep -E "^(errexit|nounset|pipefail|xtrace) "; set +o | grep -E "o (errexit|pipefail)$"'
same 'set -q 2>/dev/null; echo $?; set -o nosuch 2>/dev/null; echo $?; set -e -u; echo $-; set +eu; echo "[$-]"'
same 'unset -f nosuchf; echo $?; x=1; unset -v x; echo "[$x]"; unset -q 2>/dev/null; echo $?; readonly r=1; unset r 2>/dev/null; echo $?'
same 'cd; pwd | grep -c home; unset HOME; cd 2>/dev/null; echo $?; cd - 2>/dev/null; echo $?; cd /nonexistent 2>/dev/null; echo $?'
# (not the status of shift x: 1 or 2 depending on the bash version)
same 'set -- a b; shift 5; echo $?; shift x 2>/dev/null; shift 2; echo $#'
same 'alias x="echo aliased"; alias x; alias | grep -c x=; x 2>/dev/null; echo $?; unalias x; unalias nosuch 2>/dev/null; echo $?; alias nosuch 2>/dev/null; echo $?'

# expansions that change a variable while they use it
same 'x=ab; echo ${x#$((x=1))} $x; x=1b; echo ${x#$((x=1))} $x; x=b1; echo ${x%$((x=1))} $x'
same 'x=ab; echo ${x/a/$((x=1))} $x; x=ab; echo ${x^^$((x=1))} $x'
same 'x=abcdef; echo ${x:$((x=1)):2} $x; x=abcdef; echo ${x:x=1:2} $x'
same 'a=(1 2 3); echo "${a[@]/1/$((a[1]=9))}"; a=(1 2 3); echo "${a[@]#$((a[1]=9))}"'
same 'a=(1 2 3); echo "${a[@]:$((a[5]=9, 1)):9}"; a=(1 2 3); echo "${a[@]/1/$((a[1]=9, a[7]=1, a[8]=1, a[9]=1, a[10]=1, a[11]=1, a[12]=1))}"'
same 'declare -A m=([x]=1); echo "${m[@]/1/$((m[y]=1))}"; declare -A n=([x]=1); echo "${n[@]:$((n[y]=1,0)):9}"'
same 'x=12; echo "${x[@]/1/$((x=31))}"'
same 'x="x=5"; echo $((x)) $x; x="x=5,x"; echo $((x+x)) $x; a=("a[0]=7,a[3]=4"); echo $((a[0])) ${a[@]}'
same 'declare -A m=([k]="m[k]=3"); echo $((m[k])) ${m[k]}'
same '{ PS4='"'"'$((PS4=1))+ '"'"'; set -x; echo hi; echo ho; } 2>&1'
same 'IFS=; x=a:b; set -- $x${IFS:=:}; echo $# "$1"'

# subscripts of NAME=( ) belong to the new array, or to the array with what += added so far
same 'a=(1 2 3); a+=([-1]=x y); declare -p a; a=(1 2 3); a=([5]=x [-1]=z); declare -p a'
same 'a=(1 2 3); a=(${a[2]} $((a[0]=5)) ${a[0]}); declare -p a; a=(1 2); a+=($((a[7]=5))); declare -p a'
same 'i=0; a[i++]=v; echo $i; declare -p a; a=(1 2 3); a[-1]=z; a[-1]+=y; declare -p a; x=q; x=(1 $x 2); declare -p x'
same 'x="1 2"; a=($x [5]=foo $x [1]=q); declare -p a; a=(1 2); a=([0]+=5); a+=([0]+=5); declare -p a; i=0; a=([i++]=$i [i++]=$i); declare -p a'
same 'declare -A m=([0]=a); m+=b; echo "${m[0]}"; a=(); echo "[${a[@]:0}]" "[${!a[@]}]"'
# (not a=([-1]=x y): newer bash versions stop there, 5.2.21 skips the element)
same 'a=(y); a[-5]=x; echo not reached'

# local and NAME=value cmd restore exactly what was there, and a local starts from nothing
same 'a=(1); f(){ local a+=(9); declare -p a; }; f; declare -p a; b=(1 2); g(){ local b[1]=z; declare -p b; }; g; declare -p b'
same 'a=(1 2); a=9 true; declare -p a; f(){ echo "${a[@]}"; a=4; a[7]=1; }; a=9 f; declare -p a'
same 'x=a; f(){ local x+=b; echo $x; }; f; echo $x; export y=a; g(){ local y+=b; echo $y; env | grep ^y=; }; g; env | grep ^y='
same 'x=a; f(){ local x=$x-in; echo $x; local x+=z; echo $x; }; f; echo $x; g(){ local x=$((x=5)); echo $x; }; g; echo $x'
same 'declare -A m=([a]=1); f(){ local m=([x]=1); declare -p m; m[z]=2; }; f; declare -p m; g(){ local -A m=([b]=${m[a]}); declare -p m; }; g; declare -p m'
same 'a=(1); f(){ local -A a; a[q]=2; declare -p a; }; f; declare -p a; g(){ local -A a=([z]=1); declare -p a; }; g; declare -p a'
same 'f(){ local v=1; g; echo $v; }; g(){ local v=2; v=3; unset v; v=4; }; v=0; f; echo $v; x=1; x=2 x=3 eval "echo \$x"; echo $x'
same 'f(){ local n=$1; ((n > 0)) && f $((n - 1)); echo -n "$n "; }; n=x; f 50; echo $n'
same 'readonly x; f(){ local x=1; echo "in $x"; }; f 2>/dev/null; x=3; echo "[$x]"'
same 'readonly x=1; f(){ echo in $x; }; x=2 f 2>/dev/null; echo $? $x; f(){ local -r y=2; echo $y; }; y=1; f; y=3; echo $y'
same 's=; for i in {1..300}; do s+=ab$i; done; echo $s; t=$s$s; s+=$s; [[ $s == $t ]] && echo same; a=; a+=; a+=x; echo $a'
same 'x=5; x=(1 $x); x=7; echo ${x[@]}; unset x; x=2; echo ${x[@]}; declare -A x=([k]=v) 2>/dev/null; echo ${#x[@]}'

# more variables than the table had room for
same 'for i in {1..1500}; do eval "v$i=$i"; done; echo $v1 $v700 $v1500; for i in {1..1500}; do unset v$i; done; echo "[$v1$v700$v1500]"; v3=again; echo $v3'
same 'for i in {1..700}; do export "e$i=$i"; done; env | grep -c "^e[0-9]"; f(){ for i in {1..600}; do local l$i=$i; done; echo $l600; }; l600=out; f; echo $l600'

# positional parameters replaced while they're used
same 'set -- a b c; for x; do set -- z$x; echo $x $# $1; done; set -- a b c; for x; do shift; echo $x $#; done'
same 'f(){ set -- x y; shift; echo $1; set -- "$@" "$1$1"; echo $@; for p; do set --; echo $p; done; }; set -- q r; f 1; echo $@'
same 'set -- a b; shift; set -- "$@" c; echo $@; set -- "$1" "$1$2"; echo $@; set --; echo $#; shift; echo $?'
same 'echo "set -- in file; echo \$@" > s.sh; set -- a b; . ./s.sh x; . ./s.sh; echo $@; f(){ . ./s.sh; echo $@; }; f z; echo $@'
same 'f(){ eval "set -- $1 e$1"; echo $@; (set -- sub; echo $@); echo $@; [ $1 -lt 5 ] && f $(($1 + 1)); echo $@; }; f 1; echo $#'

# known differences, see BASH_PARITY.md. Change xfail to same when one is fixed.
same 'echo ~root'
same 'if true; then echo a; echo b; fi'
same 'for i in 1 2; do echo $i; echo x; done'
same 'f() { echo in f; }; f'
same 'case a in a) echo yes;; esac'
same 'X=foo; if [ $X = foo ]; then echo yes; fi'
same 'echo {a,b}'
same 'X=1; ((X++)); echo $X'
same 'cat <<EOF
here
EOF'

# known issues, sections 2 and 3 (development/KNOWN_ISSUES.md)
# $* and $@ where a word isn't split
same 'set -- a b c; x=$*; y=$@; echo "[$x][$y]"; IFS=:; x=$*; y=$@; echo "[$x]" "[$y]"; IFS=; x=$*; y=$@; echo "[$x][$y]"'
same 'set -- a b; case $* in "a b") echo joined;; *) echo no;; esac; [[ $* == "a b" ]] && echo yes; a=(x y); z=${a[*]}; w=${a[@]}; echo "$z,$w"; x=p$*q; echo "$x"'
same 'set -- "a  b" c; x=$*; echo "$x"; IFS=-; x=$*; echo "$x"; x="$*"; echo "$x"; case a-b in $*) echo no;; *) echo yes;; esac'

# =~: a backslash or quotes make a character match itself
same '[[ 1x2 =~ ^[0-9]+\.[0-9]+$ ]]; echo $?; [[ 1.2 =~ ^[0-9]+\.[0-9]+$ ]]; echo $?'
same '[[ abc =~ "a.c" ]]; echo $?; [[ a.c =~ "a.c" ]]; echo $?; [[ "a+b" =~ a"+"b ]]; echo $?; [[ "a(b" =~ a\(b ]]; echo $?'
same 're="^a.c$"; [[ abc =~ $re ]]; echo $?; [[ abc =~ "$re" ]]; echo $?; re="x\.y"; [[ xzy =~ $re ]]; echo $?; [[ x.y =~ $re ]]; echo $?'
same '[[ "a]b" =~ a[]]b ]]; echo $?; [[ "a.b" =~ a[\.]b ]]; echo $?; [[ "a\\b" =~ a[\.]b ]]; echo $?; [[ "a b" =~ a[[:space:]]b ]]; echo $?; [[ "a b" =~ a\ b ]]; echo $?'
same '[[ foo-12 =~ ^([a-z]+)-([0-9]+)$ ]]; echo "${BASH_REMATCH[@]}"; [[ "x=1" =~ (.)"="(.) ]]; echo "${BASH_REMATCH[2]}"; [[ "a|b" =~ a\|b ]]; echo $?; [[ "a*" =~ ^a\*$ ]]; echo $?'
same '[[ "/a/b" =~ ^/a\/b$ ]]; echo $?; [[ "a-b" =~ a\-b ]]; echo $?; [[ "a{2}" =~ a\{2\} ]]; echo $?; [[ aa =~ ^a{2}$ ]]; echo $?'

# the operands of [[ ]] are expanded once
same 'n=0; [[ $((n++)) -lt 5 ]]; echo $n; [[ 3 -gt $((n++)) ]]; echo $n; [[ $((n++)) == 2 ]]; echo $n; [[ -n $((n++)) ]]; echo $n'
same 'n=0; { set -x; [[ $((n++)) -lt 5 && $((n++)) == 1 ]]; echo $n; } 2>/dev/null; [[ n -eq 2 ]]; echo $?; [[ n+1 -eq 3 ]]; echo $?'
same '{ set -x; [[ a == a && -n b ]]; [[ 1 -lt 2 || c == d ]]; [[ x ]]; [[ -z "" ]]; } 2>&1'

# NAME=value before a function, builtin, eval and command: for the programs they run too
same 'f(){ env | grep ^V=; }; V=1 f; V=2 eval "env | grep ^V="; V=3 command env | grep ^V=; env | grep ^V=; echo "[$V]"'
same 'V=1 exec env | grep ^V=; V=5; f(){ sh -c "echo \$V"; V=7; sh -c "echo \$V"; }; V=6 f; echo $V; sh -c "echo [\$V]"'
same 'x=1; x+=2 env | grep ^x=; echo $x; f(){ echo $x; }; x+=3 f; echo $x; export y=a; y+=b env | grep ^y=; echo $y'
same 'a=1 b=$a env | grep ^b=; z+=q env | grep ^z=; x=1; x+=1 x+=2 env | grep ^x='

# export as an attribute
same 'export X; X=1; env | grep ^X=; X=2; env | grep ^X=; unset X; X=3; env | grep ^X=; echo $X'
same 'export X=1; export -n X; env | grep ^X=; echo $X; X=2; env | grep ^X=; echo $X; export X; env | grep ^X='
same 'export -n HOME; env | grep ^HOME=; [ -n "$HOME" ] && echo kept; declare -x Y=1; declare +x Y; env | grep ^Y=; echo $Y'
same 'export X; declare -p X; X=5; declare -p X; export -n X; declare -p X; export X; X+=6; env | grep ^X='
same 'export X=a; f(){ local X; echo "[$X]"; env | grep ^X=; X=b; env | grep ^X=; }; f; echo $X; env | grep ^X='
same 'export X=a; f(){ local X=b; env | grep ^X=; g; }; g(){ echo "g $X"; X=c; }; f; echo $X; f(){ local HOME; echo "[${HOME-unset}]"; }; f'
same 'f(){ local X; export X; X=1; env | grep ^X=; }; f; env | grep ^X=; echo "[$X]"; set -a; A=1; set +a; A=2; env | grep ^A='

# attributes
same 'declare -i n=5; n+=3; echo $n; n=2*3; echo $n; n=abc; echo $n; declare -i a=(1+1 2+2); a[0]+=5; a+=(3*3); echo ${a[@]}; declare -p n'
same 'declare -l x=ABC; echo $x; x=DeF; echo $x; x+=GH; echo $x; declare -u y=abc; echo $y; y=def; echo $y; declare -p x y; declare +u y; y=abc; echo $y'
same 'f(){ local -i n=1+1; n+=1; echo $n; local -u s=q; echo $s; }; n=x; f; n+=1; echo $n; declare -i k; for k in 1+1 2+2; do echo $k; done; read k <<< 3+3; echo $k'
same 'declare -A m; declare -i m; m[a]=1+1; m[a]+=1; echo ${m[a]}; typeset -u v; v=abc; echo ${v}; declare -iu w=3; echo $w; declare -ir r=2+2; echo $r'
same 'f(){ :; }; g(){ :; }; declare -F; declare -F f; echo $?; declare -F nope; echo $?; declare -f nope; echo $?; declare -f f >/dev/null; echo $?'
same 'f(){ local -n r=$1; r=5; echo $r; }; x=1; f x; echo $x; declare -n q=x; q+=1; echo $x $q; declare -p q; unset q; echo "[$x]"; unset -n q; declare -p q 2>/dev/null; echo $?'
same 'f(){ local -n r=$1; r+=(c); r[0]=z; echo ${#r[@]} ${r[1]} ${!r}; }; a=(a b); f a; echo ${a[@]}; declare -n h=HOME; [ "$h" = "$HOME" ] && echo ok; declare -A m=([k]=v); declare -n mr=m; echo ${mr[k]} ${!mr[@]}'
same 'f(){ local -n out=$1; out=$2; }; f res hello; echo $res; declare -n r1=r2; declare -n r2=v; v=3; echo $r1; r1=4; echo $v; ((r1++)); echo $v; echo $((r1+1)) ${r1:-x} ${#r1}'

# set -- in a file read with arguments
same 'echo "set -- p q r" > s.sh; set -- a; . ./s.sh x; echo $@; f(){ . ./s.sh x; echo $@; }; f 1; echo $@; echo "shift" > s.sh; . ./s.sh x y; echo $@; echo "set --" > s.sh; . ./s.sh x; echo $#'

# echo
same 'echo -e "a\tb\nc"; echo -E "a\tb"; echo -ne "x\ny"; echo; echo -n -e "q\n"; echo -en "w\n"; echo "a\tb"'
same 'echo -; echo --; echo -x; echo -nx a; echo a -n; echo -n a -n; echo; echo -e; echo -n; echo -e -E "a\tb"; echo -E -e "a\tb"'
same 'LC_ALL=C.UTF-8; echo -e "\x41\0101\101\e[0m\a\\\\n\q\u00e9"; echo -e "ab\ccd" ef; echo -e "a" "b\n" "c"; echo -e "\0" | od -c; echo -e "\x"'

# characters, not bytes
same 'LC_ALL=C.UTF-8; x=éa日; echo ${#x}; echo "${x:1:1}|${x:2}|${x: -1}|${x:0:-1}"; a=(é bc); echo ${#a[0]}; y=; echo ${#y}'
same 'LC_ALL=C.UTF-8; x=éàb; echo "${x#?}|${x%%?b}|${x/?/_}|${x//[éb]/-}|${x^^}|${x^}|${x/à/o}"; X=ÉÀ; echo "${X,,}|${X,}"; case é in ?) echo one;; *) echo more;; esac; [[ é == ? ]]; echo $?'
same 'LC_ALL=C; x=é; echo ${#x}; LC_ALL=C.UTF-8; echo ${#x}; f(){ local LC_ALL=C; echo ${#x}; }; f; echo ${#x}; touch é; echo ?'

# NUL bytes
same 'x=$(printf "a\0b"); echo ${#x} $x; x=$(printf "\0"); echo ${#x}; printf "%s" "$(printf "a\0\n\0\n")" | od -c'

# set -euo pipefail
same 'set -euo pipefail; echo $-; false | true; echo no'
same 'set -eo pipefail -u; echo $-; set +eo pipefail; false | true; echo $?; set -o pipefail -- a b; echo $@; set -uo nope 2>/dev/null; echo $?'

# read
same 'printf "a\0b c\0" | while IFS= read -r -d "" f; do echo "[$f]"; done; printf "a\0b\0" | while read -rd "" f; do echo "[$f]"; done'
same 'printf "a:b" | { read -d : x; echo "$x $?"; read -d : y; echo "$y $?"; }; echo abcdef | { read -n 3 x; echo $x; read y; echo $y; }; echo ab | { read -n 5 x; echo "$x $?"; }'
same 'echo "a b" | { read -rn1 x; echo "$x"; read -N 2 y; echo "[$y]"; }; printf "a\nb" | { read -N 3 z; echo "[$z]" $?; }; read -rp "prompt" x <<< hey; echo $x; read -rs x <<< quiet; echo $x; read -ra a <<< "1 2 3"; echo ${#a[@]}'
same 'read -t 1 x <<< now; echo "$x $?"; sleep 2 | { read -t 0.2 x; echo $(($? > 128)); }; (printf ab; sleep 1) | { read -t 0.3 x; echo "$x $(($? > 128))"; }; read -t 0 x < /dev/null; echo $?; exec 4<<< four; read -u 4 x; echo $x; read -u4 x; echo $?'
same 'printf "a\\\nb\n" | { read x; echo "$x"; }; printf "a\\ b c\n" | { read x y; echo "$x|$y"; }; read -d "" x <<< "two
lines"; echo "$x" $?; read -z x 2>/dev/null <<< a; echo $?; read -n x y 2>/dev/null <<< a; echo $?; read -n 0 x <<< abc; echo "[$x] $?"'

# comments, case and here-documents in $( ), <( ) and a=( )
same 'x=$(echo a # it'"'"'s a comment )
echo b); echo "$x"; y=$(
# don'"'"'t "
echo c
); echo $y; echo $(echo a#b) $(echo ${#x})'
same 'a=(1 # it'"'"'s one )
2 # two "
); echo ${#a[@]} ${a[@]}; b=(x#y "#z"); echo ${b[@]}; c=(case in esac); echo ${c[@]}'
same 'echo $(case a in a) echo hi;; esac); x=$(case b in (a) echo 1;; b|c) echo 2;; *) echo 3; esac); echo $x; echo "$(case a in a) case b in b) echo in;; esac;; esac)" end'
same 'x=$(for i in a b; do case $i in a) echo A;; b) echo B;; esac; done); echo $x; x=$(if true; then case x in x) echo y; esac; fi); echo $x; echo $(echo case a in b) $(echo esac)'
same 'x=$(cat <<EOF
it'"'"'s ) here
EOF
); echo "$x"; cat <(case a in a) echo sub;; esac) <(echo b # don'"'"'t
); y=$(cat <<-'"'"'E'"'"'
	a ( "b
	E
echo after); echo "$y"'
same 'echo $((1 << 2)) $(( (1+2) * 3 )) $((16#ff)) $((echo a); (echo b)) $( (echo c) ); x=`case a in a) echo bt;; esac`; echo $x; f=$(g() { echo g; }; g); echo $f; echo "$(echo "$(echo ")")")"'

# exec with a process substitution
same 'exec 3< <(echo one; echo two); read a <&3; read b <&3; echo $a $b; exec 4> >(cat); echo to >&4; exec 4>&-; sleep 0.1; while read x; do echo "$x"; done < <(echo p; echo q)'
same '[[ abc =~ ^\w+$ ]]; echo $?; [[ "a b" =~ \bb ]]; echo $?; [[ "]" =~ [^]]$ ]]; echo $?; re="[[:digit:]]+"; [[ a12 =~ $re ]]; echo ${BASH_REMATCH[0]}; x=.; [[ abc =~ a$x ]]; echo $?; [[ abc =~ a"$x" ]]; echo $?'
same 'declare -a a=(1 2); f(){ local a; echo "[${a[@]}]"; a=3; echo $a; }; f; echo ${a[@]}; f(){ local x; declare -p x; [[ -v x ]]; echo $?; }; x=1; f; a=(5 6); i=1; [[ -v a[i+0] ]] && echo set'
same 'declare -n r; r=x; x=5; echo $r; f(){ local -n a=$1 b=$2; a=$((a+b)); }; n=1; m=2; f n m; echo $n; declare -n loop=loop 2>/dev/null; echo $?; unset -n r; echo "[$r]"; readonly -p | grep -c " x="'
same 'x=$(echo \) "\"" '"'"')'"'"'); echo "$x"; echo ${x:-$(case a in a) echo c;; esac)}; unset u; echo "${u:-$(case a in a) echo c;; esac)}"; echo $(( $(case a in a) echo 4;; esac) + 1 ))'
# wait: statuses of jobs that ended earlier, many jobs, subshells
same '(exit 3) & p=$!; sleep 0.1; true; echo x; wait $p; echo $?; wait $p; echo $?'
same $'(exit 3) & p=$!\nsleep 0.1\necho x\necho y\nwait $p; echo $?\nwait $p; echo $?\nwait 999999 2>/dev/null; echo $?'
same $'for i in 1 2 3; do (exit $i) & p[i]=$!; done\nsleep 0.1\n:\nfor i in 1 2 3; do wait ${p[i]}; echo $?; done'
same 'for i in {1..150}; do sleep 0.2 & done; wait; echo done'
same $'for i in {1..150}; do { sleep 0.1; exit $((i % 100)); } & p[i]=$!; done\ns=0\nfor i in {1..150}; do wait ${p[i]}; s=$((s + $?)); done; echo $s'
same '( sleep 0.3; echo no ) & sleep 0.1; kill $!; wait $!; echo $?; sleep 0.4'
same '{ sleep 0.3; echo no; } & sleep 0.1; kill $!; wait $!; echo $?; sleep 0.4'
same '( exit 7 ) & wait $!; echo $?; { exit 8; } & wait $!; echo $?; ( echo out; false ) > f & wait $!; echo $?; cat f'
same '( trap "echo bye" EXIT; exit 4 ) & wait $!; echo $?; { trap "echo bye" EXIT; exit 5; } & wait $!; echo $?'
same 'cat <(exit 3); wait $!; echo $?'
same 'f() { exit 6; }; f & wait $!; echo $?; for i in 1 2; do echo $i; done & wait $!; echo $?'
# EXIT traps when a signal ends the shell
same 'trap "echo bye \$?" EXIT; kill -TERM $$; echo no'
same 'trap "echo bye" EXIT; kill -HUP $$; echo no'
same 'trap "echo bye" EXIT; kill -INT $$; echo no'
same 'trap "echo bye" EXIT; kill -USR1 $$; echo no'
same 'trap "echo bye; exit 9" EXIT; kill -TERM $$; echo no'
same 'trap "echo bye" EXIT; (sleep 0.1; kill $$) & sleep 0.5; echo no'
same 'trap "echo bye" EXIT; (sleep 0.1; kill $$) & while :; do :; done; echo no'
same 'trap "echo bye" EXIT; (sleep 0.1; kill $$) & wait; echo no'
same 'trap "echo bye" EXIT; (sleep 0.1; kill $$) & x=$(sleep 0.5); echo no'
same 'trap "echo bye" EXIT; (sleep 0.1; kill $$) & read x < <(sleep 0.5); echo no'
same 'trap "echo bye" EXIT; (sleep 0.1; kill $$) & sleep 0.5 | cat; echo no'
same 'trap "echo bye" EXIT; trap "echo term" TERM; kill $$; echo on; trap - TERM; kill $$; echo no'
same 'trap "echo bye" EXIT; trap "" TERM; kill $$; echo on'
same 'trap "echo bye" EXIT; trap - EXIT; kill $$; echo no'
same 'trap "echo bye" EXIT; (kill $BASHPID; echo no) 2>/dev/null; sh -c "kill \$\$"; echo $?'
same '(trap "echo sub" EXIT; kill -TERM $BASHPID; echo no); echo $?'
same 'x=$(trap "echo sub" EXIT; kill -TERM $BASHPID; echo no); echo "$x $?"'
same '(trap "echo sub" EXIT; sleep 0.5; echo no) & sleep 0.1; kill $!; wait $!; echo $?'
same 'f() { trap "echo bye" EXIT; kill $$; echo no; }; f; echo no2'
same 'trap "echo bye" EXIT; sh -c "kill -INT \$\$"; echo on $?'
# a trap interrupts wait, and runs
same 'trap "echo usr" USR1; (sleep 0.1; kill -USR1 $$) & sleep 0.5 & wait; echo $?'
same 'trap "echo usr" USR1; sleep 0.5 & p=$!; (sleep 0.1; kill -USR1 $$) & wait $p; echo $?; wait $p; echo $?'
same 'trap "echo term" TERM; (sleep 0.1; kill $$) & sleep 0.3; echo on; wait; echo $?'
same 'trap "echo usr" USR1; kill -USR1 $$; sleep 0.1 & wait; echo $?'
# signals in background jobs
same 'trap "echo no" TERM; sleep 0.4 & kill $!; wait $!; echo $?'
same 'trap "echo no" TERM; { sleep 0.2; sleep 0.2; } & sleep 0.1; kill $!; wait $!; echo $?'
same 'trap "echo no" USR1; (sleep 0.3; echo no) & sleep 0.1; kill -USR1 $!; wait $!; echo $?'
same 'trap "echo no" TERM; x=$(kill -TERM $BASHPID; echo no); echo "$x $?"'
same 'sleep 0.3 & sleep 0.1; kill -INT $!; wait $!; echo $?; sleep 0.3 & sleep 0.1; kill -QUIT $!; wait $!; echo $?'
same '{ sleep 0.2; sleep 0.1; } & sleep 0.1; kill -INT $!; wait $!; echo $?'
same 'trap "" TERM; sleep 0.1 & kill $!; wait $!; echo $?'
# functions, traps and aliases that change themselves
same 'f() { f() { echo two; }; echo one; }; f; f; g() { unset -f g; echo g; }; g; g 2>/dev/null; echo $?'
same 'f() { if [ $1 -gt 0 ]; then f() { echo "new $1"; }; f $(($1-1)); echo "old $1"; fi; }; f 2'
same 'trap "trap \"echo second\" USR1; echo first" USR1; kill -USR1 $$; kill -USR1 $$; trap "trap - EXIT; echo bye" EXIT'
# deep nesting
same 'c=echo\ deep; for i in {1..1500}; do c="{ $c; }"; done; eval "$c"'
same 'c=echo\ deep; for i in {1..500}; do c="if true; then $c; fi"; done; eval "$c"'
same 'c=echo\ deep; for i in {1..900}; do c="case a in a) $c;; esac"; done; eval "$c"; x=$(eval "$c"); echo $x'
same '(sleep 0.2; echo sub) & sleep 0.1; kill -INT $!; wait $!; echo $?'
same 'trap "echo bye" EXIT; (sleep 0.1; kill -INT $$) & sleep 0.3; echo on'
same 'trap "echo bye" EXIT; (sleep 0.1; kill -INT $$) & while :; do :; done; echo no'
same 'trap "echo bye" EXIT; sh -c "kill -INT \$\$"; echo on'
same 'trap "echo int" INT; (sleep 0.1; kill -INT $$) & sleep 0.3 & wait $!; echo $?'
