/* Copyright ncsh (C) by Alex Eski 2026 */
/* scan.h: find where quotes and expansions end in raw text.
 * Used by the lexer, to take $( ) and the others into a word whole, and by word expansion, to find them again in it.
 * Both have to agree, so the rules are only here.
 */

#pragma once

#include <stddef.h>

#include "../eskilib/str.h"

/* Names
 * Of variables and functions: letters, digits and _, not a digit first.
 */
[[nodiscard]]
static inline bool scan_is_name_start(char c)
{
    return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || c == '_';
}

[[nodiscard]]
static inline bool scan_is_name_char(char c)
{
    return scan_is_name_start(c) || (c >= '0' && c <= '9');
}

[[nodiscard]]
static inline bool scan_is_name(Str s)
{
    if (s.length < 2 || !scan_is_name_start(s.value[0])) {
        return false;
    }
    for (size_t i = 1; i + 1 < s.length; ++i) {
        if (!scan_is_name_char(s.value[i])) {
            return false;
        }
    }
    return true;
}

/* All of these take text and its length, and the index of the opening character. They return the index of the closing
 * character, or len when it's missing.
 */

/* scan_single_quote_end
 * 'text': nothing is special in it.
 */
[[nodiscard]]
size_t scan_single_quote_end(const char* restrict s, size_t len, size_t i);

/* scan_ansi_quote_end
 * At the ' of $'text': a backslash escapes the next character.
 */
[[nodiscard]]
size_t scan_ansi_quote_end(const char* restrict s, size_t len, size_t i);

/* scan_double_quote_end
 * "text": $( ), ${ } and ` ` in it can have double quotes of their own.
 */
[[nodiscard]]
size_t scan_double_quote_end(const char* restrict s, size_t len, size_t i);

[[nodiscard]]
size_t scan_backtick_end(const char* restrict s, size_t len, size_t i);

/* scan_brace_end
 * At the { of ${ }.
 */
[[nodiscard]]
size_t scan_brace_end(const char* restrict s, size_t len, size_t i);

/* scan_paren_end
 * ( ) in a pattern or an expression: counts parentheses, except quoted ones.
 */
[[nodiscard]]
size_t scan_paren_end(const char* restrict s, size_t len, size_t i);

/* scan_arithmetic_end
 * At the first ( of $(( )). Returns: the index of the last ), len when it isn't arithmetic: $((a); (b)) is a command.
 */
[[nodiscard]]
size_t scan_arithmetic_end(const char* restrict s, size_t len, size_t i);

/* scan_command_end
 * At the ( of $(commands), <(commands) and >(commands). The ) of a case pattern, and quotes and parentheses in comments
 * and here-documents, don't count.
 */
[[nodiscard]]
size_t scan_command_end(const char* restrict s, size_t len, size_t i);

/* scan_substitution_end
 * At the ( after a $: $(( )) or $( ).
 */
[[nodiscard]]
size_t scan_substitution_end(const char* restrict s, size_t len, size_t i);

/* scan_list_end
 * At the ( of NAME=(words): like commands it can have comments, but no case and no here-documents.
 */
[[nodiscard]]
size_t scan_list_end(const char* restrict s, size_t len, size_t i);

/* scan_subscript_end
 * At the [ of NAME[sub]: counts brackets, also quoted ones.
 */
[[nodiscard]]
size_t scan_subscript_end(const char* restrict s, size_t len, size_t i);

/* scan_assignment_eq
 * NAME=, NAME+=, NAME[sub]= and NAME[sub]+=: the name has no quotes, so the = comes before any of them.
 * Returns: the index of the =, len when s doesn't start like an assignment.
 */
[[nodiscard]]
size_t scan_assignment_eq(const char* restrict s, size_t len);

[[nodiscard]]
static inline bool scan_is_assignment(Str s)
{
    size_t len = s.length ? s.length - 1 : 0;
    return scan_assignment_eq(s.value, len) < len;
}
