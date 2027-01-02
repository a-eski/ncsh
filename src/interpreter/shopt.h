/* Copyright ncsh (C) by Alex Eski 2027 */
/* shopt.h: the options of bash's shopt */

#pragma once

#include "../eskilib/str.h"
#include "../types.h"

/* shopt_init
 * The options' values when the shell starts. After interactive is set.
 */
void shopt_init(Shell* restrict shell, bool login);

/* shopt_builtin
 * shopt [-pqsu] [-o] [NAME]...: list, test, set and unset options.
 */
[[nodiscard]]
int shopt_builtin(Str* restrict argv, size_t argc, Shell* restrict shell);
