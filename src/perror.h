/* Copyright ncsh (C) by Alex Eski 2026 */
/* perror.h: print what failed and why (errno) */

#pragma once

#include <errno.h>
#include <string.h>
#include <unistd.h>

#include "ttyio/ttyio.h"

/* shell_perror
 * tty_perror, but with its color only at a terminal. The color is written to stdout: in a script's output, a file or a
 * $( ) it would be part of the output.
 */
[[maybe_unused]]
static void shell_perror(const char* restrict msg)
{
    if (isatty(STDOUT_FILENO) && isatty(STDERR_FILENO)) {
        tty_perror(msg);
    }
    else {
        tty_fprintln(stderr, "%s: %s", msg, strerror(errno));
    }
}
