/* Copyright ncsh (C) by Alex Eski 2027 */
/* ps1.h: the escapes of bash's prompts, like \w and \$ */

#pragma once

#include "../arena.h"
#include "../eskilib/str.h"
#include "../types.h"

/* ps1_expand
 * text as a prompt: PS1, PS2, and ${x@P}. First its escapes, then $ expansions when promptvars is set (the default).
 * \[ and \] are left out: the line editor knows the width of color codes.
 * Returns: the prompt (allocated in scratch).
 */
[[nodiscard]]
Str ps1_expand(Str text, Shell* restrict shell, Arena* restrict scratch);
