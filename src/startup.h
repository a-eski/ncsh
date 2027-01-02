/* Copyright ncsh (C) by Alex Eski 2027 */
/* startup.h: what the shell sets up and runs when it starts */

#pragma once

#include "options.h"
#include "types.h"

/* startup_arenas
 * Initialize arenas used for the lifetime of the shell: a permanent arena and a scratch arena.
 * These are address ranges, they take memory only for what's used. The size of scratch limits how much one command can
 * expand to, it's reset for each command. They're not freed: they last until the process ends.
 * Returns: false when there isn't enough memory.
 */
[[nodiscard]]
bool startup_arenas(Shell* restrict shell);

/* startup_file_run
 * Run a file in the shell when it starts: ncshrc, and the profiles of a login shell. An error in it, or exit, doesn't
 * end the shell: it has to be possible to log in and fix the file.
 * rc: it's ncshrc, lines in the older format (PATH+=, ALIAS) still work.
 */
void startup_file_run(Shell* restrict shell, const char* restrict path, bool rc);

/* startup_profiles
 * A login shell sets up the environment: /etc/profile, then ~/.profile. They're for any POSIX shell.
 */
void startup_profiles(Shell* restrict shell, const Options* restrict options);

/* startup_shell
 * What every shell sets when it starts, before the profiles and ncshrc: parameters, options, variables, and functions
 * from the environment.
 */
void startup_shell(Shell* restrict shell, const Options* restrict options);
