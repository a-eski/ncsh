/* Copyright ncsh (C) by Alex Eski 2025 */
/* arith.h: shell arithmetic, $(( )), with the operators and precedence of bash (C operators plus **) */

#pragma once

#include <stddef.h>
#include <stdint.h>

#include "../arena.h"
#include "../types.h"

/* arith_eval
 * Evaluate expr (already expanded: $X and $(cmd) were replaced, quotes removed).
 * Variables can be used by name (X + 1) and assigned (X = 1, X += 2, X++). Unset or empty variables are 0.
 * Numbers can be decimal, hex (0x1f), octal (017), or base#digits (2#101).
 * Returns: false on a syntax error or division by zero, the error was printed. Otherwise the result is in out.
 */
[[nodiscard]]
bool arith_eval(const char* restrict expr, size_t len, Shell* restrict shell, Arena* restrict scratch, int64_t* restrict out);
