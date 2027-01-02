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
#include <stdint.h>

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

/* fields_push
 * Add a word, a Str without a value follows the last one.
 */
static inline void fields_push(Fields* restrict f, Str s, Arena* restrict scratch)
{
    arena_grow(scratch, f->strs, f->count + 1, f->cap);
    f->strs[f->count++] = s;
    f->strs[f->count] = Str_Empty;
}

enum Word_Flags {
    WF_NONE = 0,
    WF_NO_SPLIT = 1 << 0,   // no field splitting or pathname expansion: assignment values, redirection targets
    WF_ASSIGNMENT = 1 << 1, // an assignment's value: a ~ after a : is expanded too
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
Str* word_expand_str(Str word, enum Word_Flags flags, Shell* restrict shell, Arena* restrict scratch);

/* word_expand_heredoc
 * A here-document's body: parameter, command and arithmetic expansion, backslashes escape $ ` \ and newlines.
 * Returns: the body (allocated in scratch), or NULL when expansion failed (the error was printed).
 */
[[nodiscard]]
Str* word_expand_heredoc(Str body, Shell* restrict shell, Arena* restrict scratch);

/* word_expand_pattern
 * Expand word into an fnmatch pattern: quoted characters are escaped so they match themselves (case, [[ == ]]).
 * Returns: the pattern (allocated in scratch), or NULL when expansion failed.
 */
[[nodiscard]]
Str* word_expand_pattern(Str word, Shell* restrict shell, Arena* restrict scratch);

/* word_expand_regex
 * Expand word into an extended regular expression: quoted characters match themselves ([[ =~ ]]).
 * Returns: the expression (allocated in scratch), or NULL when expansion failed.
 */
[[nodiscard]]
Str* word_expand_regex(Str word, Shell* restrict shell, Arena* restrict scratch);

/* word_declaration
 * The declare command that sets the variable named name to v again: declare -p. v is NULL when it's only in the
 * environment. Returns: the text, without a newline (allocated in scratch).
 */
[[nodiscard]]
Str word_declaration(Str name, Var* restrict v, Shell* restrict shell, Arena* restrict scratch);

/* word_is_utf8
 * Whether characters can have more than one byte, in the locale LC_ALL, LC_CTYPE and LANG name.
 */
[[nodiscard]]
bool word_is_utf8(Shell* restrict shell);

/* word_attributes
 * Change value to what the variable named name stores when it's assigned: a number with declare -i, in lower or upper
 * case with -l and -u. Changes nothing for other variables.
 * Returns: false when it isn't a valid expression (the error was printed).
 */
[[nodiscard]]
bool word_attributes(Str name, Str* restrict value, Shell* restrict shell, Arena* restrict scratch);

/* word_arith
 * (( expr )): expand expr like in double quotes ($X, $(cmd)), then evaluate it (arith.h).
 * Returns: false on an error (printed). Otherwise the value is in out.
 */
[[nodiscard]]
bool word_arith(Str expr, Shell* restrict shell, Arena* restrict scratch, int64_t* restrict out);

/* word_braces
 * Brace expansion of the raw word: {a,b}c is ac bc, {1..3} is 1 2 3 (bash). The words are expanded afterwards.
 * Returns: the number of words in out (allocated in scratch), 1 when there's nothing to expand.
 */
[[nodiscard]]
size_t word_braces(Str word, Arena* restrict scratch, Str** restrict out);

/* word_ifs
 * IFS, " \t\n" when it isn't set. Borrowed, like vars_str.
 */
[[nodiscard]]
Str word_ifs(Shell* restrict shell);

/* word_declared_value
 * A value in double quotes, with " \ $ ` escaped, like declare -p shows it.
 */
[[nodiscard]]
Str word_declared_value(const char* restrict v, Arena* restrict scratch);

/* word_needs_expansion
 * Whether s contains anything word_expand would change: quotes, backslashes, $, `, ~, or * ? [.
 */
[[nodiscard]]
bool word_needs_expansion(Str s);
