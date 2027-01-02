#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "etest.h"
#include "../src/env.h"
#include "lib/arena_test_helper.h"

static char** envp_ptr;

void env_add_or_get_home_test()
{
    ARENA_TEST_SETUP;

    char* env_home = getenv("HOME");
    size_t env_home_len = strlen(env_home) + 1;
    Shell s = {0};
    env_new(&s, envp_ptr, &arena);
    Str* home = env_home_get(s.env);

    eassert(home);
    eassert(home->value);
    eassert(home->length == env_home_len);
    eassert(!memcmp(home->value, env_home, home->length - 1));

    env_free(&s);
    ARENA_TEST_TEARDOWN;
}

void env_add_or_get_path_test()
{
    ARENA_TEST_SETUP;

    char* env_path = getenv("PATH");
    size_t env_path_len = strlen(env_path) + 1;

    Shell s = {0};
    env_new(&s, envp_ptr, &arena);
    Str* path = env_add_or_get(s.env, Str_Lit(NCSH_PATH_VAL));

    eassert(path);
    eassert(path->value);
    eassert(path->length == env_path_len);
    eassert(!memcmp(path->value, env_path, path->length - 1));

    env_free(&s);
    ARENA_TEST_TEARDOWN;
}

void env_add_or_get_user_test()
{
    ARENA_TEST_SETUP;

    char* env_usr = getenv("USER");
    size_t env_usr_len = strlen(env_usr) + 1;

    Shell s = {0};
    env_new(&s, envp_ptr, &arena);
    Str* usr = env_add_or_get(s.env, Str_Lit(NCSH_USER_VAL));

    eassert(usr);
    eassert(usr->value);
    eassert(usr->length == env_usr_len);
    eassert(!memcmp(usr->value, env_usr, usr->length - 1));

    env_free(&s);
    ARENA_TEST_TEARDOWN;
}

// HOME is used for ~ expansion, XDG_CONFIG_HOME (used for the config location) doesn't change it
void env_home_get_with_xdg_config_home_test()
{
    ARENA_TEST_SETUP;

    char home_var[] = "HOME=/home/env_test";
    char xdg_var[] = "XDG_CONFIG_HOME=/home/env_test/.config";
    char* envp[] = {home_var, xdg_var, NULL};
    Shell s = {0};
    env_new(&s, envp, &arena);

    Str* home = env_home_get(s.env);
    eassert(home && home->value);
    eassert(!strcmp(home->value, "/home/env_test"));

    env_free(&s);
    ARENA_TEST_TEARDOWN;
}

// the table used to have 128 slots, and adding to it when it was full never returned
void env_new_many_variables_test()
{
    ARENA_TEST_SETUP;

    enum { count = 1000 };
    static char vars[count][32];
    static char* envp[count + 1];
    for (int i = 0; i < count; ++i) {
        snprintf(vars[i], sizeof(vars[i]), "VAR_%d=value_%d", i, i);
        envp[i] = vars[i];
    }

    alarm(10); // fail instead of hanging
    Shell s = {0};
    env_new(&s, envp, &arena);
    for (int i = 0; i < count; ++i) {
        char key[32];
        char expected[32];
        snprintf(key, sizeof(key), "VAR_%d", i);
        snprintf(expected, sizeof(expected), "value_%d", i);
        Str* val = env_get(s.env, Str_Get(key));
        eassert(val && val->value);
        eassert(!strcmp(val->value, expected));
    }
    // names the shell adds at startup when they aren't in the environment
    eassert(env_add_or_get(s.env, Str_Lit(NCSH_USER_VAL)));
    eassert(env_home_get(s.env));
    alarm(0);

    env_free(&s);
    ARENA_TEST_TEARDOWN;
}

void env_get_missing_does_not_add_test()
{
    ARENA_TEST_SETUP;

    char home_var[] = "HOME=/home/env_test";
    char* envp[] = {home_var, NULL};
    Shell s = {0};
    env_new(&s, envp, &arena);

    alarm(10);
    for (int i = 0; i < 1000; ++i) {
        char key[32];
        snprintf(key, sizeof(key), "MISSING_%d", i);
        eassert(!env_get(s.env, Str_Get(key)));
    }
    alarm(0);
    eassert(!strcmp(env_get(s.env, Str_Lit(NCSH_HOME_VAL))->value, "/home/env_test"));

    env_free(&s);
    ARENA_TEST_TEARDOWN;
}

void env_new_empty_environment_test()
{
    ARENA_TEST_SETUP;

    char* envp[] = {NULL};
    Shell s = {0};
    env_new(&s, envp, &arena);
    eassert(!env_get(s.env, Str_Lit(NCSH_HOME_VAL)));
    eassert(env_home_get(s.env));

    env_free(&s);
    ARENA_TEST_TEARDOWN;
}

void env_tests()
{
    etest_start();

    etest_run(env_add_or_get_home_test);
    etest_run(env_add_or_get_path_test);
    etest_run(env_add_or_get_user_test);
    etest_run(env_home_get_with_xdg_config_home_test);
    etest_run(env_new_many_variables_test);
    etest_run(env_get_missing_does_not_add_test);
    etest_run(env_new_empty_environment_test);

    etest_finish();
}

#ifndef TEST_ALL
int main([[maybe_unused]] int argc,
         [[maybe_unused]] char** argv,
         char** envp)
{
    envp_ptr = envp;

    env_tests();

    return EXIT_SUCCESS;
}
#endif /* ifndef TEST_ALL */
