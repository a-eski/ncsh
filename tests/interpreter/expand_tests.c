#define _POSIX_C_SOURCE 200809L

#include <stdlib.h>
#include <string.h>

#include "../lib/arena_test_helper.h"
#include "../lib/shell_test_helper.h"
#include "../lib/test_defines.h"
#include "vm_test_helper.h"
#include "../etest.h"
#include "../../src/env.h"
#include "../../src/interpreter/expand.h"
#include "../../src/interpreter/parse.h"
#include "../../src/interpreter/lex.h"

static char** envp_ptr;

void expand_home_test()
{
    ARENA_TEST_SETUP;
    SCRATCH_ARENA_TEST_SETUP;

    Shell shell = {0};
    shell_init(&shell, &a, envp_ptr);
    auto home = Str_Get(getenv(NCSH_HOME_VAL));

    auto line = Str_Lit("ls ~");

    Lexemes lexemes = {0};
    lex(line, &lexemes, &s);
    auto rv = parse(&lexemes, &s);
    Vm_Data vm;
    vm_setup(&vm, rv, &s);
    vm.sh = &shell;
    vm.cmds = vm.next_cmds;

    eassert(expand(&vm, &s));

    auto cmds = vm.cmds; // the expanded copy, the parsed commands don't change
    eassert(!memcmp(cmds->strs[1].value, home.value, home.length - 1));
    eassert(cmds->strs[1].length == home.length);
    eassert(cmds->ops[1] == OP_CONST);

    SCRATCH_ARENA_TEST_TEARDOWN;
    ARENA_TEST_TEARDOWN;
}

// ~ is HOME, not XDG_CONFIG_HOME (which ncsh uses for its config location)
void expand_home_with_xdg_config_home_test()
{
    ARENA_TEST_SETUP;
    SCRATCH_ARENA_TEST_SETUP;

    char home_var[] = "HOME=/home/expand_test";
    char xdg_var[] = "XDG_CONFIG_HOME=/home/expand_test/.config";
    char* envp[] = {home_var, xdg_var, NULL};
    Shell shell = {0};
    shell_init(&shell, &a, envp);
    // ~ is HOME from the environment, like other shells
    char* original_home = getenv("HOME") ? strdup(getenv("HOME")) : NULL;
    char* original_xdg = getenv("XDG_CONFIG_HOME") ? strdup(getenv("XDG_CONFIG_HOME")) : NULL;
    setenv("HOME", "/home/expand_test", 1);
    setenv("XDG_CONFIG_HOME", "/home/expand_test/.config", 1);

    auto line = Str_Lit("ls ~/snap");

    Lexemes lexemes = {0};
    lex(line, &lexemes, &s);
    auto rv = parse(&lexemes, &s);
    Vm_Data vm;
    vm_setup(&vm, rv, &s);
    vm.sh = &shell;
    vm.cmds = vm.next_cmds;

    eassert(expand(&vm, &s));

    auto cmds = vm.cmds; // the expanded copy, the parsed commands don't change
    bool expanded = !strcmp(cmds->strs[1].value, "/home/expand_test/snap") && cmds->ops[1] == OP_CONST;

    if (original_home) {
        setenv("HOME", original_home, 1);
    }
    if (original_xdg) {
        setenv("XDG_CONFIG_HOME", original_xdg, 1);
    }
    else {
        unsetenv("XDG_CONFIG_HOME");
    }
    free(original_home);
    free(original_xdg);
    eassert(expanded);

    SCRATCH_ARENA_TEST_TEARDOWN;
    ARENA_TEST_TEARDOWN;
}

void expand_home_suffix_test()
{
    ARENA_TEST_SETUP;
    SCRATCH_ARENA_TEST_SETUP;

    Shell shell = {0};
    shell_init(&shell, &a, envp_ptr);
    auto home = Str_Get(getenv(NCSH_HOME_VAL));

    auto line = Str_Lit("ls ~/snap");

    Lexemes lexemes = {0};
    lex(line, &lexemes, &s);
    auto rv = parse(&lexemes, &s);
    Vm_Data vm;
    vm_setup(&vm, rv, &s);
    vm.sh = &shell;
    vm.cmds = vm.next_cmds;

    eassert(expand(&vm, &s));

    auto res = estrcat(&home, &Str_Lit("/snap"), &s);

    auto cmds = vm.cmds;
    eassert(!memcmp(cmds->strs[1].value, res->value, res->length - 1));
    eassert(cmds->strs[1].length == res->length);
    eassert(cmds->ops[1] == OP_CONST);

    SCRATCH_ARENA_TEST_TEARDOWN;
    ARENA_TEST_TEARDOWN;
}

void expand_glob_star_test()
{
    ARENA_TEST_SETUP;
    SCRATCH_ARENA_TEST_SETUP;

    Shell shell = {0};
    shell_init(&shell, &a, envp_ptr);

    auto line = Str_Lit("ls *.md");

    Lexemes lexemes = {0};
    lex(line, &lexemes, &s);
    auto rv = parse(&lexemes, &s);
    Vm_Data vm;
    vm_setup(&vm, rv, &s);
    vm.sh = &shell;
    vm.cmds = vm.next_cmds;

    eassert(expand(&vm, &s));

    auto cmds = vm.cmds; // the expanded copy, the parsed commands don't change
    const char* expected[] = {"BASH_PARITY.md", "COMPILE.md", "NOTES.md", "README.md"};
    for (size_t i = 0; i < sizeof(expected) / sizeof(expected[0]); ++i) {
        eassert(!strcmp(cmds->strs[i + 1].value, expected[i]));
        eassert(cmds->strs[i + 1].length == strlen(expected[i]) + 1);
        eassert(cmds->ops[i + 1] == OP_CONST);
    }

    eassert(!cmds->strs[5].value);
    eassert(!cmds->next);

    SCRATCH_ARENA_TEST_TEARDOWN;
    ARENA_TEST_TEARDOWN;
}

void expand_glob_question_test()
{
    ARENA_TEST_SETUP;
    SCRATCH_ARENA_TEST_SETUP;

    Shell shell = {0};
    shell_init(&shell, &a, envp_ptr);

    auto line = Str_Lit("ls src/z/?.c");

    Lexemes lexemes = {0};
    lex(line, &lexemes, &s);
    auto rv = parse(&lexemes, &s);
    Vm_Data vm;
    vm_setup(&vm, rv, &s);
    vm.sh = &shell;
    vm.cmds = vm.next_cmds;

    eassert(expand(&vm, &s));

    auto cmds = vm.cmds; // the expanded copy, the parsed commands don't change
    auto z = Str_Lit("src/z/z.c");
    eassert(!memcmp(cmds->strs[1].value, z.value, z.length - 1));
    eassert(cmds->strs[1].length == z.length);
    eassert(cmds->ops[1] == OP_CONST);

    eassert(!cmds->strs[2].value);
    eassert(!cmds->next);

    SCRATCH_ARENA_TEST_TEARDOWN;
    ARENA_TEST_TEARDOWN;
}

void expand_glob_multiple_test()
{
    ARENA_TEST_SETUP;
    SCRATCH_ARENA_TEST_SETUP;

    Shell shell = {0};
    shell_init(&shell, &a, envp_ptr);

    auto line = Str_Lit("ls src/*.c src/*.h");

    Lexemes lexemes = {0};
    lex(line, &lexemes, &s);
    auto rv = parse(&lexemes, &s);
    Vm_Data vm;
    vm_setup(&vm, rv, &s);
    vm.sh = &shell;
    vm.cmds = vm.next_cmds;

    eassert(expand(&vm, &s));

    auto cmds = vm.cmds; // the expanded copy, the parsed commands don't change
    eassert(cmds->count >= 18);

    eassert(!memcmp(cmds->strs[0].value, LS.value, LS.length - 1));
    eassert(cmds->strs[0].length == LS.length);
    eassert(cmds->ops[0] == OP_CONST);

    SCRATCH_ARENA_TEST_TEARDOWN;
    ARENA_TEST_TEARDOWN;
}

void expand_var_test()
{
    ARENA_TEST_SETUP;
    SCRATCH_ARENA_TEST_SETUP;

    Shell shell = {0};
    shell_init(&shell, &a, envp_ptr);
    auto one = Str_Lit("1");
    *vars_add_or_get(shell.vars, Str_Lit("VAL"), &a) = Var_s(one);

    auto line = Str_Lit("echo $VAL");

    Lexemes lexemes = {0};
    lex(line, &lexemes, &s);
    auto rv = parse(&lexemes, &s);
    Vm_Data vm;
    vm_setup(&vm, rv, &s);
    vm.sh = &shell;
    vm.cmds = vm.next_cmds;

    eassert(expand(&vm, &s));

    auto cmds = vm.cmds; // the expanded copy, the parsed commands don't change
    eassert(!memcmp(cmds->strs[1].value, one.value, one.length - 1));
    eassert(cmds->strs[1].length == one.length);
    eassert(cmds->ops[1] == OP_NUM);

    eassert(!cmds->strs[2].value);
    eassert(!cmds->next);

    SCRATCH_ARENA_TEST_TEARDOWN;
    ARENA_TEST_TEARDOWN;
}

void expand_var_path_test()
{
    ARENA_TEST_SETUP;
    SCRATCH_ARENA_TEST_SETUP;

    Shell shell = {0};
    shell_init(&shell, &a, envp_ptr);

    auto line = Str_Lit("echo $PATH");

    Lexemes lexemes = {0};
    lex(line, &lexemes, &s);
    auto rv = parse(&lexemes, &s);
    Vm_Data vm;
    vm_setup(&vm, rv, &s);
    vm.sh = &shell;
    vm.cmds = vm.next_cmds;

    eassert(expand(&vm, &s));

    auto cmds = vm.cmds; // the expanded copy, the parsed commands don't change
    auto path = *env_add_or_get(shell.env, Str_Lit("PATH"));
    eassert(!memcmp(cmds->strs[1].value, path.value, path.length - 1));
    eassert(cmds->strs[1].length == path.length);
    eassert(cmds->ops[1] == OP_CONST);

    eassert(!cmds->strs[2].value);
    eassert(!cmds->next);

    SCRATCH_ARENA_TEST_TEARDOWN;
    ARENA_TEST_TEARDOWN;
}

void expand_var_home_test()
{
    ARENA_TEST_SETUP;
    SCRATCH_ARENA_TEST_SETUP;

    Shell shell = {0};
    shell_init(&shell, &a, envp_ptr);

    auto line = Str_Lit("echo $HOME");

    Lexemes lexemes = {0};
    lex(line, &lexemes, &s);
    auto rv = parse(&lexemes, &s);
    Vm_Data vm;
    vm_setup(&vm, rv, &s);
    vm.sh = &shell;
    vm.cmds = vm.next_cmds;

    eassert(expand(&vm, &s));

    auto cmds = vm.cmds; // the expanded copy, the parsed commands don't change
    auto home = *env_home_get(shell.env);
    eassert(!memcmp(cmds->strs[1].value, home.value, home.length - 1));
    eassert(cmds->strs[1].length == home.length);
    eassert(cmds->ops[1] == OP_CONST);

    eassert(!cmds->strs[2].value);
    eassert(!cmds->next);

    SCRATCH_ARENA_TEST_TEARDOWN;
    ARENA_TEST_TEARDOWN;
}

/*void expand_var_whitespace_test()
{
    ARENA_TEST_SETUP;

    Shell shell = {0};
    shell_init(&shell, &a, envp_ptr);
    Str v = Str_Lit("VAL");
    *env_add_or_get(shell.env, v) = Str_Lit("hello      there , 1");

    Commands* cmds = cmds_alloc(&a);

    expansion_variable(&(Parser_Data){.cur_cmds = cmds, .sh = &shell, .s = &a}, &Str_Lit("$VAL"));

    eassert(!memcmp(cmds->strs[0].value, v.value, v.length - 1));
    cmds->strs[0].length = v.length;
    cmds->ops[0] = OP_CONST;
    eassert(cmds->pos == 1);

    ARENA_TEST_TEARDOWN;
}*/

void expansion_tests()
{
    etest_start();

    etest_run(expand_home_test);
    etest_run(expand_home_suffix_test);
    etest_run(expand_home_with_xdg_config_home_test);
    etest_run(expand_glob_star_test);
    etest_run(expand_glob_question_test);
    etest_run(expand_glob_multiple_test);
    etest_run(expand_var_test);
    // etest_run(expand_var_path_test);
    // etest_run(expand_var_home_test);
    // etest_run(expand_var_whitespace_test);

    etest_finish();
}

#ifndef TEST_ALL
int main([[maybe_unused]] int argc,
         [[maybe_unused]] char** argv,
         char** envp)
{
    envp_ptr = envp;

    expansion_tests();

    return EXIT_SUCCESS;
}
#endif /* ifndef TEST_ALL */
