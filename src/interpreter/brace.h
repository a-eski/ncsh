/* Copyright ncsh (C) by Alex Eski 2027 */
/* brace.h: brace expansion */

#pragma once

#include <stddef.h>

#include "../arena.h"
#include "../eskilib/str.h"

/* brace_expand
 * Brace expansion of the raw word: {a,b}c is ac bc, {1..3} is 1 2 3 (bash). The words are expanded afterwards.
 * Returns: the number of words in out (allocated in scratch), 1 when there's nothing to expand.
 */
[[nodiscard]]
size_t brace_expand(Str word, Arena* restrict scratch, Str** restrict out);
