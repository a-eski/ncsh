/* Copyright ncsh (C) by Alex Eski 2027 */
/* shopt.c: the options of bash's shopt. See shopt.h. */

#define _POSIX_C_SOURCE 200809L

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "../ttyio/ttyio.h"
#include "builtins.h"
#include "lex.h"
#include "shopt.h"

/* Shopt_Kind
 * What an option that's set to something else than its default does in ncsh.
 */
enum Shopt_Kind : uint8_t {
    SK_WORKS,
    SK_IGNORED,     // accepted: it's about bash's own line editor, history or messages
    SK_UNSUPPORTED, // an error: a script that sets it would do something else than in bash
    SK_READONLY,
};

static const struct {
    Str name;
    bool on; // the default
    enum Shopt_Kind kind;
} shopt_options[SHOPT_COUNT] = {
#define X(id, name, on, kind) [SHOPT_##id] = {Str_Init(name), on, kind},
    SHOPTS(X)
#undef X
};

/* shopt_set_names
 * Options of set -o that ncsh doesn't have, and whether what they do is on: shopt -oq posix.
 */
static const struct {
    Str name;
    bool on;
} shopt_set_names[] = {
    {Str_Init("braceexpand"), true}, {Str_Init("emacs"), false},     {Str_Init("errtrace"), false},
    {Str_Init("functrace"), false},  {Str_Init("hashall"), true},    {Str_Init("histexpand"), false},
    {Str_Init("history"), false},    {Str_Init("ignoreeof"), false}, {Str_Init("interactive-comments"), true},
    {Str_Init("keyword"), false},    {Str_Init("monitor"), false},   {Str_Init("noexec"), false},
    {Str_Init("nolog"), false},      {Str_Init("notify"), false},    {Str_Init("onecmd"), false},
    {Str_Init("physical"), false},   {Str_Init("posix"), false},     {Str_Init("privileged"), false},
    {Str_Init("verbose"), false},    {Str_Init("vi"), false},
};

void shopt_init(Shell* restrict shell, bool login)
{
    for (size_t i = 0; i < SHOPT_COUNT; ++i) {
        shell->shopt[i] = shopt_options[i].on;
    }
    shell->shopt[SHOPT_EXPAND_ALIASES] = shell->interactive;
    shell->shopt[SHOPT_LOGIN_SHELL] = login;
    lex_extglob = false;
}

static void shopt_print(Str name, bool on, bool as_command, bool set_o)
{
    if (as_command) {
        set_o ? tty_println("set %co %s", on ? '-' : '+', name.value)
              : tty_println("shopt -%c %s", on ? 's' : 'u', name.value);
    }
    else {
        tty_println("%-15s\t%s", name.value, on ? "on" : "off");
    }
}

/* shopt_set_o
 * The value of an option of set -o. Returns: false when there's none with that name.
 */
[[nodiscard]]
static bool shopt_set_o(Shell* restrict shell, Str name, bool* restrict on)
{
    if (builtins_get_option(shell, name, on)) {
        return true;
    }
    for (size_t i = 0; i < sizeof(shopt_set_names) / sizeof(shopt_set_names[0]); ++i) {
        if (estrcmp(name, shopt_set_names[i].name)) {
            *on = estrcmp(name, Str_Lit("monitor")) ? shell->interactive && !shell->no_job_control
                                                    : shopt_set_names[i].on;
            return true;
        }
    }
    return false;
}

int shopt_builtin(Str* restrict argv, size_t argc, Shell* restrict shell)
{
    bool set = false, unset = false, print = false, quiet = false, set_o = false;
    size_t i = 1;
    for (; i < argc && argv[i].value[0] == '-' && argv[i].value[1]; ++i) {
        if (estrcmp(argv[i], Str_Lit("--"))) {
            ++i;
            break;
        }
        for (const char* c = argv[i].value + 1; *c; ++c) {
            switch (*c) {
            case 's': set = true; break;
            case 'u': unset = true; break;
            case 'p': print = true; break;
            case 'q': quiet = true; break;
            case 'o': set_o = true; break;
            default:
                tty_fprintln(stderr, "ncsh: shopt: -%c: invalid option", *c);
                return 2;
            }
        }
    }
    if (set && unset) {
        tty_fprintln(stderr, "ncsh: shopt: cannot set and unset shell options simultaneously");
        return EXIT_FAILURE;
    }

    if (i >= argc) { // all of them, or with -s and -u those that are on or off
        if (quiet) {
            return EXIT_SUCCESS;
        }
        for (size_t k = 0; !set_o && k < SHOPT_COUNT; ++k) {
            if ((!set && !unset) || shell->shopt[k] == set) {
                shopt_print(shopt_options[k].name, shell->shopt[k], print, false);
            }
        }
        Str name;
        for (size_t k = 0; set_o && (name = builtins_option_name(k)).value; ++k) {
            bool on = false;
            (void)builtins_get_option(shell, name, &on);
            if ((!set && !unset) || on == set) {
                shopt_print(name, on, print, true);
            }
        }
        return EXIT_SUCCESS;
    }

    int status = EXIT_SUCCESS;
    for (; i < argc; ++i) {
        Str name = argv[i];
        size_t k = 0;
        bool on = false;
        bool known;
        if (set_o) {
            known = shopt_set_o(shell, name, &on);
        }
        else {
            while (k < SHOPT_COUNT && !estrcmp(name, shopt_options[k].name)) {
                ++k;
            }
            known = k < SHOPT_COUNT;
            on = known && shell->shopt[k];
        }
        if (!known) {
            tty_fprintln(stderr, "ncsh: shopt: %s: invalid %s name", name.value, set_o ? "option" : "shell option");
            status = EXIT_FAILURE;
            continue;
        }

        if (!set && !unset) {
            if (!quiet) {
                shopt_print(name, on, print, set_o);
            }
            status = on ? status : EXIT_FAILURE;
            continue;
        }
        if (on == set) {
            continue;
        }
        if (set_o ? !builtins_set_option(shell, name, set) : shopt_options[k].kind == SK_UNSUPPORTED) {
            tty_fprintln(stderr, "ncsh: shopt: %s: not supported", name.value);
            status = EXIT_FAILURE;
            continue;
        }
        if (!set_o && shopt_options[k].kind != SK_READONLY) {
            shell->shopt[k] = set;
            lex_extglob = shell->shopt[SHOPT_EXTGLOB];
        }
    }
    fflush(stdout);
    return status;
}
