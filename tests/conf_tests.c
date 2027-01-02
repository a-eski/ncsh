#define _DEFAULT_SOURCE // mkdtemp

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <linux/limits.h>
#include <sys/stat.h>
#include <unistd.h>

#include "etest.h"
#include "../src/alias.h"
#include "../src/conf.h"
#include "lib/arena_test_helper.h"
#include "lib/shell_test_helper.h"

// conf_init with a temporary HOME (and no XDG_CONFIG_HOME): creates $HOME/.config/ncsh/ncshrc, never the real one
void conf_init_creates_rc_file_test()
{
    ARENA_TEST_SETUP;

    char tmp[] = "/tmp/ncsh_conf_tests_XXXXXX";
    eassert(mkdtemp(tmp));
    char home_var[PATH_MAX + 32];
    snprintf(home_var, sizeof(home_var), "HOME=%s", tmp);
    char* envp[] = {home_var, NULL};
    Shell shell = {0};
    shell_init(&shell, &arena, envp);

    enum eresult result = conf_init(&shell);

    char dot_config[PATH_MAX];
    char location[PATH_MAX];
    char rc_file[PATH_MAX];
    snprintf(dot_config, sizeof(dot_config), "%s/.config", tmp);
    snprintf(location, sizeof(location), "%s/.config/ncsh", tmp);
    snprintf(rc_file, sizeof(rc_file), "%s/.config/ncsh/" RC_FILE, tmp);
    bool location_matches = shell.config.location.value && !strcmp(shell.config.location.value, location);
    bool file_matches = shell.config.file.value && !strcmp(shell.config.file.value, rc_file);
    bool created = !access(rc_file, F_OK);

    unlink(rc_file);
    rmdir(location);
    rmdir(dot_config);
    rmdir(tmp);
    eassert(result == E_SUCCESS);
    eassert(location_matches);
    eassert(file_matches);
    eassert(created);

    alias_delete();
    vars_free(&shell);
    env_free(&shell);
    ARENA_TEST_TEARDOWN;
}

// conf_init with a temporary XDG_CONFIG_HOME: loads an existing $XDG_CONFIG_HOME/ncsh/ncshrc
void conf_init_finds_rc_file_test()
{
    ARENA_TEST_SETUP;

    char tmp[] = "/tmp/ncsh_conf_tests_XXXXXX";
    eassert(mkdtemp(tmp));
    char location[PATH_MAX];
    char rc_file[PATH_MAX];
    snprintf(location, sizeof(location), "%s/ncsh", tmp);
    snprintf(rc_file, sizeof(rc_file), "%s/ncsh/" RC_FILE, tmp);
    eassert(!mkdir(location, 0755));
    FILE* file = fopen(rc_file, "w");
    eassert(file);
    fputs("ALIAS ll=ls -l\n", file);
    fclose(file);

    char xdg_var[PATH_MAX + 32];
    snprintf(xdg_var, sizeof(xdg_var), "XDG_CONFIG_HOME=%s", tmp);
    char home_var[] = "HOME=/nonexistent";
    char* envp[] = {home_var, xdg_var, NULL};
    Shell shell = {0};
    shell_init(&shell, &arena, envp);

    // conf_init finds the rc file and leaves it as it is: the shell runs it as a script once it's set up (main.c)
    enum eresult result = conf_init(&shell);
    bool found = shell.config.file.value && !strcmp(shell.config.file.value, rc_file);
    char content[64] = {0};
    FILE* check = fopen(rc_file, "r");
    bool kept = check && fgets(content, sizeof(content), check) && !strcmp(content, "ALIAS ll=ls -l\n");
    if (check) {
        fclose(check);
    }

    unlink(rc_file);
    rmdir(location);
    rmdir(tmp);
    alias_delete();
    eassert(result == E_SUCCESS);
    eassert(found);
    eassert(kept);

    vars_free(&shell);
    env_free(&shell);
    ARENA_TEST_TEARDOWN;
}

// XDG base directory spec: $XDG_CONFIG_HOME/ncsh
void conf_location_xdg_config_home_test()
{
    ARENA_TEST_SETUP;

    char tmp[] = "/tmp/ncsh_conf_tests_XXXXXX";
    eassert(mkdtemp(tmp));
    char xdg_var[PATH_MAX + 32];
    snprintf(xdg_var, sizeof(xdg_var), "XDG_CONFIG_HOME=%s", tmp);
    char home_var[] = "HOME=/nonexistent";
    char* envp[] = {home_var, xdg_var, NULL};
    Shell shell = {0};
    shell_init(&shell, &arena, envp);

    eassert(conf_location_init(&shell) == E_SUCCESS);
    char expected[PATH_MAX];
    snprintf(expected, sizeof(expected), "%s/ncsh", tmp);
    bool matches = !strcmp(shell.config.location.value, expected);
    struct stat st;
    bool created = !stat(expected, &st) && S_ISDIR(st.st_mode);

    rmdir(expected);
    rmdir(tmp);
    eassert(matches);
    eassert(created);

    vars_free(&shell);
    env_free(&shell);
    ARENA_TEST_TEARDOWN;
}

// without XDG_CONFIG_HOME: $HOME/.config/ncsh, creating $HOME/.config if needed
void conf_location_home_test()
{
    ARENA_TEST_SETUP;

    char tmp[] = "/tmp/ncsh_conf_tests_XXXXXX";
    eassert(mkdtemp(tmp));
    char home_var[PATH_MAX + 32];
    snprintf(home_var, sizeof(home_var), "HOME=%s", tmp);
    char* envp[] = {home_var, NULL};
    Shell shell = {0};
    shell_init(&shell, &arena, envp);

    eassert(conf_location_init(&shell) == E_SUCCESS);
    char dot_config[PATH_MAX];
    char expected[PATH_MAX];
    snprintf(dot_config, sizeof(dot_config), "%s/.config", tmp);
    snprintf(expected, sizeof(expected), "%s/.config/ncsh", tmp);
    bool matches = !strcmp(shell.config.location.value, expected);
    struct stat st;
    bool created = !stat(expected, &st) && S_ISDIR(st.st_mode);

    rmdir(expected);
    rmdir(dot_config);
    rmdir(tmp);
    eassert(matches);
    eassert(created);

    vars_free(&shell);
    env_free(&shell);
    ARENA_TEST_TEARDOWN;
}

void conf_tests()
{
    etest_start();

    etest_run(conf_location_xdg_config_home_test);
    etest_run(conf_location_home_test);
    etest_run(conf_init_creates_rc_file_test);
    etest_run(conf_init_finds_rc_file_test);

    etest_finish();
}

#ifndef TEST_ALL
int main()
{
    conf_tests();

    return EXIT_SUCCESS;
}
#endif /* ifndef TEST_ALL */
