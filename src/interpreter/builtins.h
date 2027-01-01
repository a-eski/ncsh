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

/* builtins_cd_dir
 * cd dir, for the builtins that change the directory. Returns: the exit status.
 */
[[nodiscard]]
int builtins_cd_dir(const char* restrict dir);

/* builtins_option_name, builtins_get_option
 * The name of option number i of set -o, NULL when there are fewer. Whether the option with a name is on.
 * Returns: false when there's no such option.
 */
[[nodiscard]]
const char* builtins_option_name(size_t i);

[[nodiscard]]
bool builtins_get_option(Shell* restrict shell, const char* restrict name, bool* restrict on);

/* builtins_set_option, builtins_set_letter
 * set -o NAME and set -e, or the opposite when on is false. Also for the shell's own options (ncsh -eo pipefail).
 * Returns: false when there's no such option.
 */
[[nodiscard]]
bool builtins_set_option(Shell* restrict shell, const char* restrict name, bool on);

[[nodiscard]]
bool builtins_set_letter(Shell* restrict shell, char letter, bool on);
