/* Copyright ncsh (C) by Alex Eski 2025 */
/* word.h: word expansion, like other shells (POSIX 2.6 Word Expansions)
 * A word from the lexer keeps its quotes, backslashes and $ expressions. When the command runs it's expanded:
 *   1. tilde expansion: ~ and ~user at the start of the word
 *   2. parameter expansion ($X, ${X}, ${X:-w} ...), command substitution ($(cmd), `cmd`), arithmetic ($((1 + 2)))
 *   3. field splitting: results of unquoted expansions are split on IFS
 *   4. pathname expansion: unquoted * ? [ match file names
 *   5. quote removal
 */

#pragma once

#include <stddef.h>

#include "../arena.h"
#include "../eskilib/str.h"
#include "../types.h"

/* Fields
 * The words a word expands to. Unquoted expansions and patterns can expand to any number of words, even none.
 */
typedef struct {
    Str* strs;
    size_t count;
    size_t cap;
} Fields;

enum Word_Flags {
    WF_NONE = 0,
    WF_NO_SPLIT = 1 << 0, // no field splitting or pathname expansion: assignment values, redirection targets
};

/* word_expand
 * Expand word and add the resulting fields to out (allocated in scratch).
 * Returns: false when expansion failed, like ${X:?message} or a bad substitution. The error was printed, and
 * shell->status is the exit status for the failure.
 */
[[nodiscard]]
bool word_expand(Str word, enum Word_Flags flags, Shell* restrict shell, Arena* restrict scratch, Fields* restrict out);

/* word_expand_str
 * Expand word to a single string: no field splitting or pathname expansion.
 * Returns: the string (allocated in scratch), or NULL when expansion failed (the error was printed).
 */
[[nodiscard]]
Str* word_expand_str(Str word, Shell* restrict shell, Arena* restrict scratch);

/* word_needs_expansion
 * Whether s contains anything word_expand would change: quotes, backslashes, $, `, ~, or * ? [.
 */
[[nodiscard]]
bool word_needs_expansion(Str s);
