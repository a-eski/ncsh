/* Copyright ncsh (C) by Alex Eski 2027 */
/* options.c: the shell's command line, see options.h */

#define _POSIX_C_SOURCE 200809L

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "conf.h"
#include "defines.h"
#include "interpreter/builtins.h"
#include "options.h"
#include "ttyio/ttyio.h"

/* options_usage
 * Usage for the command-line options.
 */
static void options_usage(FILE* restrict out)
{
    tty_fprint(out,
          "usage: ncsh                      start an interactive shell (when stdin is a terminal)\n"
          "       ncsh -c COMMANDS [NAME [ARGS...]]   run COMMANDS\n"
          "       ncsh FILE [ARGS...]       run the script FILE\n"
          "       ncsh [-s [ARGS...]] < FILE          run the script read from stdin\n"
          "       ncsh --version | --help\n"
          "options: -i             interactive, also with something to run: read ncshrc\n"
          "         -l, --login    login shell: read /etc/profile and ~/.profile\n"
          "         --norc, --noprofile   don't read them\n"
          "         -aefuxC, -o NAME      like set, + turns an option off\n");
}

/* options_letters
 * The letters of one option argument, like -euo or +x. i is its index, moved to the argument of an o.
 * Returns: false when one isn't valid (printed).
 */
[[nodiscard]]
static bool options_letters(int argc, char** restrict argv, int* restrict i, Options* restrict options,
                            bool* restrict has_command, bool* restrict from_stdin, Shell* restrict shell)
{
    const char* arg = argv[*i];
    bool on = arg[0] == '-';
    for (const char* c = arg + 1; *c; ++c) {
        if (on && *c == 'c') {
            *has_command = true;
        }
        else if (on && *c == 's') {
            *from_stdin = true;
        }
        else if (on && *c == 'i') {
            options->interactive = true;
        }
        else if (on && *c == 'l') {
            options->login = true;
        }
        else if (*c == 'o' && *i + 1 < argc) {
            Str option = Str_Get(argv[*i + 1]);
            ++*i;
            if (!builtins_set_option(shell, option, on)) {
                tty_fprint(stderr, "ncsh: %s: invalid option name\n", option.value);
                return false;
            }
        }
        else if (!builtins_set_letter(shell, *c, on)) {
            tty_fprint(stderr, "ncsh: %c%c: invalid option\n", arg[0], *c);
            options_usage(stderr);
            return false;
        }
    }
    return true;
}

int options_parse(int argc, char** restrict argv, Options* restrict options, Shell* restrict shell)
{
    *options = (Options){.name = argc ? argv[0] : "ncsh", .login = argc && argv[0][0] == '-'};
    bool has_command = false, from_stdin = false;
    int i = 1;
    for (; i < argc && (argv[i][0] == '-' || argv[i][0] == '+') && argv[i][1]; ++i) {
        const char* arg = argv[i];
        if (!strcmp(arg, "--")) {
            ++i;
            break;
        }
        if (!strcmp(arg, "--version")) {
            tty_print(NCSH " version: " NCSH_VERSION "\n");
            return EXIT_SUCCESS;
        }
        if (!strcmp(arg, "--help") || !strcmp(arg, "-h")) {
            options_usage(stdout);
            return EXIT_SUCCESS;
        }
        if (!strcmp(arg, "--login")) {
            options->login = true;
        }
        else if (!strcmp(arg, "--norc")) {
            options->no_rc = true;
        }
        else if (!strcmp(arg, "--noprofile")) {
            options->no_profile = true;
        }
        else if (!options_letters(argc, argv, &i, options, &has_command, &from_stdin, shell)) {
            return 2;
        }
    }

    // $0 and the positional parameters: ncsh -c CMD NAME ARGS..., ncsh FILE ARGS..., ncsh - ARGS..., ncsh -s ARGS...
    if (has_command) {
        if (i >= argc) {
            tty_fprint(stderr, "ncsh: -c: option requires an argument\n");
            options_usage(stderr);
            return 2;
        }
        options->command = argv[i++];
        if (i < argc) {
            options->name = argv[i++];
        }
    }
    else if (i < argc && !strcmp(argv[i], "-")) {
        ++i;
    }
    else if (i < argc && !from_stdin) {
        options->file = argv[i++];
        options->name = options->file;
    }
    options->params = argv + i;
    options->params_count = (size_t)(argc - i);
    options->interactive |= !options->command && !options->file && isatty(STDIN_FILENO);
    return -1;
}
