/* Copyright ncsh (C) by Alex Eski 2027 */
/* glob.h: pathname expansion and pattern matching, with the options of shopt */

#pragma once

#include "../arena.h"
#include "../eskilib/str.h"
#include "../types.h"

/* glob_flags
 * The flags for fnmatch: extended patterns like @(a|b) with shopt -s extglob. always: also without it, like in [[ ]].
 * text: for case, [[ ]] and ${x/p/r}, where nocasematch applies.
 */
[[nodiscard]]
int glob_flags(Shell* restrict shell, bool always, bool text);

/* glob_expand
 * The files that match pattern, sorted bytewise like bash in the C locale. A \ in pattern makes the next character
 * match itself. Returns: how many, files is allocated in scratch.
 */
[[nodiscard]]
size_t glob_expand(const char* restrict pattern, Shell* restrict shell, Arena* restrict scratch, Str** restrict files);
