/* Copyright ncsh (C) by Alex Eski 2024 */
/* builtins.h: shell builtins for ncsh */

#pragma once

#include "../arena.h"
#include "../types.h"

/* builtins_is
 * Whether name is a builtin (that isn't disabled). exec.c has the builtins that need the executor, like break.
 */
[[nodiscard]]
bool builtins_is(Str name);

/* builtins_name
 * Returns: the name of builtin number i, also of a disabled one. NULL when there are fewer.
 */
[[nodiscard]]
const char* builtins_name(size_t i);

/* builtins_run
 * Run argv (argc words, NULL terminated) when argv[0] is a builtin, setting status.
 * Returns: false when it isn't a builtin.
 */
bool builtins_run(Str* restrict argv, size_t argc, Shell* restrict shell, Arena* restrict scratch,
                  int* restrict status);
