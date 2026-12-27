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
