/* Copyright ncsh (C) by Alex Eski 2025 */
/* printf.h: the printf builtin */

#pragma once

#include "../arena.h"
#include "../types.h"

/* printf_builtin
 * printf [-v VAR] FORMAT [ARGS...], like bash.
 * Returns: 0, 1 when an argument isn't a valid number (printed), 2 for a usage error.
 */
[[nodiscard]]
int printf_builtin(Str* restrict argv, size_t argc, Shell* restrict shell, Arena* restrict scratch);

/* printf_echo_escapes
 * text with its backslash escapes expanded, like echo -e does it, into out. It never gets longer. stop is set at \c, no
 * more is printed after that.
 * Returns: the number of characters, out isn't null terminated and can have NULs in it.
 */
[[nodiscard]]
size_t printf_echo_escapes(char* restrict out, Str text, bool* restrict stop, Arena* restrict scratch);
