/* vars_tests.c: tests for variables, indexed arrays and associative arrays (vars.c). */

#define _POSIX_C_SOURCE 200809L

#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "../src/ttyio/ttyio.h"
#include "../src/vars.h"
#include "etest.h"
#include "lib/arena_test_helper.h"
#include "lib/shell_test_helper.h"

// globals the interpreter expects (normally defined in main.c)
sig_atomic_t vm_child_pid;
volatile int sigwinch_caught;

extern char** environ;

#define VARS_TEST_SETUP                                                                                                \
    ARENA_TEST_SETUP;                                                                                                  \
    Shell shell = {0};                                                                                                 \
    shell_init(&shell, &arena, environ)

#define VARS_TEST_TEARDOWN                                                                                             \
    vars_free(&shell);                                                                                                 \
    env_free(&shell);                                                                                                  \
    ARENA_TEST_TEARDOWN

static bool str_is(Str* s, const char* expected)
{
    return s && s->value && !strcmp(s->value, expected);
}

void vars_str_test()
{
    VARS_TEST_SETUP;
    Str name = Str_Lit("NCSH_VARS_STR_TEST");
    eassert(!vars_str(shell.vars, name).value);
    setenv(name.value, "environment", 1);
    eassert(estrcmp(vars_str(shell.vars, name), Str_Lit("environment")));
    eassert(vars_set_str(&shell, name, Str_Lit("shell"))); // the shell's variable first
    eassert(estrcmp(vars_str(shell.vars, name), Str_Lit("shell")));
    eassert(!strcmp(getenv(name.value), "shell")); // exported, like all that are in the environment
    eassert(vars_array(&shell, name, true) && !vars_str(shell.vars, name).value);
    unsetenv(name.value);
    VARS_TEST_TEARDOWN;
}

void vars_long_name_exported_test()
{
    VARS_TEST_SETUP;
    char name[400];
    memset(name, 'n', sizeof(name) - 1);
    name[sizeof(name) - 1] = 0;
    setenv(name, "old", 1);
    eassert(vars_set_str(&shell, Str_Get(name), Str_Lit("new")));
    eassert(!strcmp(getenv(name), "new"));
    unsetenv(name);
    VARS_TEST_TEARDOWN;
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
    VARS_TEST_TEARDOWN;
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
    VARS_TEST_TEARDOWN;
}

void array_sparse_sorted_test()
{
    VARS_TEST_SETUP;
    Array* arr = vars_array(&shell, Str_Lit("a"), true);
    eassert(arr && arr->count == 0 && array_max(arr) == -1);
    array_set(arr, 5, Str_Lit("five"));
    array_set(arr, 1, Str_Lit("one"));
    array_set(arr, 3, Str_Lit("three"));
    eassert(arr->count == 3 && array_max(arr) == 5);
    eassert(arr->idx[0] == 1 && arr->idx[1] == 3 && arr->idx[2] == 5);
    eassert(str_is(array_get(arr, 3), "three"));
    eassert(!array_get(arr, 2));
    array_set(arr, 3, Str_Lit("THREE")); // replaces
    eassert(arr->count == 3 && str_is(array_get(arr, 3), "THREE"));
    array_unset(arr, 3);
    eassert(arr->count == 2 && !array_get(arr, 3));
    array_unset(arr, 42); // not set: nothing happens
    eassert(arr->count == 2);
    eassert(vars_array_get(shell.vars, Str_Lit("a")) == arr);
    VARS_TEST_TEARDOWN;
}

void array_grows_test()
{
    VARS_TEST_SETUP;
    Array* arr = vars_array(&shell, Str_Lit("big"), true);
    for (int64_t i = 999; i >= 0; --i) {
        char buf[16];
        snprintf(buf, sizeof(buf), "%ld", (long)i);
        array_set(arr, i, Str_Get(buf));
    }
    eassert(arr->count == 1000 && array_max(arr) == 999);
    eassert(str_is(array_get(arr, 0), "0") && str_is(array_get(arr, 500), "500"));
    VARS_TEST_TEARDOWN;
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
    VARS_TEST_TEARDOWN;
}

void assoc_insertion_order_test()
{
    VARS_TEST_SETUP;
    Assoc* m = vars_assoc(&shell, Str_Lit("m"), true);
    eassert(m && m->table.count == 0);
    assoc_set(m, Str_Lit("zebra"), Str_Lit("z"));
    assoc_set(m, Str_Lit("apple"), Str_Lit("a"));
    assoc_set(m, Str_Lit("mango"), Str_Lit("m"));
    eassert(m->table.count == 3);
    eassert(str_is(&m->table.keys[0], "zebra") && str_is(&m->table.keys[1], "apple"));
    eassert(str_is(&m->table.keys[2], "mango"));
    eassert(str_is(assoc_get(m, Str_Lit("apple")), "a"));
    eassert(!assoc_get(m, Str_Lit("nope")));
    assoc_set(m, Str_Lit("apple"), Str_Lit("A")); // replaces in place
    eassert(m->table.count == 3 && str_is(&m->table.keys[1], "apple") && str_is(assoc_get(m, Str_Lit("apple")), "A"));
    assoc_unset(m, Str_Lit("zebra"));
    eassert(m->table.count == 2 && !assoc_get(m, Str_Lit("zebra")));
    eassert(str_is(assoc_get(m, Str_Lit("mango")), "m")); // the index still finds the others
    assoc_unset(m, Str_Lit("nope"));
    eassert(m->table.count == 2);
    eassert(vars_assoc_get(shell.vars, Str_Lit("m")) == m);
    VARS_TEST_TEARDOWN;
}

void assoc_many_keys_test()
{
    VARS_TEST_SETUP;
    Assoc* m = vars_assoc(&shell, Str_Lit("many"), true);
    for (int i = 0; i < 2000; ++i) {
        char k[16], v[16];
        snprintf(k, sizeof(k), "key%d", i);
        snprintf(v, sizeof(v), "%d", i * 2);
        assoc_set(m, Str_Get(k), Str_Get(v));
    }
    eassert(m->table.count == 2000);
    for (int i = 0; i < 2000; i += 7) {
        char k[16], v[16];
        snprintf(k, sizeof(k), "key%d", i);
        snprintf(v, sizeof(v), "%d", i * 2);
        eassert(str_is(assoc_get(m, Str_Get(k)), v));
    }
    for (int i = 0; i < 2000; i += 2) {
        char k[16];
        snprintf(k, sizeof(k), "key%d", i);
        assoc_unset(m, Str_Get(k));
    }
    eassert(m->table.count == 1000);
    eassert(!assoc_get(m, Str_Lit("key10")) && str_is(assoc_get(m, Str_Lit("key11")), "22"));
    eassert(str_is(&m->table.keys[0], "key1")); // order kept after removals
    VARS_TEST_TEARDOWN;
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
    VARS_TEST_TEARDOWN;
}

void vars_table_grows_test()
{
    VARS_TEST_SETUP;

    eassert(vars_set_str(&shell, Str_Lit("first"), Str_Lit("1")));
    vars_add_or_get(shell.vars, Str_Lit("ro"))->readonly = true; // readonly ro: no value
    Var* first = vars_get(shell.vars, Str_Lit("first"));
    char name[32];
    for (int i = 0; i < 10000; ++i) {
        snprintf(name, sizeof(name), "v%d", i);
        eassert(vars_set_str(&shell, Str_Get(name), Str_Get(name + 1)));
    }
    eassert(vars_get(shell.vars, Str_Lit("first")) == first); // its address didn't change
    for (int i = 0; i < 10000; ++i) {
        snprintf(name, sizeof(name), "v%d", i);
        Var* v = vars_get(shell.vars, Str_Get(name));
        eassert(v && str_is(&v->val.s, name + 1));
    }
    eassert(!vars_get(shell.vars, Str_Lit("ro")));
    eassert(!vars_set_str(&shell, Str_Lit("ro"), Str_Lit("x"))); // still readonly

    VARS_TEST_TEARDOWN;
}

void vars_unset_names_are_reused_test()
{
    VARS_TEST_SETUP;

    char name[32];
    for (int i = 0; i < 10000; ++i) { // never more than one at a time: the table stays small
        snprintf(name, sizeof(name), "v%d", i);
        eassert(vars_set_str(&shell, Str_Get(name), Str_Lit("x")));
        eassert(vars_unset(&shell, Str_Get(name)));
    }
    eassert(shell.vars->table.capacity <= 1024);
    eassert(!vars_get(shell.vars, Str_Lit("v5")));
    eassert(vars_set_str(&shell, Str_Lit("v5"), Str_Lit("again")));
    eassert(str_is(&vars_get(shell.vars, Str_Lit("v5"))->val.s, "again"));

    VARS_TEST_TEARDOWN;
}

// dropping the unset variables goes through all of them: it must not happen for every name when most are in use
void vars_unset_names_in_full_table_test()
{
    VARS_TEST_SETUP;

    char name[32];
    for (int i = 0; i < (1 << 16) - 2; ++i) {
        snprintf(name, sizeof(name), "live%d", i);
        eassert(vars_set_str(&shell, Str_Get(name), Str_Lit("x")));
    }
    alarm(10); // a few ms, or minutes when it does
    for (int i = 0; i < 50000; ++i) {
        snprintf(name, sizeof(name), "v%d", i);
        eassert(vars_set_str(&shell, Str_Get(name), Str_Lit("x")));
        eassert(vars_unset(&shell, Str_Get(name)));
    }
    alarm(0);
    eassert(shell.vars->table.capacity <= 1 << 17);

    VARS_TEST_TEARDOWN;
}

void var_take_put_test()
{
    VARS_TEST_SETUP;

    Array* arr = vars_array(&shell, Str_Lit("a"), true);
    array_set(arr, 0, Str_Lit("one"));
    Var* v = vars_get(shell.vars, Str_Lit("a"));
    Var saved = var_take(v); // moved, not shared
    eassert(saved.type == V_ARRAY && saved.val.a == arr);
    eassert(!vars_get(shell.vars, Str_Lit("a")));
    eassert(vars_slot(shell.vars, Str_Lit("a")) == v);
    eassert(vars_set_str(&shell, Str_Lit("a"), Str_Lit("local")));
    eassert(str_is(array_get(arr, 0), "one"));
    var_put(v, saved);
    eassert(vars_array_get(shell.vars, Str_Lit("a")) == arr && str_is(array_get(arr, 0), "one"));
    var_clear(v);
    eassert(!vars_get(shell.vars, Str_Lit("a")));
    eassert(!vars_slot(shell.vars, Str_Lit("never_added")));

    VARS_TEST_TEARDOWN;
}

void vars_replaced_values_are_freed_test()
{
    VARS_TEST_SETUP;

    constexpr size_t len = 1 << 20;
    char* big = malloc(len);
    memset(big, 'x', len - 1);
    big[len - 1] = 0;
    Str value = {.value = big, .length = len};
    Array* arr = vars_array(&shell, Str_Lit("a"), true);
    for (int i = 0; i < 100; ++i) { // 300 MB in total, the arena is 64 MB
        eassert(vars_set_str(&shell, Str_Lit("s"), value));
        array_set(arr, 0, value);
        assoc_set(vars_assoc(&shell, Str_Lit("m"), true), Str_Lit("k"), value);
    }
    free(big);
    eassert(vars_get(shell.vars, Str_Lit("s"))->val.s.length == len);

    VARS_TEST_TEARDOWN;
}

void vars_append_str_test()
{
    VARS_TEST_SETUP;

    for (int i = 0; i < 1000; ++i) {
        eassert(vars_append_str(&shell, Str_Lit("s"), Str_Lit("ab"), true));
    }
    Var* v = vars_get(shell.vars, Str_Lit("s"));
    eassert(v && v->val.s.length == 2001 && strlen(v->val.s.value) == 2000 && !strncmp(v->val.s.value, "abab", 4));
    eassert(vars_append_str(&shell, Str_Lit("s"), Str_Lit(""), true));
    eassert(v->val.s.length == 2001);

    array_set(vars_array(&shell, Str_Lit("a"), true), 0, Str_Lit("x"));
    eassert(vars_append_str(&shell, Str_Lit("a"), Str_Lit("y"), true)); // to element 0
    eassert(str_is(array_get(vars_array_get(shell.vars, Str_Lit("a")), 0), "xy"));

    setenv("NCSH_TEST_ENV", "one", 1);
    eassert(vars_append_str(&shell, Str_Lit("NCSH_TEST_ENV"), Str_Lit("two"), true)); // from the environment
    eassert(!strcmp(getenv("NCSH_TEST_ENV"), "onetwo"));
    eassert(vars_unset(&shell, Str_Lit("NCSH_TEST_ENV")));

    VARS_TEST_TEARDOWN;
}

void vars_set_num_test()
{
    VARS_TEST_SETUP;

    eassert(vars_set_num(&shell, Str_Lit("n"), 42));
    eassert(estrcmp(vars_str(shell.vars, Str_Lit("n")), Str_Lit("42")));
    eassert(vars_set_num(&shell, Str_Lit("n"), LLONG_MIN));
    eassert(estrcmp(vars_str(shell.vars, Str_Lit("n")), Str_Lit("-9223372036854775808")));
    vars_get(shell.vars, Str_Lit("n"))->readonly = true;
    eassert(!vars_set_num(&shell, Str_Lit("n"), 1));
    eassert(estrcmp(vars_str(shell.vars, Str_Lit("n")), Str_Lit("-9223372036854775808")));

    VARS_TEST_TEARDOWN;
}

void vars_tests()
{
    etest_start();

    etest_run(vars_set_get_unset_test);
    etest_run(vars_table_grows_test);
    etest_run(vars_unset_names_are_reused_test);
    etest_run(vars_unset_names_in_full_table_test);
    etest_run(var_take_put_test);
    etest_run(vars_append_str_test);
    etest_run(vars_replaced_values_are_freed_test);
    etest_run(vars_readonly_unset_fails_test);
    etest_run(array_sparse_sorted_test);
    etest_run(array_grows_test);
    etest_run(array_from_scalar_test);
    etest_run(assoc_insertion_order_test);
    etest_run(assoc_many_keys_test);
    etest_run(vars_str_test);
    etest_run(vars_set_num_test);
    etest_run(vars_long_name_exported_test);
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
