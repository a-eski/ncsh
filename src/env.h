/* Copyright ncsh (C) by Alex Eski 2025 */
/* env.h: deal with environment variables and other things related to the environment. */

#pragma once

#include "arena.h"
#include "eskilib/str.h"
#include "types.h"

#define NCSH_PATH_VAL "PATH"
#define NCSH_PATH_VAR "$PATH"

#define NCSH_HOME_VAL "HOME"
#define NCSH_XDG_CONFIG_HOME_VAL "XDG_CONFIG_HOME"
#define NCSH_HOME_VAR "$HOME"

#define NCSH_USER_VAL "USER"
#define NCSH_USER_VAR "$USER"

void env_new(Shell* restrict shell, char** envp, Arena* restrict arena);

/* env_free
 * Free the table, when the shell exits. The text of the values is in the arena given to env_new.
 */
void env_free(Shell* restrict shell);

/* env_get
 * Returns: the value of key, or NULL when it isn't in env.
 */
Str* env_get(Env* env, Str key);

/* env_add_or_get
 * Returns: the value of key. A key that isn't in env is added with an empty value (value is NULL).
 * For the few names the shell needs at startup: use env_get for any other name.
 */
Str* env_add_or_get(Env* env, Str key);

Str* env_home_get(Env* env);
