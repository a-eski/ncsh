/* vars_tests.c: tests for variables, indexed arrays and associative arrays (vars.c). */

#define _POSIX_C_SOURCE 200809L

#include <setjmp.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "../src/ttyio/ttyio.h"
#include "../src/vars.h"
#include "etest.h"
#include "lib/arena_test_helper.h"
#include "lib/shell_test_helper.h"

// globals the interpreter expects (normally defined in main.c)
jmp_buf env_jmp_buf;
sig_atomic_t vm_child_pid;
volatile int sigwinch_caught;

extern char** environ;

#define VARS_TEST_SETUP                                                                                                \
    ARENA_TEST_SETUP;                                                                                                  \
    Shell shell = {0};                                                                                                 \
    shell_init(&shell, &arena, environ)

static bool str_is(Str* s, const char* expected)
{
    return s && s->value && !strcmp(s->value, expected);
}

void vars_set_get_unset_test()
{
    VARS_TEST_SETUP;
    eassert(!vars_get(shell.vars, Str_Lit("NCSH_TEST_X")));
    eassert(vars_set_str(&shell, Str_Lit("NCSH_TEST_X"), Str_Lit("one")));
    Var* v = vars_get(shell.vars, Str_Lit("NCSH_TEST_X"));
    eassert(v && v->type == V_STR && str_is(&v->val.s, "one"));
    eassert(vars_set_str(&shell, Str_Lit("NCSH_TEST_X"), Str_Lit("two")));
    eassert(str_is(&vars_get(shell.vars, Str_Lit("NCSH_TEST_X"))->val.s, "two"));
    eassert(vars_unset(&shell, Str_Lit("NCSH_TEST_X")));
    eassert(!vars_get(shell.vars, Str_Lit("NCSH_TEST_X")));
    ARENA_TEST_TEARDOWN;
}

void vars_readonly_unset_fails_test()
{
    VARS_TEST_SETUP;
    eassert(vars_set_str(&shell, Str_Lit("RO"), Str_Lit("1")));
    vars_get(shell.vars, Str_Lit("RO"))->readonly = true;
    eassert(!vars_unset(&shell, Str_Lit("RO")));
    eassert(vars_get(shell.vars, Str_Lit("RO")));
    eassert(!vars_array(&shell, Str_Lit("RO"), true));
    eassert(!vars_assoc(&shell, Str_Lit("RO"), true));
    ARENA_TEST_TEARDOWN;
}

void array_sparse_sorted_test()
{
    VARS_TEST_SETUP;
    Array* arr = vars_array(&shell, Str_Lit("a"), true);
    eassert(arr && arr->count == 0 && array_max(arr) == -1);
    array_set(arr, 5, Str_Lit("five"), &shell.arena);
    array_set(arr, 1, Str_Lit("one"), &shell.arena);
    array_set(arr, 3, Str_Lit("three"), &shell.arena);
    eassert(arr->count == 3 && array_max(arr) == 5);
    eassert(arr->idx[0] == 1 && arr->idx[1] == 3 && arr->idx[2] == 5);
    eassert(str_is(array_get(arr, 3), "three"));
    eassert(!array_get(arr, 2));
    array_set(arr, 3, Str_Lit("THREE"), &shell.arena); // replaces
    eassert(arr->count == 3 && str_is(array_get(arr, 3), "THREE"));
    array_unset(arr, 3);
    eassert(arr->count == 2 && !array_get(arr, 3));
    array_unset(arr, 42); // not set: nothing happens
    eassert(arr->count == 2);
    eassert(vars_array_get(shell.vars, Str_Lit("a")) == arr);
    ARENA_TEST_TEARDOWN;
}

void array_grows_test()
{
    VARS_TEST_SETUP;
    Array* arr = vars_array(&shell, Str_Lit("big"), true);
    for (int64_t i = 999; i >= 0; --i) {
        char buf[16];
        snprintf(buf, sizeof(buf), "%ld", (long)i);
        array_set(arr, i, Str_Get(buf), &shell.arena);
    }
    eassert(arr->count == 1000 && array_max(arr) == 999);
    eassert(str_is(array_get(arr, 0), "0") && str_is(array_get(arr, 500), "500"));
    ARENA_TEST_TEARDOWN;
}

void array_from_scalar_test()
{
    VARS_TEST_SETUP;
    eassert(vars_set_str(&shell, Str_Lit("s"), Str_Lit("scalar")));
    eassert(!vars_array_get(shell.vars, Str_Lit("s")));
    Array* arr = vars_array(&shell, Str_Lit("s"), false); // s[1]=x: the scalar becomes element 0
    eassert(arr && str_is(array_get(arr, 0), "scalar"));
    arr = vars_array(&shell, Str_Lit("s"), true); // s=(...): starts empty
    eassert(arr && arr->count == 0);
    ARENA_TEST_TEARDOWN;
}

void assoc_insertion_order_test()
{
    VARS_TEST_SETUP;
    Assoc* m = vars_assoc(&shell, Str_Lit("m"), true);
    eassert(m && m->count == 0);
    assoc_set(m, Str_Lit("zebra"), Str_Lit("z"), &shell.arena);
    assoc_set(m, Str_Lit("apple"), Str_Lit("a"), &shell.arena);
    assoc_set(m, Str_Lit("mango"), Str_Lit("m"), &shell.arena);
    eassert(m->count == 3);
    eassert(str_is(&m->keys[0], "zebra") && str_is(&m->keys[1], "apple") && str_is(&m->keys[2], "mango"));
    eassert(str_is(assoc_get(m, Str_Lit("apple")), "a"));
    eassert(!assoc_get(m, Str_Lit("nope")));
    assoc_set(m, Str_Lit("apple"), Str_Lit("A"), &shell.arena); // replaces in place
    eassert(m->count == 3 && str_is(&m->keys[1], "apple") && str_is(assoc_get(m, Str_Lit("apple")), "A"));
    assoc_unset(m, Str_Lit("zebra"), &shell.arena);
    eassert(m->count == 2 && !assoc_get(m, Str_Lit("zebra")));
    eassert(str_is(assoc_get(m, Str_Lit("mango")), "m")); // the index still finds the others
    assoc_unset(m, Str_Lit("nope"), &shell.arena);
    eassert(m->count == 2);
    eassert(vars_assoc_get(shell.vars, Str_Lit("m")) == m);
    ARENA_TEST_TEARDOWN;
}

void assoc_many_keys_test()
{
    VARS_TEST_SETUP;
    Assoc* m = vars_assoc(&shell, Str_Lit("many"), true);
    for (int i = 0; i < 2000; ++i) {
        char k[16], v[16];
        snprintf(k, sizeof(k), "key%d", i);
        snprintf(v, sizeof(v), "%d", i * 2);
        assoc_set(m, Str_Get(k), Str_Get(v), &shell.arena);
    }
    eassert(m->count == 2000);
    for (int i = 0; i < 2000; i += 7) {
        char k[16], v[16];
        snprintf(k, sizeof(k), "key%d", i);
        snprintf(v, sizeof(v), "%d", i * 2);
        eassert(str_is(assoc_get(m, Str_Get(k)), v));
    }
    for (int i = 0; i < 2000; i += 2) {
        char k[16];
        snprintf(k, sizeof(k), "key%d", i);
        assoc_unset(m, Str_Get(k), &shell.arena);
    }
    eassert(m->count == 1000);
    eassert(!assoc_get(m, Str_Lit("key10")) && str_is(assoc_get(m, Str_Lit("key11")), "22"));
    eassert(str_is(&m->keys[0], "key1")); // order kept after removals
    ARENA_TEST_TEARDOWN;
}

void assoc_from_scalar_and_array_test()
{
    VARS_TEST_SETUP;
    eassert(vars_set_str(&shell, Str_Lit("s"), Str_Lit("scalar")));
    Assoc* m = vars_assoc(&shell, Str_Lit("s"), false);
    eassert(m && str_is(assoc_get(m, Str_Lit("0")), "scalar"));
    Array* arr = vars_array(&shell, Str_Lit("arr"), true);
    eassert(arr);
    eassert(!vars_assoc(&shell, Str_Lit("arr"), false)); // an indexed array can't become associative
    eassert(!vars_assoc_get(shell.vars, Str_Lit("arr")));
    ARENA_TEST_TEARDOWN;
}

void vars_tests()
{
    etest_start();

    etest_run(vars_set_get_unset_test);
    etest_run(vars_readonly_unset_fails_test);
    etest_run(array_sparse_sorted_test);
    etest_run(array_grows_test);
    etest_run(array_from_scalar_test);
    etest_run(assoc_insertion_order_test);
    etest_run(assoc_many_keys_test);
    etest_run(assoc_from_scalar_and_array_test);

    etest_finish();
}

#ifndef TEST_ALL
int main()
{
    tty_init_caps();
    vars_tests();
    tty_deinit_caps();
    return EXIT_SUCCESS;
}
#endif /* ifndef TEST_ALL */
