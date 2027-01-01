/* Copyright ncsh (C) by Alex Eski 2024 */
/* builtins.h: shell builtins implementations for ncsh */

/* TODO: --- this file is a mess and needs some work --- */

#ifndef _DEFAULT_SOURCE
#define _DEFAULT_SOURCE
#endif /* ifndef _DEFAULT_SOURCE */

#ifndef _POXIC_C_SOURCE
#define _POSIX_C_SOURCE 200809L
#endif /* ifndef _POXIC_C_SOURCE */

#include <assert.h>
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <linux/limits.h>
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <unistd.h>

#include "builtins.h"
#include "exec.h"
#include "jobs.h"
#include "printf.h"
#include "word.h"
#include "../alias.h"
#include "../arena.h"
#include "../defines.h"
#include "../env.h"
#include "../ttyio/ttyio.h"
#include "../types.h"
#include "../vars.h"
#include "../z/z.h"
#include "../io/prompt.h"
#include "../io/bestline.h"

/* External values */
extern int vm_output_fd; // from exec.c, used as fd for writing to stdout

/* Shared builtins data and functions */
static long unsigned int builtins_disabled_state = 0;

/* Forward Declarations */
#define Z "z" // the base command, changes directory
#define Z_ADD "add"
#define Z_RM "rm"
#define Z_REMOVE "remove" // alias for rm
#define Z_PRINT "print"
#define Z_COUNT "count"
static int builtins_z(z_Database* restrict z_db, Str* restrict strs, Arena* arena, Arena* restrict scratch);

#define NCSH_HISTORY "history" // the base command, displays history
#define NCSH_HISTORY_COUNT "count"
#define NCSH_HISTORY_CLEAN "clean"
#define NCSH_HISTORY_ADD "add"
#define NCSH_HISTORY_RM "rm" // alias for rm
#define NCSH_HISTORY_REMOVE "remove"
static int builtins_history(Str* restrict strs);

#define NCSH_ALIAS "alias"
#define NCSH_ALIAS_PRINT "-p"
#define NCSH_ALIAS_PRINT_ "print"
#define NCSH_ALIAS_ADD "add"
#define NCSH_ALIAS_RM "rm"
#define NCSH_ALIAS_REMOVE "remove"
#define NCSH_ALIAS_DELETE "delete"
static int builtins_alias(Str* restrict strs, Arena* restrict arena);

#define NCSH_UNALIAS "unalias"
#define NCSH_UNALIAS_DELETE "-a"
#define NCSH_UNALIAS_DELETE_ALIAS "delete"
static int builtins_unalias(Str* restrict strs);

#define NCSH_EXIT "exit" // the base command
#define NCSH_QUIT "quit" // alias for exit
#define NCSH_Q "q"       // alias for exit
static int builtins_exit(Str* restrict strs);

#define NCSH_ECHO "echo"
static int builtins_echo(Str* restrict strs, bool escapes, Arena* restrict scratch);

#define NCSH_HELP "help"
static int builtins_help(Str* restrict strs);

#define NCSH_CD "cd"
static int builtins_cd(Str* restrict strs);

#define NCSH_PWD "pwd"
static int builtins_pwd(Str* restrict strs);

#define NCSH_KILL "kill"

#define NCSH_VERSION_CMD "version"
static int builtins_version(Str* restrict strs);

#define NCSH_TRUE "true"
static int builtins_true(Str* restrict strs);

#define NCSH_FALSE "false"
static int builtins_false(Str* restrict strs);

#define NCSH_ENABLE "enable"
static int builtins_enable(Str* restrict strs);

#define NCSH_DISABLE "disable"
static int builtins_disable(Str* restrict strs);

#define NCSH_PROMPT "prompt"
#define NCSH_PROMPT_USER "--user"
#define NCSH_PROMPT_USER_SHORT "-u"
#define NCSH_PROMPT_TYPE "--type"
#define NCSH_PROMPT_TYPE_SHORT "-t"
static int builtins_prompt(Str* restrict strs);

// TODO: finish implementation
// #define NCSH_EXPORT "export"
// int builtins_export(Statements* restrict toks, size_t* restrict buf_lens);

// #define NCSH_SET "set"
// static int builtins_set(Str* restrict strs, Env* restrict env);

#define NCSH_UNSET "unset"
static int builtins_unset(Str* restrict strs, Shell* restrict shell, Arena* restrict scratch);

/* Types */
// clang-format off
enum Builtins_Disabled : long unsigned int {
    BF_ALL_ENABLED = 0,
    BF_EXIT =        1 << 0,
    BF_ECHO =        1 << 1,
    BF_HELP =        1 << 2,
    BF_CD =          1 << 3,
    BF_PWD =         1 << 4,
    BF_KILL =        1 << 5,
    BF_VERSION =     1 << 6,
    BF_ALIAS =       1 << 7,
    BF_UNALIAS =     1 << 8,
    BF_TRUE =        1 << 9,
    BF_FALSE =       1 << 10,
    BF_ENABLE =      1 << 11,
    BF_DISABLE =     1 << 12,
    BF_Z =           1 << 13,
    BF_HISTORY =     1 << 14,
    BF_UNSET =       1 << 16,
    BF_PROMPT =      1 << 17,
    // BF_SET =         1 << 13,
    // BF_EXPORT =      1 << 9,
};
// clang-format on

typedef struct {
    enum Builtins_Disabled flag;
    Str str;
    int (*func)(Str* restrict strs);
} Builtin;

static const Builtin builtins[] = {
    {.flag = BF_EXIT, .str.length = sizeof(NCSH_EXIT), .str.value = NCSH_EXIT, .func = &builtins_exit},
    {.flag = BF_EXIT, .str.length = sizeof(NCSH_QUIT), .str.value = NCSH_QUIT, .func = &builtins_exit},
    {.flag = BF_EXIT, .str.length = sizeof(NCSH_Q), .str.value = NCSH_Q, .func = &builtins_exit},
    {.flag = BF_ECHO, .str.length = sizeof(NCSH_ECHO), .str.value = NCSH_ECHO},
    {.flag = BF_HELP, .str.length = sizeof(NCSH_HELP), .str.value = NCSH_HELP, .func = &builtins_help},
    {.flag = BF_CD, .str.length = sizeof(NCSH_CD), .str.value = NCSH_CD, .func = &builtins_cd},
    {.flag = BF_PWD, .str.length = sizeof(NCSH_PWD), .str.value = NCSH_PWD, .func = &builtins_pwd},
    {.flag = BF_VERSION, .str.length = sizeof(NCSH_VERSION_CMD), .str.value = NCSH_VERSION_CMD, .func = &builtins_version},
    {.flag = BF_UNALIAS, .str.length = sizeof(NCSH_UNALIAS), .str.value = NCSH_UNALIAS, .func = &builtins_unalias},
    {.flag = BF_TRUE, .str.length = sizeof(NCSH_TRUE), .str.value = NCSH_TRUE, .func = &builtins_true},
    {.flag = BF_FALSE, .str.length = sizeof(NCSH_FALSE), .str.value = NCSH_FALSE, .func = &builtins_false},
    {.flag = BF_ENABLE, .str.length = sizeof(NCSH_ENABLE), .str.value = NCSH_ENABLE, .func = &builtins_enable},
    {.flag = BF_DISABLE, .str.length = sizeof(NCSH_DISABLE), .str.value = NCSH_DISABLE, .func = &builtins_disable},
    /*{.flag = BF_EXPORT, .str.length = sizeof(NCSH_EXPORT), .str.value = NCSH_EXPORT, .func = &builtins_export},
    {.flag = BF_SET, .str.length = sizeof(NCSH_SET), .str.value = NCSH_SET, .func = &builtins_set},*/
    {.flag = BF_PROMPT, .str.length = sizeof(NCSH_PROMPT), .str.value = NCSH_PROMPT, .func = &builtins_prompt}
};

static constexpr size_t builtins_count = sizeof(builtins) / sizeof(builtins[0]);

/* Implementations */
#define Z_COMMAND_NOT_FOUND "ncsh z: command not found, options not supported."

[[nodiscard]]
static int builtins_z(z_Database* restrict z_db, Str* restrict strs, Arena* restrict arena, Arena* restrict scratch)
{
    assert(z_db); assert(strs && strs->value); assert(arena); assert(scratch);

    if (!strs[1].length) {
        z(&Str_Empty, NULL, z_db, arena, *scratch);
        return EXIT_SUCCESS;
    }

    // skip first position since we know it is 'z'
    Str* args = strs + 1;
    if (!args || !args[1].length) {
        assert(args->value);

        // z print
        if (estrcmp(*args, Str_Lit(Z_PRINT))) {
            z_print(z_db);
            return EXIT_SUCCESS;
        }
        // z count
        if (estrcmp(*args, Str_Lit(Z_COUNT))) {
            z_count(z_db);
            return EXIT_SUCCESS;
        }

        // z
        char cwd[PATH_MAX] = {0};
        if (!getcwd(cwd, PATH_MAX)) {
            tty_perror("ncsh z: Could not load cwd information");
            return EXIT_FAILURE;
        }

        z(args, cwd, z_db, arena, *scratch);
        return EXIT_SUCCESS;
    }

    if (args && args[1].value && !args[2].value) {
        // z add
        if (estrcmp(*args, Str_Lit(Z_ADD))) {
            if (z_add(&args[1], z_db, arena) != Z_SUCCESS) {
                return EXIT_FAILURE_CONTINUE;
            }

            return EXIT_SUCCESS;
        }
        // z rm/remove
        else if (estrcmp(*args, Str_Lit(Z_RM)) ||
                estrcmp(*args, Str_Lit(Z_REMOVE))) {
            if (z_remove(&args[1], z_db) != Z_SUCCESS) {
                return EXIT_FAILURE_CONTINUE;
            }

            return EXIT_SUCCESS;
        }
    }

    if (tty_dwriteln(vm_output_fd, Z_COMMAND_NOT_FOUND, sizeof(Z_COMMAND_NOT_FOUND) - 1) == -1) {
        return EXIT_FAILURE;
    }
    return EXIT_SUCCESS;
}

#define HISTORY_COMMAND_NOT_FOUND "ncsh history: command not found."

[[nodiscard]]
[[maybe_unused]]
static int builtins_history(Str* restrict strs)
{
    assert(strs);

    if (!strs[1].value) {
        return bestlineHistoryPrint(vm_output_fd);
    }

    assert(strs && *strs->value && strs->value[1]);

    // skip first position since we know it is 'history'
    Str* args = strs + 1;
    if (!args || !args->value) {
        if (tty_dwriteln(vm_output_fd, HISTORY_COMMAND_NOT_FOUND,
                           sizeof(HISTORY_COMMAND_NOT_FOUND) - 1) == -1) {
            return EXIT_FAILURE;
        }
        return EXIT_FAILURE_CONTINUE;
    }

    if (args && !args[1].length) {
        if (estrcmp(*args, Str_Lit(NCSH_HISTORY_COUNT))) {
            unsigned count = bestlineHistoryCount();
            tty_println("history count: %u", count);
            return EXIT_SUCCESS;
        }
        else if (estrcmp(*args, Str_Lit(NCSH_HISTORY_CLEAN))) {
            return bestlineHistoryClean();
        }
    }

    if (args && args[1].value && !args[2].value) {
        // history add
        if (estrcmp(*args, Str_Lit(NCSH_HISTORY_ADD))) {
            return bestlineHistoryAddSave(args[1].value);
        }
        // history rm/remove
        else if (estrcmp(*args, Str_Lit(NCSH_HISTORY_RM)) ||
                 estrcmp(*args, Str_Lit(NCSH_HISTORY_REMOVE))) {
            return bestlineHistoryRemove(args[1].value);
        }
    }

    if (tty_dwriteln(vm_output_fd, HISTORY_COMMAND_NOT_FOUND,
                       sizeof(HISTORY_COMMAND_NOT_FOUND) - 1) == -1) {
        return EXIT_FAILURE;
    }
    return EXIT_FAILURE_CONTINUE;
}

#define ALIAS_ADD_USAGE "ncsh: alias: add usage: alias add {alias} {command}."
#define ALIAS_REMOVE_USAGE "ncsh: alias: remove/rm usage: alias {remove/rm} {alias} {command}."
#define ALIAS_USAGE                                                                                                    \
    "ncsh: alias: option not found. Options are alias or alias -p to print aliases, alias add, alias remove/rm, and "  \
    "alias delete to delete all aliases."

[[nodiscard]]
static int builtins_alias(Str* restrict strs, Arena* restrict arena)
{
    assert(strs && strs->value && *strs->value);

    // alias, alias -p: all of them, alias name='value' like bash
    Str* args = strs + 1;
    if (!args->value || (estrcmp(*args, Str_Lit(NCSH_ALIAS_PRINT)) && !args[1].value) ||
        (estrcmp(*args, Str_Lit(NCSH_ALIAS_PRINT_)) && !args[1].value)) {
        alias_print(vm_output_fd);
        return EXIT_SUCCESS;
    }

    // ncsh's own forms: alias add NAME COMMAND, alias rm NAME, alias delete
    if (estrcmp(*args, Str_Lit(NCSH_ALIAS_ADD)) && args[1].value && args[2].value) {
        alias_set(args[1], args[2]);
        return EXIT_SUCCESS;
    }
    if ((estrcmp(*args, Str_Lit(NCSH_ALIAS_RM)) || estrcmp(*args, Str_Lit(NCSH_ALIAS_REMOVE))) && args[1].value) {
        alias_remove(args[1]);
        return EXIT_SUCCESS;
    }
    if (estrcmp(*args, Str_Lit(NCSH_ALIAS_DELETE)) && !args[1].value) {
        alias_delete();
        return EXIT_SUCCESS;
    }

    // alias NAME=VALUE... defines them, alias NAME prints it
    int status = EXIT_SUCCESS;
    for (; args->value; ++args) {
        char* eq = strchr(args->value, '=');
        if (!eq) {
            if (!alias_print_one(vm_output_fd, *args)) {
                tty_fprintln(stderr, "ncsh: alias: %s: not found", args->value);
                status = EXIT_FAILURE;
            }
            continue;
        }
        size_t name_len = (size_t)(eq - args->value);
        if (!name_len) {
            tty_fprintln(stderr, "ncsh: alias: `%s': invalid alias name", args->value);
            status = EXIT_FAILURE;
            continue;
        }
        char* name = arena_malloc(arena, name_len + 1, char);
        memcpy(name, args->value, name_len);
        Str value = {.value = eq + 1, .length = args->length - name_len - 1};
        alias_set((Str){.value = name, .length = name_len + 1}, value);
    }
    return status;
}

#define UNALIAS_USAGE                                                                                                  \
    "ncsh: unalias: usage is unalias, unalias -a to delete all aliases, or unalias {aliases} to remove specific "      \
    "alias(es)."

[[nodiscard]]
static int builtins_unalias(Str* restrict strs)
{
    assert(strs && strs->value);

    // unalias NAME..., unalias -a: all of them
    Str* args = strs + 1;
    if (!args->value) {
        tty_fprintln(stderr, "unalias: usage: unalias [-a] name [name ...]");
        return 2;
    }
    if (estrcmp(*args, Str_Lit(NCSH_UNALIAS_DELETE)) || estrcmp(*args, Str_Lit(NCSH_UNALIAS_DELETE_ALIAS))) {
        alias_delete();
        return EXIT_SUCCESS;
    }
    int status = EXIT_SUCCESS;
    for (; args->value; ++args) {
        if (!alias_remove(*args)) {
            tty_fprintln(stderr, "ncsh: unalias: %s: not found", args->value);
            status = EXIT_FAILURE;
        }
    }
    return status;
}

[[nodiscard]]
static int builtins_exit([[maybe_unused]] Str* strs)
{
    return EXIT_SUCCESS_END;
}

/* echo_option
 * -n, -e, -E, or several of them in one argument. Anything else is text. Returns: whether it's an option.
 */
[[nodiscard]]
static bool echo_option(const char* restrict arg, bool* restrict newline, bool* restrict escapes)
{
    if (arg[0] != '-' || !arg[1] || arg[1 + strspn(arg + 1, "neE")]) {
        return false;
    }
    for (const char* c = arg + 1; *c; ++c) {
        if (*c == 'n') {
            *newline = false;
        }
        else {
            *escapes = *c == 'e';
        }
    }
    return true;
}

/* builtins_echo
 * echo [-neE] [ARGS...]: -n leaves out the newline, -e expands backslash escapes, -E doesn't. escapes: the default
 * (shopt xpg_echo).
 */
[[nodiscard]]
static int builtins_echo(Str* restrict strs, bool escapes, Arena* restrict scratch)
{
    assert(strs && *strs->value);
    Str* args = strs + 1;
    bool newline = true;
    while (args->value && echo_option(args->value, &newline, &escapes)) {
        ++args;
    }

    size_t len = 1;
    for (Str* arg = args; arg->value; ++arg) {
        len += arg->length; // with the space after it
    }
    char* out = arena_malloc(scratch, len + 1, char);
    size_t n = 0;
    bool stop = false; // \c ends the output
    for (Str* arg = args; arg->value && !stop; ++arg) {
        if (arg != args) {
            out[n++] = ' ';
        }
        n += escapes ? printf_echo_escapes(out + n, *arg, &stop, scratch) : arg->length - 1;
        if (!escapes) {
            memcpy(out + n - (arg->length - 1), arg->value, arg->length - 1);
        }
    }
    if (newline && !stop) {
        out[n++] = '\n';
    }

    for (size_t written = 0; written < n;) {
        ssize_t w = write(vm_output_fd, out + written, n - written);
        if (w < 0 && errno == EINTR) {
            continue;
        }
        if (w < 0) {
            tty_fprintln(stderr, "ncsh: echo: write error: %s", strerror(errno));
            return EXIT_FAILURE;
        }
        written += (size_t)w;
    }
    return EXIT_SUCCESS;
}

#define NCSH_TITLE "ncsh " NCSH_VERSION ""

#define NCSH_COPYRIGHT                                                                                                 \
    "Copyright (C) 2025 Alex Eski"

#define NCSH_LICENSE                                                                                                   \
    "License GPLv3+: GNU GPL version 3 or later <https://gnu.org/licenses/gpl.html>. "
#define NCSH_LICENSE_NO_WARRANTY                                                                                       \
    "This program comes with ABSOLUTELY NO WARRANTY."
#define NCSH_LICENSE_INFO                                                                                              \
    "This is free software, and you are welcome to redistribute it "                                                   \
    "under certain conditions."

#define HELP_MESSAGE "ncsh help"
#define HELP_FORMAT "Builtin Commands: {command} {args}"
#define HELP_QUIT                                                                                                      \
    "q:		          To exit, type q, exit, or quit and press enter. You can also use Ctrl+D to exit."
#define HELP_CHANGEDIR "cd/z:		          You can change directory with cd or z."
#define HELP_Z                                                                                                         \
    "z {directory}:            A builtin autojump/z command. An enhanced cd command that keeps track of history and "  \
    "fuzzy matches against previously visited directories."
#define HELP_Z_ADD "z add {directory}:        Manually add a directory to your z database."
#define HELP_Z_RM                                                                                                      \
    "z rm {directory}:         Manually remove a directory from your z database. Can also call using 'z remove "       \
    "{directory}'."
#define HELP_Z_PRINT "z print:                  Print out information about the entries in your z database."
#define HELP_ECHO "echo:		          You can write things to the screen using echo."
#define HELP_HISTORY "history:	          You can see your command history using the history command."
#define HELP_HISTORY_COUNT                                                                                             \
    "history count:            You can see the number of entries in your history with history count command."
#define HELP_HISTORY_CLEAN                                                                                             \
    "history clean:            Removes all duplicates from the history file and reloads deduplicated history into "    \
    "memory."
#define HELP_HISTORY_ADD "history add {command}:    Add a command to your history without executing the command."
#define HELP_HISTORY_RM                                                                                                \
    "history rm {command}:     Remove a command from your history. Please note, the history is cleaned first to "      \
    "dededuplicate. Can also call using 'history remove {command}."
#define HELP_PWD "pwd:         	          Prints the current working directory."
#define HELP_KILL "kill {processId}:         Terminates the process with associated processId."

#define HELP_WRITE(str)                                                                                                \
    constexpr size_t str##_len = sizeof(str) - 1;                                                                      \
    if (tty_dwriteln(vm_output_fd, str, str##_len) == -1) {                                                          \
        tty_perror(NCSH_ERROR_STDOUT);                                                                           \
        return EXIT_FAILURE;                                                                                           \
    }

#define HELP_WRITELN(str)                                                                                                \
    constexpr size_t str##_len = sizeof(str) - 1;                                                                      \
    if (tty_dwriteln(vm_output_fd, str, str##_len) == -1) {                                                          \
        tty_perror(NCSH_ERROR_STDOUT);                                                                           \
        return EXIT_FAILURE;                                                                                           \
    } \
    tty_dsend(vm_output_fd, &tcaps.newline);


[[nodiscard]]
static int builtins_help([[maybe_unused]] Str* restrict strs)
{
    constexpr size_t len = sizeof(NCSH_TITLE) - 1;
    if (tty_dwriteln(vm_output_fd, NCSH_TITLE, len) == -1) {
        tty_perror(NCSH_ERROR_STDOUT);
        return EXIT_FAILURE;
    }

    HELP_WRITE(NCSH_COPYRIGHT);
    HELP_WRITE(NCSH_LICENSE);
    HELP_WRITE(NCSH_LICENSE_NO_WARRANTY);
    HELP_WRITELN(NCSH_LICENSE_INFO);
    HELP_WRITELN(HELP_MESSAGE);
    HELP_WRITELN(HELP_FORMAT);
    HELP_WRITELN(HELP_QUIT);
    HELP_WRITELN(HELP_CHANGEDIR);
    HELP_WRITELN(HELP_Z);
    HELP_WRITELN(HELP_Z_ADD);
    HELP_WRITELN(HELP_Z_RM);
    HELP_WRITELN(HELP_Z_PRINT);
    HELP_WRITELN(HELP_ECHO);
    HELP_WRITELN(HELP_HISTORY);
    HELP_WRITELN(HELP_HISTORY_COUNT);
    HELP_WRITELN(HELP_HISTORY_CLEAN);
    HELP_WRITELN(HELP_HISTORY_ADD);
    HELP_WRITELN(HELP_HISTORY_RM);
    HELP_WRITELN(HELP_PWD);
    HELP_WRITELN(HELP_KILL);

    // controls
    // HELP_WRITE(HELP_BASIC_CONTROLS);
    // CTRL + W, CTRL + U, etc.
    // autocomplete
    // HELP_WRITE(HELP_AUTOCOMPLETIONS);
    // HELP_WRITE(HELP_TAB_AUTOCOMPLETIONS);
    // HELP_WRITE(HELP_AUTOCOMPLETIONS_MORE_INFO);

    fflush(stdout);
    return EXIT_SUCCESS;
}

#define NCSH_COULD_NOT_CD "ncsh cd: could not change directory."

/* cwd_changed
 * After a command that can change the directory: keep PWD and OLDPWD right. old is the directory before it.
 */
static void cwd_changed(const char* restrict old)
{
    char cwd[PATH_MAX];
    if (!getcwd(cwd, sizeof(cwd)) || !strcmp(cwd, old)) {
        return;
    }
    setenv("OLDPWD", old, 1);
    setenv("PWD", cwd, 1);
}

int builtins_cd_dir(const char* restrict dir)
{
    Str argv[] = {Str_Lit(NCSH_CD), Str_Lit("--"), Str_Get((char*)dir), {0}};
    return builtins_cd(argv);
}

[[nodiscard]]
static int builtins_cd(Str* restrict strs)
{
    assert(strs && strs->value);

    // cd: $HOME, cd -: $OLDPWD (and print it), cd DIR. PWD and OLDPWD are updated, like other shells.
    // -P and -L are accepted: PWD is always the physical directory, like with -P
    Str* args = strs + 1;
    while (args->value && args->value[0] == '-' && args->value[1] && !args->value[1 + strspn(args->value + 1, "PLe")]) {
        ++args;
    }
    if (args->value && !strcmp(args->value, "--")) {
        ++args;
    }
    else if (args->value && args->value[0] == '-' && args->value[1]) {
        tty_fprintln(stderr, "ncsh: cd: %s: invalid option", args->value);
        return 2;
    }
    const char* dir = args->value;
    bool print = false;
    if (!dir) {
        dir = getenv("HOME");
        if (!dir) {
            tty_fprintln(stderr, "ncsh: cd: HOME not set");
            return EXIT_FAILURE;
        }
    }
    else if (!strcmp(dir, "-")) {
        dir = getenv("OLDPWD");
        if (!dir) {
            tty_fprintln(stderr, "ncsh: cd: OLDPWD not set");
            return EXIT_FAILURE;
        }
        print = true;
    }

    char old[PATH_MAX];
    bool has_old = getcwd(old, sizeof(old)) != NULL;
    if (chdir(dir)) {
        tty_fprintln(stderr, "ncsh: cd: %s: %s", dir, strerror(errno));
        return EXIT_FAILURE;
    }
    if (has_old) {
        setenv("OLDPWD", old, 1);
    }
    char cwd[PATH_MAX];
    if (getcwd(cwd, sizeof(cwd))) {
        setenv("PWD", cwd, 1);
        if (print) {
            tty_dprint(vm_output_fd, "%s\n", cwd);
        }
    }
    return EXIT_SUCCESS;
}

[[nodiscard]]
static int builtins_pwd([[maybe_unused]] Str* restrict strs)
{
    char path[PATH_MAX];
    if (!getcwd(path, sizeof(path))) {
        tty_perror("ncsh pwd: Error when getting current directory");
        return EXIT_FAILURE;
    }

    tty_puts(path);
    return EXIT_SUCCESS;
}

#define KILL_NOTHING_TO_KILL "ncsh kill: nothing to kill, please pass in a process ID (PID)."
#define KILL_COULDNT_PARSE_PID "ncsh kill: could not parse process ID (PID) from arguments."


[[nodiscard]]
static int builtins_version([[maybe_unused]] Str* restrict strs)
{
    return tty_dwriteln(vm_output_fd, NCSH_TITLE, sizeof(NCSH_TITLE) - 1) == EOF ? EXIT_FAILURE : EXIT_SUCCESS;
}

[[nodiscard]]
static int builtins_true([[maybe_unused]] Str* restrict strs)
{
    return EXIT_SUCCESS;
}

[[nodiscard]]
static int builtins_false([[maybe_unused]] Str* restrict strs)
{
    return EXIT_FAILURE;
}

void builtins_print()
{
    for (size_t i = 0; i < builtins_count; ++i) {
        tty_println("%s", builtins[i].str.value);
    }
}

void builtins_print_enabled()
{
    if (!builtins_disabled_state) {
        for (size_t i = 0; i < builtins_count; ++i) {
            tty_println("%s: enabled", builtins[i].str.value);
        }
    }
    else {
        for (size_t i = 0; i < builtins_count; ++i) {
            if ((builtins_disabled_state & builtins[i].flag)) {
                tty_println("%s: disabled", builtins[i].str.value);
            }
            else {
                tty_println("%s: enabled", builtins[i].str.value);
            }
        }
    }
}

static int builtins_disable__(Str* restrict str)
{
    for (size_t i = 0; i < builtins_count; ++i) {
        if (estrcmp(*str, builtins[i].str)) {
            if (builtins_disabled_state & builtins[i].flag) {
                tty_println("ncsh disable: the builtin '%s' was already disable", builtins[i].str.value);
                return EXIT_SUCCESS;
            }
            if (builtins_disabled_state == 0 || builtins_disabled_state | builtins[i].flag) {
                builtins_disabled_state |= builtins[i].flag;
                tty_println("ncsh disable: disabled builtin %s.", builtins[i].str.value);
                return EXIT_SUCCESS;
            }
        }
    }
    return EXIT_FAILURE_CONTINUE;
}

#define DISABLE_BUILTIN_NOT_FOUND "ncsh disable: command not found, could not disable."
#define DISABLE_NO_COMMAND_ARG "ncsh enable: no command passed in to disable."
[[nodiscard]]
static int builtins_disable(Str* restrict strs)
{
    assert(strs && strs->value);

    // skip first position since we know it is 'enable' or 'disable'
    Str* args = strs + 1;
    if (!args || !args->value) {
        builtins_print();
        return EXIT_SUCCESS;
    }

    if (!builtins_disable__(args)) {
        return EXIT_SUCCESS;
    }

    tty_dwriteln(vm_output_fd, DISABLE_BUILTIN_NOT_FOUND, sizeof(DISABLE_BUILTIN_NOT_FOUND) - 1);
    return EXIT_SUCCESS;
}

#define ENABLE_OPTION_NOT_SUPPORTED "ncsh enable: command not found, options entered not supported."

[[nodiscard]]
static int builtins_enable(Str* restrict strs)
{
    assert(strs && strs->value);

    // skip first position since we know it is 'enable'
    Str* args = strs + 1;
    if (!args || !args->value) {
        builtins_print();
        return EXIT_SUCCESS;
    }

    if (args->length == 3) {
        if (estrcmp(*args, Str_Lit("-a"))) {
            builtins_print_enabled();
            return EXIT_SUCCESS;
        }
        else if (estrcmp(*args, Str_Lit("-n"))) {
            ++args;
            return builtins_disable__(args);
        }
    }

    for (size_t i = 0; i < builtins_count; ++i) {
        if (estrcmp(*args, builtins[i].str)) {
            if (builtins_disabled_state == 0 || !(builtins_disabled_state & builtins[i].flag)) {
                tty_println("ncsh enable: the builtin '%s' is already enabled", builtins[i].str.value);
                return EXIT_SUCCESS;
            }
            if (builtins_disabled_state & builtins[i].flag) {
                builtins_disabled_state ^= builtins[i].flag;
                tty_println("ncsh enable: enabled builtin %s.", builtins[i].str.value);
                return EXIT_SUCCESS;
            }
        }
    }

    if (tty_dwriteln(vm_output_fd, ENABLE_OPTION_NOT_SUPPORTED,
                       sizeof(ENABLE_OPTION_NOT_SUPPORTED) - 1) == -1) {
        return EXIT_FAILURE;
    }
    return EXIT_SUCCESS;
}

#define PROMPT_OPTION_NONE "ncsh prompt: please pass in at least one option:\n" \
    "--user (-u): false, true\n" \
    "--type (-t): short, normal, none, fish"
#define PROMPT_USER_OPTION_NOT_SUPPORTED "ncsh prompt: unsupported option for user."
#define PROMPT_TYPE_OPTION_NOT_SUPPORTED "ncsh prompt: unsupported option for type."
#define PROMPT_OPTION_NO_VALUE "ncsh prompt: no value found for option."
[[nodiscard]]
static int builtins_prompt(Str* restrict strs)
{
    assert(strs && strs->value);

    // skip first position since we know it is 'enable'
    Str* args = strs + 1;
    if (!args || !args->value ||
            estrcmp(*args, Str_Lit("--help")) ||
            estrcmp(*args, Str_Lit("-h"))) {
        if (tty_dwriteln(vm_output_fd, PROMPT_OPTION_NONE,
                       sizeof(PROMPT_OPTION_NONE) - 1) == -1) {
            return EXIT_FAILURE;
        }
        return EXIT_SUCCESS;
    }

    while (args && args->value) {
        if (estrcmp(*args, Str_Lit(NCSH_PROMPT_TYPE)) || estrcmp(*args, Str_Lit(NCSH_PROMPT_TYPE_SHORT))) {
            ++args;
            if (!args || !args->value) {
                if (tty_dwriteln(vm_output_fd, PROMPT_OPTION_NONE,
                               sizeof(PROMPT_OPTION_NONE) - 1) == -1) {
                    return EXIT_FAILURE;
                }
                return EXIT_SUCCESS;
            }

            if (prompt_dir_type_set(*args) != EXIT_SUCCESS) {
                if (tty_dwriteln(vm_output_fd, PROMPT_TYPE_OPTION_NOT_SUPPORTED,
                               sizeof(PROMPT_TYPE_OPTION_NOT_SUPPORTED) - 1) == -1) {
                    return EXIT_FAILURE;
                }
                return EXIT_FAILURE_CONTINUE;
            }
        }

        if (estrcmp(*args, Str_Lit(NCSH_PROMPT_USER)) || estrcmp(*args, Str_Lit(NCSH_PROMPT_USER_SHORT))) {
            ++args;
            if (!args || !args->value) {
                if (tty_dwriteln(vm_output_fd, PROMPT_OPTION_NONE,
                               sizeof(PROMPT_OPTION_NONE) - 1) == -1) {
                    return EXIT_FAILURE;
                }
                return EXIT_SUCCESS;
            }

            if (prompt_show_user_set(*args) != EXIT_SUCCESS) {
                if (tty_dwriteln(vm_output_fd, PROMPT_USER_OPTION_NOT_SUPPORTED,
                               sizeof(PROMPT_USER_OPTION_NOT_SUPPORTED) - 1) == -1) {
                    return EXIT_FAILURE;
                }
                return EXIT_FAILURE_CONTINUE;
            }
        }
        ++args;
    }

    return EXIT_SUCCESS;
}

// TODO: implement export
/*#define EXPORT_OPTION_NOT_SUPPORTED "ncsh export: command not found, options entered not supported."
#define EXPORT_OPTIONS \*/
//     "ncsh export: please pass in at least once argument. export currently supports modifying $PATH and $HOME."

// [[nodiscard]]
// static int builtins_export(Tokens* restrict toks, size_t* restrict buf_lens)
// {
//     (void)buf_lens;
//     assert(toks && toks->head && toks->head->next);
//
//     // skip first position since we know it is 'export'
//     Token* tok = toks->head->next->next;
//     if (!tok || !tok->val) {
//         if (builtins_write(vm_output_fd, EXPORT_OPTION_NOT_SUPPORTED,
//                            sizeof(EXPORT_OPTION_NOT_SUPPORTED) - 1) == -1) {
//             return EXIT_FAILURE;
//         }
//         return EXIT_FAILURE_CONTINUE;
//     }
//
//     if (estrcmp(tok->val, tok->len, NCSH_PATH_VAR, sizeof(NCSH_PATH_VAR))) {
//         puts("export $PATH found");
//     }
//     else if (estrcmp(tok->val, tok->len, NCSH_HOME_VAR, sizeof(NCSH_HOME_VAR))) {
//         puts("export $HOME found");
//     }
//     else {
//         if (builtins_write(vm_output_fd, EXPORT_OPTION_NOT_SUPPORTED,
//                            sizeof(EXPORT_OPTION_NOT_SUPPORTED) - 1) == -1) {
//             return EXIT_FAILURE;
//         }
//     }
//
//     return EXIT_SUCCESS;
// }

// // TODO: implement declare

// // NOTE: set is not implemented.
// // TODO: finish set/unset implementations
// [[nodiscard]]
// static int builtins_set_e()
// {
//     puts("set e detected");
//     return EXIT_SUCCESS;
// }
//
// #define SET_NOTHING_TO_SET "ncsh set: nothing to set, please pass in a value to set (i.e. '-e', '-c')"
// #define SET_VALID_OPERATIONS "ncsh set: valid set operations are in the form '-e', '-c', etc."
// [[nodiscard]]
// static int builtins_set(Tokens* restrict toks, size_t* restrict buf_lens)
// {
//     (void)buf_lens;
//     assert(toks && toks->head && toks->head->next);
//
//     // skip first position since we know it is 'set'
//     Token* tok = toks->head->next->next;
//     if (!tok || !tok->val) {
//         if (builtins_write(vm_output_fd, SET_NOTHING_TO_SET, sizeof(SET_NOTHING_TO_SET) - 1) == -1) {
//             return EXIT_FAILURE;
//         }
//
//         return EXIT_SUCCESS;
//     }
//
//     if (tok->len > 3 || tok->val[0] != '-') {
//         if (builtins_write(vm_output_fd, SET_VALID_OPERATIONS, sizeof(SET_VALID_OPERATIONS) - 1) ==
//             -1) {
//             return EXIT_FAILURE;
//         }
//
//         return EXIT_SUCCESS;
//     }
//
//     switch (tok->val[1]) {
//     case 'e': {
//         return builtins_set_e();
//     }
//     default: {
//         break;
//     }
//     }
//
//     return EXIT_SUCCESS;
// }

#define UNSET_NOTHING_TO_UNSET "ncsh unset: nothing to unset, please pass in a value to unset."
[[nodiscard]]
static int builtins_unset(Str* restrict strs, Shell* restrict shell, Arena* restrict scratch)
{
    assert(strs); assert(strs->value); assert(shell);

    // unset [-v] NAME...: variables, unset -f NAME...: functions
    Str* args = strs + 1;
    bool functions = false;
    bool references = false; // unset -n: the reference itself, not the variable it refers to
    while (args->value && args->value[0] == '-' && args->value[1]) {
        if (!strcmp(args->value, "-f")) {
            functions = true;
        }
        else if (!strcmp(args->value, "-n")) {
            references = true;
        }
        else if (strcmp(args->value, "-v")) {
            tty_fprintln(stderr, "ncsh: unset: %s: invalid option", args->value);
            return 2;
        }
        ++args;
    }

    int status = EXIT_SUCCESS;
    for (; args->value; ++args) {
        if (functions) {
            exec_unset_function(shell, *args);
            continue;
        }
        Var* reference = references ? vars_slot(shell->vars, *args) : NULL;
        if (reference && reference->attrs.nameref && !reference->readonly) {
            var_clear(reference);
            continue;
        }
        char* bracket = strchr(args->value, '[');
        size_t len = args->length - 1;
        if (bracket && len > 2 && args->value[len - 1] == ']') { // unset 'a[i]': one element
            Str name = {.value = args->value, .length = (size_t)(bracket - args->value) + 1};
            char name_buf[256];
            if (name.length > sizeof(name_buf)) {
                status = EXIT_FAILURE;
                continue;
            }
            memcpy(name_buf, name.value, name.length - 1);
            name_buf[name.length - 1] = 0;
            name.value = name_buf;
            Str sub = {.value = bracket + 1, .length = len - (size_t)(bracket - args->value) - 1};
            char* sub_buf = arena_malloc(scratch, sub.length, char);
            memcpy(sub_buf, sub.value, sub.length - 1);
            sub_buf[sub.length - 1] = 0;
            sub.value = sub_buf;
            Var* var = vars_get(shell->vars, name);
            if (var && var->readonly) {
                tty_fprintln(stderr, "ncsh: unset: %s: cannot unset: readonly variable", name.value);
                status = EXIT_FAILURE;
                continue;
            }
            if (!strcmp(sub.value, "@") || !strcmp(sub.value, "*")) {
                (void)vars_unset(shell, name);
                continue;
            }
            Assoc* m = vars_assoc_get(shell->vars, name);
            if (m) { // unset 'm[key]': the key as it is
                assoc_unset(m, sub);
                continue;
            }
            int64_t idx;
            if (!word_arith(sub, shell, scratch, &idx)) {
                status = EXIT_FAILURE;
                continue;
            }
            Array* arr = vars_array_get(shell->vars, name);
            if (arr) {
                if (idx < 0) {
                    idx += array_max(arr) + 1;
                }
                array_unset(arr, idx);
            }
            else if (idx == 0) {
                (void)vars_unset(shell, name);
            }
            continue;
        }
        if (!vars_unset(shell, *args)) {
            status = EXIT_FAILURE;
            continue;
        }
        Str* val = env_get(shell->env, *args);
        if (val && val->value) {
            val->value = NULL;
            val->length = 0;
        }
    }
    return status;
}

/* builtins_check_and_run
 * Checks current command against builtins, and if matches runs the builtin.
 */
[[nodiscard]]
/* builtins_exit_status
 * The status exit uses: its argument, or the status of the last command.
 * A non-numeric argument is an error, and like bash the shell still exits, with status 2.
 */
[[nodiscard]]
static int builtins_exit_status(Str* restrict argv, size_t argc, Shell* restrict shell)
{
    if (argc < 2 || !argv[1].value || !*argv[1].value) {
        return shell->status;
    }

    const char* c = argv[1].value;
    bool negative = *c == '-';
    if (*c == '-' || *c == '+') {
        ++c;
    }
    long long n = 0;
    size_t digits = 0;
    for (; *c >= '0' && *c <= '9' && digits < 18; ++c, ++digits) {
        n = n * 10 + (*c - '0');
    }
    if (!digits || *c) {
        tty_fprintln(stderr, "ncsh: exit: %s: numeric argument required", argv[1].value);
        return 2;
    }
    return (int)((negative ? -n : n) & 0xFF);
}

[[nodiscard]]
static bool builtins_is_exit(Str cmd)
{
    return estrcmp(cmd, Str_Lit(NCSH_EXIT)) || estrcmp(cmd, Str_Lit(NCSH_QUIT)) || estrcmp(cmd, Str_Lit(NCSH_Q));
}

/* Set_Option
 * The options set can change: set -e, set -o errexit, set +e ...
 */
typedef struct {
    const char* name;
    char letter; // 0 when there's only the long name
    size_t offset;
} Set_Option;

static const Set_Option set_options[] = {
    {"allexport", 'a', offsetof(Shell, opt.allexport)}, {"errexit", 'e', offsetof(Shell, opt.errexit)},
    {"noclobber", 'C', offsetof(Shell, opt.noclobber)}, {"noglob", 'f', offsetof(Shell, opt.noglob)},
    {"nounset", 'u', offsetof(Shell, opt.nounset)},     {"pipefail", 0, offsetof(Shell, opt.pipefail)},
    {"xtrace", 'x', offsetof(Shell, opt.xtrace)},
};

[[nodiscard]]
static bool* set_option_flag(Shell* restrict shell, const Set_Option* restrict option)
{
    return (bool*)((char*)shell + option->offset);
}

static void builtins_set_print_options(Shell* restrict shell, bool as_commands)
{
    for (size_t i = 0; i < sizeof(set_options) / sizeof(set_options[0]); ++i) {
        bool on = *set_option_flag(shell, &set_options[i]);
        if (as_commands) {
            tty_dprint(vm_output_fd, "set %co %s\n", on ? '-' : '+', set_options[i].name);
        }
        else {
            tty_dprint(vm_output_fd, "%-15s\t%s\n", set_options[i].name, on ? "on" : "off");
        }
    }
}

const char* builtins_option_name(size_t i)
{
    return i < sizeof(set_options) / sizeof(set_options[0]) ? set_options[i].name : NULL;
}

bool builtins_get_option(Shell* restrict shell, const char* restrict name, bool* restrict on)
{
    for (size_t k = 0; k < sizeof(set_options) / sizeof(set_options[0]); ++k) {
        if (!strcmp(name, set_options[k].name)) {
            *on = *set_option_flag(shell, &set_options[k]);
            return true;
        }
    }
    return false;
}

bool builtins_set_option(Shell* restrict shell, const char* restrict name, bool on)
{
    for (size_t k = 0; k < sizeof(set_options) / sizeof(set_options[0]); ++k) {
        if (!strcmp(name, set_options[k].name)) {
            *set_option_flag(shell, &set_options[k]) = on;
            return true;
        }
    }
    return false;
}

bool builtins_set_letter(Shell* restrict shell, char letter, bool on)
{
    for (size_t k = 0; k < sizeof(set_options) / sizeof(set_options[0]); ++k) {
        if (set_options[k].letter && set_options[k].letter == letter) {
            *set_option_flag(shell, &set_options[k]) = on;
            return true;
        }
    }
    return false;
}

/* builtins_set
 * set [-+aeCfux] [-+o NAME] [--] [ARGS]: change options, and replace the positional parameters with ARGS.
 * set -o and set +o list the options. Without arguments, prints the shell's variables.
 */
[[nodiscard]]
static int builtins_set(Str* restrict argv, size_t argc, Shell* restrict shell)
{
    if (argc < 2) {
        for (size_t k = 0; k < shell->vars->capacity; ++k) {
            Var_Entry* entry = shell->vars->slots[k];
            if (!entry || entry->var.type == V_EMPTY) {
                continue;
            }
            Var* var = &entry->var;
            if (var->type == V_ASSOC) { // name=([key]="value" )
                Assoc* m = var->val.m;
                tty_dprint(vm_output_fd, "%s=(", entry->name.value);
                for (size_t e = 0; e < m->count; ++e) {
                    tty_dprint(vm_output_fd, "[%s]=\"%s\" ", m->keys[e].value, m->vals[e].value);
                }
                tty_dprint(vm_output_fd, ")\n");
            }
            else if (var->type == V_ARRAY) { // name=([0]="a" [1]="b")
                Array* arr = var->val.a;
                tty_dprint(vm_output_fd, "%s=(", entry->name.value);
                for (size_t e = 0; e < arr->count; ++e) {
                    tty_dprint(vm_output_fd, "%s[%lld]=\"%s\"", e ? " " : "", (long long)arr->idx[e], arr->vals[e].value);
                }
                tty_dprint(vm_output_fd, ")\n");
            }
            else {
                tty_dprint(vm_output_fd, "%s=%s\n", entry->name.value, var->val.s.value);
            }
        }
        return EXIT_SUCCESS;
    }

    size_t i = 1;
    bool params = false; // the rest of the arguments replace the positional parameters
    while (i < argc) {
        const char* a = argv[i].value;
        if (!strcmp(a, "--")) {
            ++i;
            params = true;
            break;
        }
        if (!strcmp(a, "-")) { // like bash: the rest are parameters, -x is turned off
            shell->opt.xtrace = false;
            ++i;
            params = true;
            break;
        }
        if ((a[0] != '-' && a[0] != '+') || !a[1]) {
            params = true;
            break;
        }
        bool on = a[0] == '-';
        for (const char* c = a + 1; *c; ++c) {
            if (*c == 'o') { // -o NAME, also with others: set -euo pipefail
                if (i + 1 >= argc) {
                    builtins_set_print_options(shell, !on);
                    continue;
                }
                const char* name = argv[++i].value;
                if (!builtins_set_option(shell, name, on)) {
                    tty_fprintln(stderr, "ncsh: set: %s: invalid option name", name);
                    return 2;
                }
                continue;
            }
            if (!builtins_set_letter(shell, *c, on)) {
                tty_fprintln(stderr, "ncsh: set: %c%c: invalid option", a[0], *c);
                return 2;
            }
        }
        ++i;
    }
    if (!params) {
        return EXIT_SUCCESS;
    }

    size_t count = argc > i ? argc - i : 0;
    // one block for the list and the text it points to. Freed by the next set --, or when the function it ran in returns
    Str* new_params = NULL;
    if (count) {
        size_t text_len = 0;
        for (size_t k = 0; k < count; ++k) {
            text_len += argv[i + k].length;
        }
        new_params = heap_malloc__(1, count * sizeof(Str) + text_len);
        char* text = (char*)(new_params + count);
        for (size_t k = 0; k < count; ++k) {
            memcpy(text, argv[i + k].value, argv[i + k].length - 1);
            new_params[k] = (Str){.value = text, .length = argv[i + k].length};
            text += argv[i + k].length;
        }
    }
    free(shell->params_owned);
    shell->params_owned = new_params;
    shell->params = new_params;
    shell->params_count = count;
    shell->params_set = true;
    return EXIT_SUCCESS;
}

/* builtins_shift
 * shift [N]: drop the first N positional parameters (1 by default). Status 1 when there aren't N.
 */
[[nodiscard]]
static int builtins_shift(Str* restrict argv, size_t argc, Shell* restrict shell)
{
    size_t n = 1;
    if (argc > 1) {
        if (!estrisnum(argv[1]) || argv[1].value[0] == '-') {
            tty_fprintln(stderr, "ncsh: shift: %s: numeric argument required", argv[1].value);
            return 2;
        }
        n = (size_t)strtoul(argv[1].value, NULL, 10);
    }
    if (n > shell->params_count) {
        if (shell->shopt[SHOPT_SHIFT_VERBOSE]) {
            tty_fprintln(stderr, "ncsh: shift: %zu: shift count out of range", n);
        }
        return EXIT_FAILURE;
    }
    shell->params += n;
    shell->params_count -= n;
    return EXIT_SUCCESS;
}

#define BUILTINS_INTERACTIVE_ONLY_MESSAGE "ncsh: %s: only available in interactive mode"

static const char* builtins_extra[] = {Z, NCSH_HISTORY, NCSH_ALIAS, "set", "shift", NCSH_UNSET};

const char* builtins_name(size_t i)
{
    constexpr size_t extra_count = sizeof(builtins_extra) / sizeof(builtins_extra[0]);
    if (i < extra_count) {
        return builtins_extra[i];
    }
    return i - extra_count < builtins_count ? builtins[i - extra_count].str.value : NULL;
}

bool builtins_is(Str name)
{
    if (!name.value) {
        return false;
    }
    if (builtins_is_exit(name)) {
        return !(builtins_disabled_state & BF_EXIT);
    }
    for (size_t i = 0; i < sizeof(builtins_extra) / sizeof(builtins_extra[0]); ++i) {
        if (!strcmp(name.value, builtins_extra[i])) {
            if ((i == 1 && builtins_disabled_state & BF_HISTORY) || (i == 2 && builtins_disabled_state & BF_ALIAS) ||
                (i == 5 && builtins_disabled_state & BF_UNSET)) {
                return false;
            }
            return true;
        }
    }
    for (size_t i = 0; i < builtins_count; ++i) {
        if (estrcmp(name, builtins[i].str)) {
            return !(builtins_disabled_state & builtins[i].flag);
        }
    }
    return false;
}

bool builtins_run(Str* restrict argv, size_t argc, Shell* restrict shell, Arena* restrict scratch,
                  int* restrict status)
{
    assert(argv); assert(argc); assert(status);
    if (!builtins_is(argv[0])) {
        return false;
    }

    if (builtins_is_exit(argv[0])) {
        if (jobs_warn_stopped(shell)) {
            *status = EXIT_FAILURE;
            return true;
        }
        *status = builtins_exit_status(argv, argc, shell);
        shell->status = *status;
        shell->exit_requested = true;
        return true;
    }

    if (estrcmp(argv[0], Str_Lit(Z))) {
        if (!shell->interactive) { // the z database is only loaded in interactive mode
            tty_fprintln(stderr, BUILTINS_INTERACTIVE_ONLY_MESSAGE, argv[0].value);
            *status = EXIT_FAILURE;
            return true;
        }
        char old[PATH_MAX];
        bool has_old = getcwd(old, sizeof(old)) != NULL;
        *status = builtins_z(&shell->z_db, argv, &shell->arena, scratch);
        if (has_old) {
            cwd_changed(old);
        }
        return true;
    }

    if (estrcmp(argv[0], Str_Lit(NCSH_HISTORY))) {
        if (!shell->interactive) { // history is only loaded in interactive mode
            tty_fprintln(stderr, BUILTINS_INTERACTIVE_ONLY_MESSAGE, argv[0].value);
            *status = EXIT_FAILURE;
            return true;
        }
        *status = builtins_history(argv);
        return true;
    }

    if (estrcmp(argv[0], Str_Lit(NCSH_ALIAS))) {
        *status = builtins_alias(argv, scratch);
        return true;
    }

    if (estrcmp(argv[0], Str_Lit("set"))) {
        *status = builtins_set(argv, argc, shell);
        return true;
    }

    if (estrcmp(argv[0], Str_Lit("shift"))) {
        *status = builtins_shift(argv, argc, shell);
        return true;
    }

    if (estrcmp(argv[0], Str_Lit(NCSH_UNSET))) {
        *status = builtins_unset(argv, shell, scratch);
        return true;
    }

    if (estrcmp(argv[0], Str_Lit(NCSH_ECHO))) {
        *status = builtins_echo(argv, shell->shopt[SHOPT_XPG_ECHO], scratch);
        return true;
    }

    for (size_t i = 0; i < builtins_count; ++i) {
        if (estrcmp(argv[0], builtins[i].str)) {
            *status = (*builtins[i].func)(argv);
            return true;
        }
    }
    return false;
}
