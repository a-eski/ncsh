/* exec_tests.c: tests for the executor (exec.c). Scripts run in a real shell, the results are checked through its
 * variables and exit status. The same behavior is compared against bash in tests/compare. */

#define _POSIX_C_SOURCE 200809L

#include <signal.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "../../src/alias.h"
#include "../../src/defines.h"
#include "../../src/interpreter/exec.h"
#include "../../src/interpreter/lex.h"
#include "../../src/interpreter/interpreter.h"
#include "../../src/ttyio/ttyio.h"
#include "../../src/vars.h"
#include "../etest.h"
#include "../lib/arena_test_helper.h"
#include "../lib/shell_test_helper.h"

// globals the interpreter expects (normally defined in main.c)
sig_atomic_t vm_child_pid;
volatile int sigwinch_caught;

extern char** environ;

#define EXEC_TEST_SETUP                                                                                                \
    ARENA_TEST_SETUP;                                                                                                  \
    SCRATCH_ARENA_TEST_SETUP;                                                                                          \
    Shell shell = {0};                                                                                                 \
    shell_init(&shell, &a, environ)

#define EXEC_TEST_TEARDOWN                                                                                             \
    vars_free(&shell);                                                                                                 \
    env_free(&shell);                                                                                                  \
    exec_free(&shell);                                                                                                 \
    SCRATCH_ARENA_TEST_TEARDOWN;                                                                                       \
    ARENA_TEST_TEARDOWN

static int run(Shell* shell, const char* source, Arena scratch)
{
    shell->exit_requested = false;
    return interpreter_run_source(shell, (Str){.value = (char*)source, .length = strlen(source)}, scratch);
}

static bool var_is(Shell* shell, const char* name, const char* expected)
{
    Var* var = vars_get(shell->vars, Str_Get((char*)name));
    if (!var || var->type != V_STR || strcmp(var->val.s.value, expected)) {
        printf("%s is '%s', expected '%s'\n", name, var && var->type == V_STR ? var->val.s.value : "(unset)", expected);
        return false;
    }
    return true;
}

static bool var_unset(Shell* shell, const char* name)
{
    return !vars_get(shell->vars, Str_Get((char*)name));
}

void exec_if_test()
{
    EXEC_TEST_SETUP;

    run(&shell, "x=2; if [ $x -eq 1 ]; then r=one; elif [ $x -eq 2 ]; then r=two; s=also; else r=other; fi", s);
    eassert(var_is(&shell, "r", "two"));
    eassert(var_is(&shell, "s", "also"));
    run(&shell, "if false; then r=then; else r=else; r2=else2; fi", s);
    eassert(var_is(&shell, "r", "else"));
    eassert(var_is(&shell, "r2", "else2"));
    run(&shell, "if false; then r=no; fi", s);
    eassert(shell.status == 0); // no branch ran

    EXEC_TEST_TEARDOWN;
}

void exec_loops_test()
{
    EXEC_TEST_SETUP;

    run(&shell, "n=0; out=; while [ $n -lt 5 ]; do n=$((n + 1)); [ $n = 2 ] && continue; [ $n = 4 ] && break; "
                "out=$out$n; done",
        s);
    eassert(var_is(&shell, "out", "13"));
    run(&shell, "out=; for i in a b; do for j in 1 2 3; do [ $j = 2 ] && continue 2; out=$out$i$j; done; done", s);
    eassert(var_is(&shell, "out", "a1b1"));
    run(&shell, "out=; for i in 1 2; do for j in 1 2; do out=$out$i$j; break 2; done; done", s);
    eassert(var_is(&shell, "out", "11"));
    run(&shell, "n=0; until [ $n = 3 ]; do n=$((n + 1)); done", s);
    eassert(var_is(&shell, "n", "3"));
    run(&shell, "out=; for ((i = 0; i < 3; i++)); do out=$out$i; done", s);
    eassert(var_is(&shell, "out", "012"));
    run(&shell, "for i in 1 2; do false; done", s);
    eassert(shell.status == 1); // the last command of the body

    EXEC_TEST_TEARDOWN;
}

void exec_case_test()
{
    EXEC_TEST_SETUP;

    run(&shell, "f=src/a.c; case $f in *.h) r=header;; *.c | *.cc) r=source;; *) r=other;; esac", s);
    eassert(var_is(&shell, "r", "source"));
    run(&shell, "case x in y) r=y;; esac", s);
    eassert(shell.status == 0);
    run(&shell, "p='*'; case abc in \"$p\") r=quoted;; $p) r=pattern;; esac", s);
    eassert(var_is(&shell, "r", "pattern"));
    run(&shell, "case abc in a*) r=first;;& *c) r2=second;; esac", s);
    eassert(var_is(&shell, "r", "first"));
    eassert(var_is(&shell, "r2", "second"));

    EXEC_TEST_TEARDOWN;
}

void exec_functions_test()
{
    EXEC_TEST_SETUP;

    run(&shell, "x=global; f() { local x=inner; y=$x; r=$1$2; return 3; }; f a b", s);
    eassert(shell.status == 3);
    eassert(var_is(&shell, "x", "global"));
    eassert(var_is(&shell, "y", "inner"));
    eassert(var_is(&shell, "r", "ab"));
    run(&shell, "fact() { if [ $1 -le 1 ]; then echo 1; else echo $(( $1 * $(fact $(( $1 - 1 ))) )); fi; }; "
                "r=$(fact 5)",
        s);
    eassert(var_is(&shell, "r", "120"));
    run(&shell, "function g { r=$#; }; g 1 2 3", s);
    eassert(var_is(&shell, "r", "3"));
    run(&shell, "set -- outer; h() { :; }; h inner; r=$1", s); // parameters come back after the call
    eassert(var_is(&shell, "r", "outer"));
    run(&shell, "u() { local unset_local; r=${unset_local-none}; }; unset_local=set; u", s);
    eassert(var_is(&shell, "r", "none"));
    eassert(var_is(&shell, "unset_local", "set"));

    EXEC_TEST_TEARDOWN;
}

void exec_functions_table_test()
{
    EXEC_TEST_SETUP;

    eassert(!exec_is_function(&shell, Str_Lit("f1"))); // none yet
    exec_unset_function(&shell, Str_Lit("f1"));
    run(&shell, "for i in {1..100}; do eval \"f$i() { r=$i; }\"; done", s);
    eassert(shell.funcs.count == 100);
    run(&shell, "f1; r1=$r; f100", s);
    eassert(var_is(&shell, "r1", "1") && var_is(&shell, "r", "100"));

    run(&shell, "unset -f f1", s); // the others stay in order
    eassert(shell.funcs.count == 99 && !exec_is_function(&shell, Str_Lit("f1")));
    eassert(estrcmp(shell.funcs.keys[0], Str_Lit("f2")) && estrcmp(shell.funcs.keys[98], Str_Lit("f100")));

    run(&shell, "f2() { f2() { r=new; }; unset -f f3; r=old; }; f3() { f2; r=$r-3; }; f3", s); // while they run
    eassert(var_is(&shell, "r", "old-3") && shell.funcs.count == 98);
    run(&shell, "f2", s);
    eassert(var_is(&shell, "r", "new"));

    EXEC_TEST_TEARDOWN;
}

void exec_and_or_not_test()
{
    EXEC_TEST_SETUP;

    run(&shell, "true && r=and", s);
    eassert(var_is(&shell, "r", "and"));
    run(&shell, "false && r2=no", s);
    eassert(var_unset(&shell, "r2"));
    eassert(shell.status == 1);
    run(&shell, "false || r=or", s);
    eassert(var_is(&shell, "r", "or"));
    run(&shell, "! false", s);
    eassert(shell.status == 0);
    run(&shell, "! true", s);
    eassert(shell.status == 1);

    EXEC_TEST_TEARDOWN;
}

void exec_cond_test()
{
    EXEC_TEST_SETUP;

    run(&shell, "[[ abc == a* ]]", s);
    eassert(shell.status == 0);
    run(&shell, "[[ abc == \"a*\" ]]", s); // quoted: matched literally
    eassert(shell.status == 1);
    run(&shell, "[[ -n x && ( 1 -lt 2 || -z y ) ]]", s);
    eassert(shell.status == 0);
    run(&shell, "[[ 2+3 -eq 5 ]]", s); // arithmetic operands
    eassert(shell.status == 0);
    run(&shell, "[[ abc =~ ^a.c$ ]]", s);
    eassert(shell.status == 0);
    run(&shell, "x='a b'; [[ $x == 'a b' ]]", s); // no field splitting
    eassert(shell.status == 0);

    EXEC_TEST_TEARDOWN;
}

void exec_test_builtin_test()
{
    EXEC_TEST_SETUP;

    run(&shell, "[ abc = abc ]", s);
    eassert(shell.status == 0);
    run(&shell, "[ 3 -gt 5 ]", s);
    eassert(shell.status == 1);
    run(&shell, "[ -d / -a ! -f / ]", s);
    eassert(shell.status == 0);
    run(&shell, "[ x -eq 1 ]", s);
    eassert(shell.status == 2);
    run(&shell, "[ -n ]", s); // one argument: a non-empty string
    eassert(shell.status == 0);
    run(&shell, "test", s);
    eassert(shell.status == 1);

    EXEC_TEST_TEARDOWN;
}

void exec_redirection_test()
{
    EXEC_TEST_SETUP;

    char dir[] = "/tmp/ncsh-exec-test-XXXXXX";
    eassert(mkdtemp(dir));
    (void)vars_set_str(&shell, Str_Lit("dir"), Str_Get(dir));

    run(&shell, "echo one > $dir/f; echo two >> $dir/f; r=$(cat $dir/f)", s);
    eassert(var_is(&shell, "r", "one\ntwo"));
    run(&shell, "{ echo a; echo b; } > $dir/g; r=$(wc -l < $dir/g)", s);
    eassert(var_is(&shell, "r", "2"));
    run(&shell, "r=$(cat <<EOF\nx $dir\nEOF\n)", s);
    char expected[64];
    snprintf(expected, sizeof(expected), "x %s", dir);
    eassert(var_is(&shell, "r", expected));
    run(&shell, "r=$(cat <<'EOF'\n$dir\nEOF\n)", s);
    eassert(var_is(&shell, "r", "$dir"));
    run(&shell, "r=$(cat <<< 'here string')", s);
    eassert(var_is(&shell, "r", "here string"));
    run(&shell, "r=$(ls /nonexistent-ncsh 2>&1 >/dev/null | wc -l)", s);
    eassert(var_is(&shell, "r", "1"));
    run(&shell, "for i in 1 2; do echo $i; done > $dir/h; r=$(cat $dir/h)", s);
    eassert(var_is(&shell, "r", "1\n2"));

    char path[128];
    snprintf(path, sizeof(path), "%s/f", dir);
    unlink(path);
    snprintf(path, sizeof(path), "%s/g", dir);
    unlink(path);
    snprintf(path, sizeof(path), "%s/h", dir);
    unlink(path);
    rmdir(dir);

    EXEC_TEST_TEARDOWN;
}

void exec_pipeline_test()
{
    EXEC_TEST_SETUP;

    run(&shell, "r=$(echo b a | tr ' ' '\\n' | sort | tr -d '\\n')", s);
    eassert(var_is(&shell, "r", "ab"));
    run(&shell, "r=$(yes | head -2 | wc -l)", s); // the writer is ended by SIGPIPE, the pipeline doesn't hang
    eassert(var_is(&shell, "r", "2"));
    run(&shell, "true | false", s);
    eassert(shell.status == 1); // the last command's status
    run(&shell, "x=1; echo | x=2; r=$x", s); // pipeline parts run in subshells
    eassert(var_is(&shell, "r", "1"));

    EXEC_TEST_TEARDOWN;
}

void exec_subshell_group_test()
{
    EXEC_TEST_SETUP;

    run(&shell, "x=1; (x=2); r=$x", s);
    eassert(var_is(&shell, "r", "1"));
    run(&shell, "x=1; { x=2; }; r=$x", s);
    eassert(var_is(&shell, "r", "2"));
    run(&shell, "(exit 4)", s);
    eassert(shell.status == 4);
    eassert(!shell.exit_requested);

    EXEC_TEST_TEARDOWN;
}

void exec_errors_test()
{
    EXEC_TEST_SETUP;

    int rv = run(&shell, "r=ran; if true; then fi", s);
    eassert(rv == EXIT_SYNTAX_ERROR);
    eassert(var_unset(&shell, "r")); // a syntax error runs nothing on the line
    eassert(shell.status == 2);
    run(&shell, "break; r=after", s); // break outside a loop does nothing
    eassert(var_is(&shell, "r", "after"));
    run(&shell, "return", s);
    eassert(shell.status == 1);
    rv = run(&shell, "exit 5; r=not", s);
    eassert(rv == EXIT_SUCCESS_END);
    eassert(shell.status == 5);

    EXEC_TEST_TEARDOWN;
}

void exec_eval_source_test()
{
    EXEC_TEST_SETUP;

    run(&shell, "cmd='r=evaluated'; eval $cmd", s);
    eassert(var_is(&shell, "r", "evaluated"));
    run(&shell, "eval 'for i in 1 2; do r2=$i; done'", s);
    eassert(var_is(&shell, "r2", "2"));

    char path[] = "/tmp/ncsh-exec-source-XXXXXX";
    int fd = mkstemp(path);
    eassert(fd >= 0);
    const char* script = "sourced=$1\nf() { r3=fn; }\n";
    eassert(write(fd, script, strlen(script)) == (ssize_t)strlen(script));
    close(fd);
    (void)vars_set_str(&shell, Str_Lit("path"), Str_Get(path));
    run(&shell, ". $path arg; f", s);
    eassert(var_is(&shell, "sourced", "arg"));
    eassert(var_is(&shell, "r3", "fn"));
    unlink(path);

    EXEC_TEST_TEARDOWN;
}

static bool element_is(Shell* shell, const char* name, int64_t idx, const char* expected)
{
    Array* a = vars_array_get(shell->vars, Str_Get((char*)name));
    Str* v = a ? array_get(a, idx) : NULL;
    if (!v || strcmp(v->value, expected)) {
        printf("%s[%lld] is '%s', expected '%s'\n", name, (long long)idx, v ? v->value : "(unset)", expected);
        return false;
    }
    return true;
}

void exec_arrays_test()
{
    EXEC_TEST_SETUP;

    run(&shell, "a=(x \"y z\" w); a[5]=five; a+=(more); unset 'a[0]'", s);
    eassert(element_is(&shell, "a", 1, "y z"));
    eassert(element_is(&shell, "a", 5, "five"));
    eassert(element_is(&shell, "a", 6, "more"));
    eassert(array_get(vars_array_get(shell.vars, Str_Lit("a")), 0) == NULL);
    run(&shell, "r=${#a[@]}; k=\"${!a[@]}\"", s);
    eassert(var_is(&shell, "r", "4"));
    eassert(var_is(&shell, "k", "1 2 5 6"));
    run(&shell, "b=([3]=c [1]=a); i=1; b[i+1]=mid; r=\"${b[*]}\"", s);
    eassert(var_is(&shell, "r", "a mid c"));
    run(&shell, "n=(1 2 3); (( n[1] *= 10 )); r=$(( n[0] + n[1] + n[-1] ))", s);
    eassert(var_is(&shell, "r", "24"));
    run(&shell, "f() { local -a l=(p q); r=${l[1]}; }; l=(outer); f; r2=${l[0]}", s);
    eassert(var_is(&shell, "r", "q"));
    eassert(var_is(&shell, "r2", "outer"));
    run(&shell, "read -a fields <<< 'one two three'", s);
    eassert(element_is(&shell, "fields", 2, "three"));
    run(&shell, "[[ key=value =~ ^([^=]+)=(.*)$ ]]", s);
    eassert(element_is(&shell, "BASH_REMATCH", 1, "key"));
    eassert(element_is(&shell, "BASH_REMATCH", 2, "value"));
    run(&shell, "true | false | true; r=\"${PIPESTATUS[@]}\"", s);
    eassert(var_is(&shell, "r", "0 1 0"));

    EXEC_TEST_TEARDOWN;
}

void exec_assoc_mapfile_test()
{
    EXEC_TEST_SETUP;

    run(&shell, "declare -A m=([a]=1 [\"b c\"]=two); k='b c'; r=${m[$k]}; m[z]+=3; n=${#m[@]}", s);
    eassert(var_is(&shell, "r", "two"));
    eassert(var_is(&shell, "n", "3"));
    Assoc* m = vars_assoc_get(shell.vars, Str_Lit("m"));
    eassert(m && assoc_get(m, Str_Lit("z")) && !strcmp(assoc_get(m, Str_Lit("z"))->value, "3"));
    run(&shell, "unset 'm[a]'; [[ -v m[a] ]] || r=gone; (( m[count] += 2 )); c=${m[count]}", s);
    eassert(var_is(&shell, "r", "gone"));
    eassert(var_is(&shell, "c", "2"));
    run(&shell, "mapfile -t lines <<< $'x\\ny\\nz'; r=${lines[2]}; n=${#lines[@]}", s);
    eassert(var_is(&shell, "r", "z"));
    eassert(var_is(&shell, "n", "3"));
    run(&shell, "mapfile -t from < <(printf 'p\\nq\\n'); r=${from[1]}", s);
    eassert(var_is(&shell, "r", "q"));

    EXEC_TEST_TEARDOWN;
}

// the words of line after alias expansion, joined with spaces
static bool aliases_give(const char* line, const char* expected, Arena scratch)
{
    Lexemes lexemes = {0};
    lex(Str_Get((char*)line), &lexemes, &scratch);
    interpreter_expand_aliases(&lexemes, &scratch);
    char out[512] = {0};
    size_t n = 0;
    for (size_t i = 0; i < lexemes.count; ++i) {
        n += (size_t)snprintf(out + n, sizeof(out) - n, "%s%s", i ? " " : "", lexemes.strs[i].value);
    }
    if (strcmp(out, expected)) {
        printf("'%s' expanded to '%s', expected '%s'\n", line, out, expected);
        return false;
    }
    return true;
}

void exec_aliases_test()
{
    EXEC_TEST_SETUP;

    alias_set(Str_Lit("ll"), Str_Lit("ls -l"));
    alias_set(Str_Lit("l"), Str_Lit("ls | less"));
    alias_set(Str_Lit("ls"), Str_Lit("ls --color"));
    alias_set(Str_Lit("sudo"), Str_Lit("sudo "));
    alias_set(Str_Lit("g"), Str_Lit("git status; echo done"));

    eassert(aliases_give("ll /tmp", "ls --color -l /tmp", s)); // an alias in an alias, not itself again
    eassert(aliases_give("l", "ls --color | less", s));
    eassert(aliases_give("echo ll", "echo ll", s));            // only where a command starts
    eassert(aliases_give("echo a; ll && ll | ll", "echo a ; ls --color -l && ls --color -l | ls --color -l", s));
    eassert(aliases_give("\"ll\"", "\"ll\"", s));                // quoted: not an alias
    eassert(aliases_give("sudo ll", "sudo ls --color -l", s)); // a blank at the end: the next word too
    eassert(aliases_give("X=1 ll", "X=1 ls --color -l", s));
    eassert(aliases_give("if ll; then g; fi", "if ls --color -l ; then git status ; echo done ; fi", s));
    eassert(aliases_give("cat > ll", "cat > ll", s));          // a file name

    alias_delete();
    EXEC_TEST_TEARDOWN;
}

void exec_tests()
{
    etest_start();

    etest_run(exec_if_test);
    etest_run(exec_loops_test);
    etest_run(exec_case_test);
    etest_run(exec_functions_test);
    etest_run(exec_functions_table_test);
    etest_run(exec_and_or_not_test);
    etest_run(exec_cond_test);
    etest_run(exec_test_builtin_test);
    etest_run(exec_redirection_test);
    etest_run(exec_pipeline_test);
    etest_run(exec_subshell_group_test);
    etest_run(exec_errors_test);
    etest_run(exec_eval_source_test);
    etest_run(exec_arrays_test);
    etest_run(exec_aliases_test);
    etest_run(exec_assoc_mapfile_test);

    etest_finish();
}

#ifndef TEST_ALL
int main(void)
{
    tty_init_caps();
    exec_tests();
    tty_deinit_caps();

    return EXIT_SUCCESS;
}
#endif /* ifndef TEST_ALL */
