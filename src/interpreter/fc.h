/* Copyright ncsh (C) by Alex Eski 2027 */
/* fc.h: bash's fc: list the history, or edit and run commands from it */

#pragma once

#include "../arena.h"
#include "../eskilib/str.h"
#include "../types.h"

/* Runs the text as commands. Returns: the exit status. */
typedef int (*Fc_Run)(void* context, Str text, Arena scratch);

/* fc_builtin
 * fc [-e EDITOR] [-lnr] [FIRST] [LAST]: edit commands from the history and run them, -l lists them.
 * fc -s [OLD=NEW] [COMMAND]: run a command again. FIRST, LAST and COMMAND are a number, how many back as a negative
 * number, or the start of the command.
 */
[[nodiscard]]
int fc_builtin(Str* restrict argv, size_t argc, Shell* restrict shell, Fc_Run run, void* context,
               Arena* restrict scratch);
