#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "../src/alias.h"
#include "etest.h"
#include "lib/arena_test_helper.h"

static Arena* ar;

void alias_check_no_alias_test()
{
    Str result = alias_check(Str_Lit("echo hello"));

    eassert(!result.length);
    eassert(!result.value);
}

void alias_add_then_check_alias_found_test()
{
    Str alias = Str_Lit("n=nvim");
    alias_add(alias);

    Str result = alias_check(Str_Lit("n"));

    char expected_result[] = "nvim";
    eassert(result.length == sizeof(expected_result));
    eassert(!memcmp(result.value, expected_result, sizeof(expected_result)));
}

// found by fuzz_conf: 'ALIAS ll' in ncshrc stored a NULL alias, alias_check crashed on the next command
void alias_add_without_equals_ignored_test()
{
    alias_add(Str_Lit("ll"));
    alias_add(Str_Lit("=ls"));

    Str result = alias_check(Str_Lit("ll"));
    eassert(!result.value);
    result = alias_check(Str_Lit("n")); // aliases added before still work
    eassert(result.value && !strcmp(result.value, "nvim"));
}

void alias_add_new_then_check_alias_found_test()
{
    Str alias = Str_Lit("n");
    alias_set(alias, Str_Lit("nvim"));

    Str result = alias_check(alias);

    char expected_result[] = "nvim";
    eassert(result.length == sizeof(expected_result));
    eassert(!memcmp(result.value, expected_result, sizeof(expected_result)));
}

void alias_add_then_check_alias_found_multiple_chars_test()
{
    Str alias = Str_Lit("fd=fdfind");
    alias_add(alias);

    Str result = alias_check(Str_Lit("fd"));

    char expected_result[] = "fdfind";
    eassert(result.length == sizeof(expected_result));
    eassert(!memcmp(result.value, expected_result, sizeof(expected_result)));
}

void alias_add_new_then_check_alias_found_multiple_chars_test()
{
    Str alias = Str_Lit("fd");
    alias_set(alias, Str_Lit("fdfind"));

    Str result = alias_check(alias);

    char expected_result[] = "fdfind";
    eassert(result.length == sizeof(expected_result));
    eassert(!memcmp(result.value, expected_result, sizeof(expected_result)));
}

void alias_add_then_remove_test()
{
    Str alias = Str_Lit("n=nvim");
    alias_add(alias);

    Str buffer = Str_Lit("nvim");
    alias_remove(buffer);

    Str result = alias_check(buffer);
    eassert(result.length == 0);
    eassert(result.value == NULL);
}

void alias_add_then_delete_test()
{
    Str alias = Str_Lit("n=nvim");
    alias_add(alias);

    alias_delete();

    Str result = alias_check(Str_Lit("n"));
    eassert(result.length == 0);
    eassert(result.value == NULL);
}

// what fn prints
static char* captured(void (*fn)(void* arg), void* arg)
{
    static char buf[1024];
    int fds[2];
    if (pipe(fds)) {
        return NULL;
    }
    fflush(stdout);
    int out = dup(STDOUT_FILENO);
    dup2(fds[1], STDOUT_FILENO);
    close(fds[1]);
    fn(arg);
    dup2(out, STDOUT_FILENO);
    close(out);
    ssize_t n = read(fds[0], buf, sizeof(buf) - 1);
    close(fds[0]);
    buf[n > 0 ? n : 0] = 0;
    return buf;
}

static void print_one(void* name)
{
    (void)alias_print_one(*(Str*)name);
}

static void print_all([[maybe_unused]] void* arg)
{
    alias_print();
}

void alias_set_replaces_test()
{
    alias_delete();
    alias_set(Str_Lit("ll"), Str_Lit("ls -l"));
    alias_set(Str_Lit("ll"), Str_Lit("ls -la"));
    Str result = alias_check(Str_Lit("ll"));
    eassert(result.value && !strcmp(result.value, "ls -la"));
}

void alias_remove_by_name_test()
{
    alias_delete();
    alias_set(Str_Lit("g"), Str_Lit("git"));
    eassert(!alias_remove(Str_Lit("git"))); // the value isn't a name
    eassert(alias_check(Str_Lit("g")).value);
    eassert(alias_remove(Str_Lit("g")));
    eassert(!alias_check(Str_Lit("g")).value);
    eassert(!alias_remove(Str_Lit("g")));
}

void alias_many_test()
{
    alias_delete();
    char name[16];
    char value[16];
    for (int i = 0; i < 1000; ++i) {
        snprintf(name, sizeof(name), "a%d", i);
        snprintf(value, sizeof(value), "echo %d", i);
        alias_set(Str_Get(name), Str_Get(value));
    }
    eassert(!strcmp(alias_name(0), "a0") && !strcmp(alias_name(999), "a999") && !alias_name(1000));
    eassert(alias_remove(Str_Lit("a0")) && !strcmp(alias_name(0), "a1")); // the order stays
    alias_set(Str_Lit("a5"), alias_check(Str_Lit("a5"))); // to its own value
    eassert(!strcmp(alias_check(Str_Lit("a5")).value, "echo 5") && !alias_name(999));
    eassert(!strcmp(alias_check(Str_Lit("a999")).value, "echo 999"));
    alias_delete();
    eassert(!alias_name(0) && !alias_check(Str_Lit("a5")).value);
}

void alias_print_one_quotes_test()
{
    alias_delete();
    alias_set(Str_Lit("q"), Str_Lit("echo it's"));
    Str name = Str_Lit("q");
    eassert(!strcmp(captured(print_one, &name), "alias q='echo it'\\''s'\n"));
    Str missing = Str_Lit("nosuch");
    eassert(!alias_print_one(missing));
}

void alias_print_all_test()
{
    alias_delete();
    alias_set(Str_Lit("a"), Str_Lit("echo a"));
    alias_set(Str_Lit("b"), Str_Lit("echo b"));
    eassert(!strcmp(captured(print_all, NULL), "alias a='echo a'\nalias b='echo b'\n"));
}

void alias_tests()
{
    ARENA_TEST_SETUP;
    ar = &arena;

    etest_start();

    etest_run(alias_check_no_alias_test);
    etest_run(alias_add_then_check_alias_found_test);
    etest_run(alias_add_without_equals_ignored_test);
    etest_run(alias_add_new_then_check_alias_found_test);
    etest_run(alias_add_then_check_alias_found_multiple_chars_test);
    etest_run(alias_add_new_then_check_alias_found_multiple_chars_test);
    etest_run(alias_add_then_remove_test);
    etest_run(alias_add_then_delete_test);
    etest_run(alias_set_replaces_test);
    etest_run(alias_remove_by_name_test);
    etest_run(alias_many_test);
    etest_run(alias_print_one_quotes_test);
    etest_run(alias_print_all_test);

    etest_finish();

    ARENA_TEST_TEARDOWN;
}

#ifndef TEST_ALL
int main()
{
    alias_tests();

    return EXIT_SUCCESS;
}
#endif /* ifndef TEST_ALL */
