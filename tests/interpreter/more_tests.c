/* more_tests.c: tests for what the builtins for a login shell are made of (glob.c, more.c, shopt.c, ps1.c, fc.c).
 * What they print is compared with bash in tests/compare/cases.sh. */

#define _DEFAULT_SOURCE

#include <limits.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include "../../src/interpreter/builtins.h"
#include "../../src/interpreter/fc.h"
#include "../../src/interpreter/glob.h"
#include "../../src/interpreter/more.h"
#include "../../src/interpreter/ps1.h"
#include "../../src/interpreter/shopt.h"
#include "../../src/io/bestline.h"
#include "../../src/ttyio/ttyio.h"
#include "../etest.h"
#include "../lib/arena_test_helper.h"
#include "../lib/shell_test_helper.h"

// globals the interpreter expects (normally defined in main.c)
sig_atomic_t vm_child_pid;
volatile int sigwinch_caught;

extern char** environ;

static char dir[] = "/tmp/ncsh-more-tests.XXXXXX"; // the current directory

#define MORE_TEST_SETUP                                                                                                \
    ARENA_TEST_SETUP;                                                                                                  \
    Shell shell = {0};                                                                                                 \
    shell_init(&shell, &arena, environ);                                                                               \
    shopt_init(&shell, false);                                                                                         \
    [[maybe_unused]] Arena scratch = shell.scratch

#define MORE_TEST_TEARDOWN                                                                                             \
    more_free(&shell);                                                                                                 \
    vars_free(&shell);                                                                                                 \
    env_free(&shell);                                                                                                  \
    ARENA_TEST_TEARDOWN

// The status of a builtin of more.c, -1 when there's none with that name
#define RUN(...)                                                                                                       \
    run(&shell, &scratch, (Str[]){__VA_ARGS__, {0}}, sizeof((Str[]){__VA_ARGS__}) / sizeof(Str))

static int run(Shell* shell, Arena* scratch, Str* argv, size_t argc)
{
    int status = -1;
    return more_run(argv, argc, shell, scratch, &status) ? status : -1;
}

static void touch(const char* name)
{
    FILE* file = fopen(name, "w");
    if (file) {
        fclose(file);
    }
}

// The files that match pattern are names, separated by blanks
static bool globs_to(Shell* shell, Arena scratch, const char* pattern, const char* names)
{
    Str* files = NULL;
    size_t count = glob_expand(pattern, shell, &scratch, &files);
    char all[512] = "";
    for (size_t i = 0; i < count; ++i) {
        strcat(strcat(all, i ? " " : ""), files[i].value);
        if (files[i].length != strlen(files[i].value) + 1) {
            return false;
        }
    }
    if (strcmp(all, names)) {
        printf("%s: '%s', expected '%s'\n", pattern, all, names);
    }
    return !strcmp(all, names);
}

void glob_expand_test()
{
    MORE_TEST_SETUP;
    eassert(globs_to(&shell, scratch, "*.txt", "a.txt b.txt"));
    eassert(globs_to(&shell, scratch, "*", "a.txt b.txt c*d sub"));
    eassert(globs_to(&shell, scratch, ".h*", ".hidden"));
    eassert(globs_to(&shell, scratch, "[!a]*", "b.txt c*d sub"));
    eassert(globs_to(&shell, scratch, "s*/*", "sub/deep sub/x.txt"));
    eassert(globs_to(&shell, scratch, "*/", "sub/"));
    eassert(globs_to(&shell, scratch, "*\\**", "c*d"));
    eassert(globs_to(&shell, scratch, "nosuch*", ""));
    eassert(globs_to(&shell, scratch, "nosuch/*", ""));
    MORE_TEST_TEARDOWN;
}

void glob_expand_options_test()
{
    MORE_TEST_SETUP;
    eassert(globs_to(&shell, scratch, "**/x.txt", "sub/x.txt")); // like * without globstar
    shell.shopt[SHOPT_GLOBSTAR] = true;
    eassert(globs_to(&shell, scratch, "**/*.txt", "a.txt b.txt sub/deep/y.txt sub/x.txt"));
    shell.shopt[SHOPT_DOTGLOB] = true;
    eassert(globs_to(&shell, scratch, "*", ".hidden a.txt b.txt c*d sub"));
    shell.shopt[SHOPT_NOCASEGLOB] = true;
    eassert(globs_to(&shell, scratch, "A*", "a.txt"));
    shell.shopt[SHOPT_EXTGLOB] = true;
    eassert(globs_to(&shell, scratch, "@(a|b).txt", "a.txt b.txt"));
    MORE_TEST_TEARDOWN;
}

void more_names_test()
{
    eassert(more_is(Str_Lit("umask")) && more_is(Str_Lit("dirs")));
    eassert(!more_is(Str_Lit("dir")) && !more_is(Str_Lit("")) && !more_is(Str_Lit("echo")));
    size_t count = 0;
    while (more_name(count).value) {
        eassert(more_name(count).length == strlen(more_name(count).value) + 1);
        ++count;
    }
    eassert(count == 9);
}

void more_umask_test()
{
    MORE_TEST_SETUP;
    mode_t before = umask(022);
    eassert(RUN(Str_Lit("umask"), Str_Lit("027")) == 0);
    eassert(umask(022) == 027);
    eassert(RUN(Str_Lit("umask"), Str_Lit("u=rwx,g=rx,o=")) == 0);
    eassert(umask(022) == 027);
    eassert(RUN(Str_Lit("umask"), Str_Lit("g+w")) == 0);
    eassert(umask(022) == 002);
    eassert(RUN(Str_Lit("umask"), Str_Lit("u=r,")) == 1); // an error changes nothing
    eassert(RUN(Str_Lit("umask"), Str_Lit("888")) == 1);
    eassert(RUN(Str_Lit("umask"), Str_Lit("-z")) == 2);
    eassert(umask(before) == 022);
    MORE_TEST_TEARDOWN;
}

void more_getopts_test()
{
    MORE_TEST_SETUP;
#define GETOPTS RUN(Str_Lit("getopts"), Str_Lit("ab:"), Str_Lit("o"), Str_Lit("-ab"), Str_Lit("x"), Str_Lit("y"))
#define VALUE(name) vars_str(shell.vars, Str_Lit(name))
    eassert(GETOPTS == 0 && estrcmp(VALUE("o"), Str_Lit("a")) && estrcmp(VALUE("OPTIND"), Str_Lit("1")));
    eassert(GETOPTS == 0 && estrcmp(VALUE("o"), Str_Lit("b")) && estrcmp(VALUE("OPTARG"), Str_Lit("x")));
    eassert(GETOPTS == 1 && estrcmp(VALUE("o"), Str_Lit("?")) && estrcmp(VALUE("OPTIND"), Str_Lit("3")));
    eassert(RUN(Str_Lit("getopts"), Str_Lit("a")) == 2);
    MORE_TEST_TEARDOWN;
}

void more_let_test()
{
    MORE_TEST_SETUP;
    eassert(RUN(Str_Lit("let"), Str_Lit("x = 2 + 3")) == 0 && estrcmp(VALUE("x"), Str_Lit("5")));
    eassert(RUN(Str_Lit("let"), Str_Lit("--"), Str_Lit("-1")) == 0);
    eassert(RUN(Str_Lit("let"), Str_Lit("0")) == 1);
    eassert(RUN(Str_Lit("let")) == 1 && RUN(Str_Lit("let"), Str_Lit("--")) == 1);
    MORE_TEST_TEARDOWN;
}

void program_lookup_test()
{
    MORE_TEST_SETUP;
    const char* path = program_lookup(&shell, Str_Lit("sh"), &scratch);
    eassert(path && path[0] == '/' && !strcmp(path + strlen(path) - 3, "/sh"));
    eassert(program_path(&shell, Str_Lit("sh")) == path);
    eassert(!program_path(&shell, Str_Lit("cat"))); // not looked up yet
    eassert(!program_lookup(&shell, Str_Lit("ncsh-nosuch-program"), &scratch));
    eassert(!program_lookup(&shell, Str_Lit("/bin/sh"), &scratch));
    eassert(RUN(Str_Lit("hash"), Str_Lit("-p"), Str_Lit("/bin/cat"), Str_Lit("mine")) == 0);
    eassert(!strcmp(program_path(&shell, Str_Lit("mine")), "/bin/cat"));
    eassert(RUN(Str_Lit("hash"), Str_Lit("-r")) == 0);
    eassert(!program_path(&shell, Str_Lit("mine")) && !program_path(&shell, Str_Lit("sh")));
    MORE_TEST_TEARDOWN;
}

void dirs_stack_test()
{
    MORE_TEST_SETUP;
    char start[PATH_MAX];
    eassert(getcwd(start, sizeof(start)));
    eassert(RUN(Str_Lit("pushd")) == 1); // nowhere to go
    eassert(RUN(Str_Lit("pushd"), Str_Lit("+0")) == 0);
    eassert(RUN(Str_Lit("pushd"), Str_Lit("/")) == 0 && shell.dirs_count == 1);
    eassert(estrcmp(dirs_get(&shell, 0, &scratch), Str_Lit("/")));
    eassert(!strcmp(dirs_get(&shell, 1, &scratch).value, start));
    eassert(!strcmp(dirs_find(&shell, "1", &scratch), start) && !strcmp(dirs_find(&shell, "-0", &scratch), start));
    eassert(!dirs_find(&shell, "2", &scratch) && !dirs_find(&shell, "x", &scratch));
    eassert(RUN(Str_Lit("pushd"), Str_Lit("/nosuch")) == 1 && shell.dirs_count == 1);
    eassert(RUN(Str_Lit("popd")) == 0 && !shell.dirs_count);
    eassert(!strcmp(dirs_get(&shell, 0, &scratch).value, start));
    MORE_TEST_TEARDOWN;
}

void shopt_builtin_test()
{
    MORE_TEST_SETUP;
#define SHOPT(...)                                                                                                     \
    shopt_builtin((Str[]){Str_Lit("shopt"), __VA_ARGS__, {0}}, sizeof((Str[]){__VA_ARGS__}) / sizeof(Str) + 1, &shell)
    eassert(!shell.shopt[SHOPT_NULLGLOB] && !shell.shopt[SHOPT_LOGIN_SHELL]);
    eassert(SHOPT(Str_Lit("-q"), Str_Lit("nullglob")) == 1);
    eassert(SHOPT(Str_Lit("-s"), Str_Lit("nullglob")) == 0 && shell.shopt[SHOPT_NULLGLOB]);
    eassert(SHOPT(Str_Lit("-q"), Str_Lit("nullglob")) == 0);
    eassert(SHOPT(Str_Lit("-u"), Str_Lit("nullglob")) == 0 && !shell.shopt[SHOPT_NULLGLOB]);
    eassert(SHOPT(Str_Lit("-so"), Str_Lit("pipefail")) == 0 && shell.opt.pipefail);
    eassert(SHOPT(Str_Lit("-s"), Str_Lit("nosuch")) == 1 && SHOPT(Str_Lit("-so"), Str_Lit("nosuch")) == 1);
    eassert(SHOPT(Str_Lit("-su"), Str_Lit("nullglob")) == 1 && SHOPT(Str_Lit("-z")) == 2);
    MORE_TEST_TEARDOWN;
}

static bool prompts_as(Shell* shell, Arena scratch, const char* text, const char* expected)
{
    Str prompt = ps1_expand(Str_Get((char*)text), shell, &scratch);
    if (strcmp(prompt.value, expected)) {
        printf("%s: '%s', expected '%s'\n", text, prompt.value, expected);
    }
    return !strcmp(prompt.value, expected) && prompt.length == strlen(expected) + 1;
}

void ps1_expand_test()
{
    MORE_TEST_SETUP;
    setenv("HOME", "/home/someone", 1);
    setenv("PWD", "/home/someone/a/b/c", 1);
    eassert(prompts_as(&shell, scratch, "\\w> ", "~/a/b/c> "));
    eassert(prompts_as(&shell, scratch, "\\W", "c"));
    eassert(vars_set_str(&shell, Str_Lit("PROMPT_DIRTRIM"), Str_Lit("2")));
    eassert(prompts_as(&shell, scratch, "\\w", "~/.../b/c"));
    setenv("PWD", "/home/someone", 1);
    eassert(prompts_as(&shell, scratch, "\\w \\W", "~ ~"));
    eassert(prompts_as(&shell, scratch, "\\[\\e[1m\\]\\101\\\\n\\n", "\033[1mA\\n\n"));
    eassert(prompts_as(&shell, scratch, "\\$", geteuid() ? "$" : "#"));
    eassert(vars_set_str(&shell, Str_Lit("v"), Str_Lit("value")));
    eassert(prompts_as(&shell, scratch, "$v", "value"));
    shell.shopt[SHOPT_PROMPTVARS] = false;
    eassert(prompts_as(&shell, scratch, "$v", "$v"));
    MORE_TEST_TEARDOWN;
}

static char ran[256];

static int record(void* status, Str text, [[maybe_unused]] Arena scratch)
{
    snprintf(ran, sizeof(ran), "%s", text.value);
    return *(int*)status;
}

void fc_builtin_test()
{
    MORE_TEST_SETUP;
    int status = 3;
#define FC(...)                                                                                                        \
    fc_builtin((Str[]){Str_Lit("fc"), __VA_ARGS__, {0}}, sizeof((Str[]){__VA_ARGS__}) / sizeof(Str) + 1, &shell,       \
               record, &status, &scratch)
    bestlineHistoryAdd("echo one");
    bestlineHistoryAdd("ls two");
    bestlineHistoryAdd("echo three");
    eassert(FC(Str_Lit("-s"), Str_Lit("ls")) == 3 && !strcmp(ran, "ls two")); // what it ran has the status
    eassert(FC(Str_Lit("-s"), Str_Lit("two=2"), Str_Lit("ls")) == 3 && !strcmp(ran, "ls 2"));
    eassert(FC(Str_Lit("-e"), Str_Lit("-"), Str_Lit("1")) == 3 && !strcmp(ran, "echo one"));
    *ran = 0;
    eassert(FC(Str_Lit("-s"), Str_Lit("nosuch")) == 1 && FC(Str_Lit("-l"), Str_Lit("nosuch")) == 1);
    eassert(FC(Str_Lit("-z")) == 2 && FC(Str_Lit("-e")) == 2);
    eassert(FC(Str_Lit("-l"), Str_Lit("3"), Str_Lit("1")) == 0 && !*ran); // listing runs nothing
    eassert(FC(Str_Lit("-e"), Str_Lit("false"), Str_Lit("1")) == 3); // the editor's status: the file doesn't run
    eassert(strstr(ran, "false '/tmp/") == ran);
    bestlineHistoryFree();
    MORE_TEST_TEARDOWN;
}

void more_tests()
{
    etest_start();

    etest_run(glob_expand_test);
    etest_run(glob_expand_options_test);
    etest_run(more_names_test);
    etest_run(more_umask_test);
    etest_run(more_getopts_test);
    etest_run(more_let_test);
    etest_run(program_lookup_test);
    etest_run(dirs_stack_test);
    etest_run(shopt_builtin_test);
    etest_run(ps1_expand_test);
    etest_run(fc_builtin_test);

    etest_finish();
}

int main()
{
    tty_init_caps();
    unsetenv("TMPDIR");
    setenv("HISTFILE", "/dev/null", 1);
    if (!mkdtemp(dir) || chdir(dir) || mkdir("sub", 0700) || mkdir("sub/deep", 0700)) {
        perror(dir);
        return EXIT_FAILURE;
    }
    const char* files[] = {"a.txt", "b.txt", "c*d", ".hidden", "sub/x.txt", "sub/deep/y.txt"};
    for (size_t i = 0; i < sizeof(files) / sizeof(files[0]); ++i) {
        touch(files[i]);
    }
    more_tests();
    if (!chdir(dir)) {
        for (size_t i = 0; i < sizeof(files) / sizeof(files[0]); ++i) {
            unlink(files[i]);
        }
        rmdir("sub/deep");
        rmdir("sub");
    }
    rmdir(dir);
    tty_deinit_caps();
    return EXIT_SUCCESS;
}
