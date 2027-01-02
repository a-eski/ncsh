/* Copyright ncsh (C) by Alex Eski 2027 */
/* options.h: the shell's command line */

#pragma once

#include <stddef.h>

#include "types.h"

/* Options
 * The shell's command line.
 */
typedef struct {
    const char* command;  // -c
    const char* file;     // the script
    bool interactive;     // -i, or there's nothing to run and stdin is a terminal
    bool login;           // -l, or the shell's name starts with a - (how login starts it)
    bool no_profile;      // --noprofile
    bool no_rc;           // --norc
    const char* name;     // $0
    char** params;        // $1 ...
    size_t params_count;
} Options;

/* options_parse
 * Returns: -1 to start the shell, otherwise the exit status: after --version and --help, or an error (printed).
 */
[[nodiscard]]
int options_parse(int argc, char** restrict argv, Options* restrict options, Shell* restrict shell);
