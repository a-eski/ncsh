/* Copyright ncsh (C) by Alex Eski 2027 */
/* noninteractive.h: run a script, stdin or -c COMMANDS */

#pragma once

#include "interpreter/script.h"
#include "options.h"
#include "types.h"

/* script_run
 * Run a script command by command, like the interactive loop but reading from source.
 * A syntax error stops the script, like other shells.
 * Returns: exit status, the status of the last command or of exit.
 */
[[nodiscard]]
int script_run(Script* restrict script, const char* restrict name, Shell* restrict shell);

/* source_open
 * What the shell runs when it isn't used at a terminal: -c COMMANDS, a file, or stdin. buffer is the file's text, the
 * caller frees it.
 * Returns: 0, or the exit status when the file can't be read (printed).
 */
[[nodiscard]]
int source_open(const Options* restrict options, Script* restrict script, char** restrict buffer);

/* noninteractive_init
 * The shell for a script: no job control, history, z, or rc file, like other shells.
 */
[[nodiscard]]
bool noninteractive_init(Shell* restrict shell, const Options* restrict options, char** restrict envp);
