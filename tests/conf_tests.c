
#define _GNU_SOURCE // fmemopen
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "etest.h"
#include "../src/alias.h"
#include "../src/conf.h"
#include "lib/arena_test_helper.h"
#include "lib/shell_test_helper.h"

static char** envp_ptr;

void conf_init_test()
{
    ARENA_TEST_SETUP;

    Shell shell = {0};
    shell_init(&shell, &arena, envp_ptr);
    conf_init(&shell);

    eassert(shell.config.file.value);
    eassert(shell.config.location.value);

    alias_reset(); // conf_init loads aliases from the rc file into this test's arena
    ARENA_TEST_TEARDOWN;
}

void conf_process(FILE* restrict file, Shell* shell);

static void conf_process_str(const char* rc, Shell* shell)
{
    FILE* file = fmemopen((void*)rc, strlen(rc), "r");
    conf_process(file, shell);
    fclose(file);
}

void conf_process_alias_test()
{
    ARENA_TEST_SETUP;
    Shell shell = {0};
    shell_init(&shell, &arena, envp_ptr);

    conf_process_str("ALIAS ll=ls -l\nALIAS g=git", &shell); // last line without a newline

    Str result = alias_check(Str_Lit("ll"));
    eassert(result.value && !strcmp(result.value, "ls -l"));
    result = alias_check(Str_Lit("g"));
    eassert(result.value && !strcmp(result.value, "git")); // used to lose its last character

    alias_reset();
    ARENA_TEST_TEARDOWN;
}

void conf_process_crlf_test()
{
    ARENA_TEST_SETUP;
    Shell shell = {0};
    shell_init(&shell, &arena, envp_ptr);

    conf_process_str("ALIAS ll=ls -l\r\nALIAS g=git\r\n", &shell);

    Str result = alias_check(Str_Lit("ll"));
    eassert(result.value && !strcmp(result.value, "ls -l"));

    alias_reset();
    ARENA_TEST_TEARDOWN;
}

// found by fuzz_conf: these crashed or stored invalid aliases
void conf_process_invalid_lines_test()
{
    ARENA_TEST_SETUP;
    Shell shell = {0};
    shell_init(&shell, &arena, envp_ptr);

    conf_process_str("ALIAS \nALIAS ll\nALIAS =x\nPATH+=\nALIAS\n\n", &shell);

    eassert(!alias_check(Str_Lit("ll")).value);

    alias_reset();
    ARENA_TEST_TEARDOWN;
}

void conf_process_path_test()
{
    ARENA_TEST_SETUP;
    Shell shell = {0};
    shell_init(&shell, &arena, envp_ptr);
    char* original = strdup(getenv("PATH"));

    conf_process_str("PATH+=/opt/ncsh_test_bin", &shell); // without a newline: used to fail an assert

    char* path = getenv("PATH");
    size_t len = strlen(path);
    size_t suffix_len = strlen(":/opt/ncsh_test_bin");
    eassert(len > suffix_len && !strcmp(path + len - suffix_len, ":/opt/ncsh_test_bin"));

    setenv("PATH", original, 1);
    free(original);
    ARENA_TEST_TEARDOWN;
}

void conf_tests()
{
    etest_start();

    etest_run(conf_init_test);
    etest_run(conf_process_alias_test);
    etest_run(conf_process_crlf_test);
    etest_run(conf_process_invalid_lines_test);
    etest_run(conf_process_path_test);

    etest_finish();
}

#ifndef TEST_ALL
int main([[maybe_unused]] int argc,
         [[maybe_unused]] char** argv,
         char** envp)
{
    envp_ptr = envp;

    conf_tests();

    return EXIT_SUCCESS;
}
#endif /* ifndef TEST_ALL */
