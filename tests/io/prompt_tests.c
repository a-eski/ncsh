/* prompt_tests.c: tests for the prompt (src/io/prompt.c) */

#ifndef _DEFAULT_SOURCE
#    define _DEFAULT_SOURCE // mkdtemp
#endif /* ifndef _DEFAULT_SOURCE */

#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include "../../src/defines.h"
#include "../../src/io/prompt.h"
#include "../etest.h"
#include "../lib/arena_test_helper.h"

#define USER_SHOWN "\033[38;5;147muser"
#define DIR_COLOR "\033[92m"
#define END "\033[0m" NCSH_PROMPT_ENDING_STRING

// The prompt for a type of directory, in the current directory.
static bool prompt_is(const char* type, const char* user, const char* expected)
{
    SCRATCH_ARENA_TEST_SETUP;
    Input input = {.user = &Str_Lit("user")};
    bool set = prompt_dir_type_set(Str_Get((char*)type)) == EXIT_SUCCESS &&
               prompt_show_user_set(Str_Get((char*)user)) == EXIT_SUCCESS;
    Str prompt = prompt_get(&input, &s);
    bool same = set && prompt.length == strlen(expected) + 1 && !strcmp(prompt.value, expected);
    if (!same) {
        printf("%s, user %s: got %s, expected %s\n", type, user, prompt.value, expected);
    }
    SCRATCH_ARENA_TEST_TEARDOWN;
    return same;
}

void prompt_root_test()
{
    eassert(!chdir("/"));
    eassert(prompt_is("normal", "false", DIR_COLOR "/" END));
    eassert(prompt_is("short", "false", DIR_COLOR "/" END));
    eassert(prompt_is("fish", "false", DIR_COLOR "/" END));
}

void prompt_one_directory_test()
{
    eassert(!chdir("/usr"));
    eassert(prompt_is("normal", "true", USER_SHOWN " " DIR_COLOR "/usr" END));
    eassert(prompt_is("short", "true", USER_SHOWN " " DIR_COLOR "/usr" END));
    eassert(prompt_is("fish", "true", USER_SHOWN " " DIR_COLOR "/usr" END));
}

void prompt_two_directories_test()
{
    eassert(!chdir("/usr/share"));
    eassert(prompt_is("normal", "false", DIR_COLOR "/usr/share" END));
    eassert(prompt_is("short", "false", DIR_COLOR "/share" END));
    eassert(prompt_is("fish", "false", DIR_COLOR "/u/share" END));
}

void prompt_nested_directory_test()
{
    char dir[] = "/tmp/ncsh_prompt_tests_XXXXXX";
    eassert(mkdtemp(dir) && !chdir(dir) && !mkdir("one", 0700) && !chdir("one"));
    char normal[128], name[128], fish[128];
    snprintf(normal, sizeof(normal), DIR_COLOR "%s/one" END, dir);
    snprintf(name, sizeof(name), USER_SHOWN " " DIR_COLOR "/%s/one" END, strrchr(dir, '/') + 1);
    snprintf(fish, sizeof(fish), DIR_COLOR "/t/n/one" END);
    eassert(prompt_is("normal", "false", normal));
    eassert(prompt_is("short", "true", name));
    eassert(prompt_is("fish", "false", fish));
    eassert(!chdir(dir) && !rmdir("one"));
    eassert(!chdir("/") && !rmdir(dir));
}

void prompt_no_directory_test()
{
    eassert(prompt_is("none", "true", USER_SHOWN END));
    eassert(prompt_is("none", "false", NCSH_PROMPT_ENDING_STRING));
}

void prompt_deleted_directory_test()
{
    char dir[] = "/tmp/ncsh_prompt_tests_XXXXXX";
    eassert(mkdtemp(dir) && !chdir(dir) && !rmdir(dir));
    SCRATCH_ARENA_TEST_SETUP;
    Input input = {.user = &Str_Lit("user")};
    for (size_t i = 0; i < 3; ++i) {
        eassert(!prompt_dir_type_set(((Str[]){Str_Lit("normal"), Str_Lit("short"), Str_Lit("fish")})[i]));
        eassert(!prompt_get(&input, &s).value); // there's no directory to show
    }
    eassert(prompt_is("none", "true", USER_SHOWN END));
    SCRATCH_ARENA_TEST_TEARDOWN;
    eassert(!chdir("/"));
}

void prompt_settings_test()
{
    eassert(prompt_dir_type_set(Str_Lit("long")) == EXIT_FAILURE_CONTINUE);
    eassert(prompt_show_user_set(Str_Lit("yes")) == EXIT_FAILURE_CONTINUE);
    eassert(!chdir("/usr/share"));
    prompt_init(); // the defaults: the user and the short directory
    SCRATCH_ARENA_TEST_SETUP;
    Input input = {.user = &Str_Lit("user")};
    eassert(!strcmp(prompt_get(&input, &s).value, USER_SHOWN " " DIR_COLOR "/share" END));
    SCRATCH_ARENA_TEST_TEARDOWN;
}

int main()
{
    etest_start();

    etest_run(prompt_two_directories_test);
    etest_run(prompt_nested_directory_test);
    etest_run(prompt_no_directory_test);
    etest_run(prompt_deleted_directory_test);
    etest_run(prompt_settings_test);
    etest_run(prompt_one_directory_test);
    etest_run(prompt_root_test);

    etest_finish();
    return EXIT_SUCCESS;
}
