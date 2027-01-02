/* Copyright ncsh (C) by Alex Eski 2026 */
/* scan.c: find where quotes and expansions end in raw text, see scan.h */

#include <stdint.h>
#include <string.h>

#include "scan.h"

/* Expansions in expansions are scanned recursively. Text nested deeper than this is taken as unterminated. */
#define SCAN_MAX_DEPTH 500

static int scan_depth;

size_t scan_single_quote_end(const char* restrict s, size_t len, size_t i)
{
    for (++i; i < len && s[i] != '\''; ++i)
        ;
    return i;
}

/* scan_escaped_end
 * Up to close, a backslash escapes the next character.
 */
[[nodiscard]]
static size_t scan_escaped_end(const char* restrict s, size_t len, size_t i, char close)
{
    for (++i; i < len && s[i] != close; ++i) {
        if (s[i] == '\\') {
            ++i;
        }
    }
    return i < len ? i : len;
}

size_t scan_ansi_quote_end(const char* restrict s, size_t len, size_t i)
{
    return scan_escaped_end(s, len, i, '\'');
}

size_t scan_backtick_end(const char* restrict s, size_t len, size_t i)
{
    return scan_escaped_end(s, len, i, '`');
}

/* scan_skip
 * When a quote or an expansion starts at s[i], the index of its last character. Otherwise i. len when it doesn't end.
 */
[[nodiscard]]
static size_t scan_skip(const char* restrict s, size_t len, size_t i, bool in_dq)
{
    switch (s[i]) {
    case '\\':
        return i + 1 < len ? i + 1 : len;
    case '\'':
        return in_dq ? i : scan_single_quote_end(s, len, i);
    case '"':
        return in_dq ? i : scan_double_quote_end(s, len, i);
    case '`':
        return scan_backtick_end(s, len, i);
    case '$':
        if (i + 1 >= len) {
            return i;
        }
        if (s[i + 1] == '(') {
            return scan_substitution_end(s, len, i + 1);
        }
        if (s[i + 1] == '{') {
            return scan_brace_end(s, len, i + 1);
        }
        if (s[i + 1] == '\'' && !in_dq) {
            return scan_ansi_quote_end(s, len, i + 1);
        }
        return i;
    default:
        return i;
    }
}

size_t scan_double_quote_end(const char* restrict s, size_t len, size_t i)
{
    for (++i; i < len && s[i] != '"'; ++i) {
        i = scan_skip(s, len, i, true);
    }
    return i < len ? i : len;
}

/* scan_pair_end
 * Count open and close, except in quotes and expansions.
 */
[[nodiscard]]
static size_t scan_pair_end(const char* restrict s, size_t len, size_t i, char open, char close)
{
    if (scan_depth >= SCAN_MAX_DEPTH) {
        return len;
    }
    ++scan_depth;
    int depth = 0;
    for (; i < len; ++i) {
        if (s[i] == open) {
            ++depth;
        }
        else if (s[i] == close && !--depth) {
            break;
        }
        else {
            i = scan_skip(s, len, i, false);
        }
    }
    --scan_depth;
    return i < len ? i : len;
}

size_t scan_brace_end(const char* restrict s, size_t len, size_t i)
{
    return scan_pair_end(s, len, i, '{', '}');
}

size_t scan_paren_end(const char* restrict s, size_t len, size_t i)
{
    return scan_pair_end(s, len, i, '(', ')');
}

size_t scan_arithmetic_end(const char* restrict s, size_t len, size_t i)
{
    if (i + 1 >= len || s[i + 1] != '(') {
        return len;
    }
    // without looking into the expansions in it: each $(( in them is tried both ways again, that would double the work
    // at every level
    int depth = 0;
    for (++i; i < len; ++i) {
        char c = s[i];
        if (c == '(') {
            ++depth;
        }
        else if (c == ')' && !--depth) {
            return i + 1 < len && s[i + 1] == ')' ? i + 1 : len;
        }
        else if (c == '\\') {
            ++i;
        }
        else if (c == '\'') {
            i = scan_single_quote_end(s, len, i);
        }
        else if (c == '"' || c == '`') {
            i = scan_escaped_end(s, len, i, c);
        }
    }
    return len;
}

size_t scan_substitution_end(const char* restrict s, size_t len, size_t i)
{
    size_t end = scan_arithmetic_end(s, len, i);
    return end < len ? end : scan_command_end(s, len, i);
}

/* Commands */

/* Scan_Context
 * What a ) or a word means: in the parentheses of a subshell, or one of the parts of a case command.
 */
enum Scan_Context : uint8_t {
    SCAN_PARENS,
    SCAN_CASE_WORD,    // after case
    SCAN_CASE_IN,      // after its word
    SCAN_CASE_PATTERN, // after in and ;;
    SCAN_CASE_BODY,    // after the pattern's )
};

#define SCAN_MAX_CONTEXTS 1000
#define SCAN_MAX_HEREDOCS 16

typedef struct {
    const char* s;
    size_t len;
    bool list; // words of an array: no commands, no here-documents

    uint8_t contexts[SCAN_MAX_CONTEXTS];
    size_t count;
    bool command;       // the next word starts a command
    bool pattern_start; // the next word is the first of a case pattern
    bool skip_word;     // the next word is the target of a redirection, or the name after function

    struct {
        size_t start, end; // the delimiter, as it's written
        bool strip_tabs;   // <<-
    } heredocs[SCAN_MAX_HEREDOCS];
    size_t heredocs_count;
} Scan;

[[nodiscard]]
static inline bool scan_ends_word(char c)
{
    return c == ' ' || c == '\t' || c == '\r' || c == '\n' || c == ';' || c == '&' || c == '|' || c == '(' ||
           c == ')' || c == '<' || c == '>';
}

/* scan_word_end
 * At the start of a word. Returns: the index after it, more than len when something in it doesn't end.
 */
[[nodiscard]]
static size_t scan_word_end(const char* restrict s, size_t len, size_t i)
{
    size_t start = i;
    for (; i < len; ++i) {
        if (i + 1 < len && s[i + 1] == '(' && (s[i] == '<' || s[i] == '>')) { // <(commands)
            i = scan_command_end(s, len, i + 1);
        }
        else if (s[i] == '(' && i > start && s[i - 1] == '=') { // NAME=(words)
            i = scan_list_end(s, len, i);
        }
        else if (scan_ends_word(s[i])) {
            return i;
        }
        else {
            i = scan_skip(s, len, i, false);
        }
        if (i >= len) {
            return len + 1;
        }
    }
    return i;
}

/* scan_is_delimiter
 * Whether the line at start is the here-document's delimiter, which can be quoted: <<'EOF'. In $( ) the ) can come
 * right after it. Returns: the index after the delimiter, 0 when it isn't.
 */
[[nodiscard]]
static size_t scan_is_delimiter(Scan* restrict sc, size_t start, size_t line_end, size_t d, size_t d_end)
{
    char quote = 0;
    size_t i = start;
    for (; d < d_end; ++d) {
        char c = sc->s[d];
        if (quote ? c == quote : c == '\'' || c == '"') {
            quote = quote ? 0 : c;
            continue;
        }
        if (c == '\\' && quote != '\'' && d + 1 < d_end) {
            c = sc->s[++d];
        }
        if (i >= line_end || sc->s[i++] != c) {
            return 0;
        }
    }
    return i == line_end || sc->s[i] == ')' ? i : 0;
}

/* scan_heredocs_end
 * After a newline: the here-documents that were started before it. Returns: the index after them, len when one of them
 * doesn't end.
 */
[[nodiscard]]
static size_t scan_heredocs_end(Scan* restrict sc, size_t i)
{
    for (size_t h = 0; h < sc->heredocs_count; ++h) {
        size_t found = 0;
        while (!found) {
            if (i >= sc->len) {
                return sc->len;
            }
            const char* newline = memchr(sc->s + i, '\n', sc->len - i);
            size_t line_end = newline ? (size_t)(newline - sc->s) : sc->len;
            size_t start = i;
            while (sc->heredocs[h].strip_tabs && start < line_end && sc->s[start] == '\t') {
                ++start;
            }
            found = scan_is_delimiter(sc, start, line_end, sc->heredocs[h].start, sc->heredocs[h].end);
            i = found ? found : line_end + 1;
        }
    }
    sc->heredocs_count = 0;
    return i;
}

[[nodiscard]]
static bool scan_word_is(const char* restrict w, size_t n, const char* restrict word)
{
    return strlen(word) == n && !memcmp(w, word, n);
}

/* scan_word
 * What the word w changes about the ones after it. Returns: false when case is nested too deep.
 */
[[nodiscard]]
static bool scan_word(Scan* restrict sc, const char* restrict w, size_t n)
{
    if (sc->list) {
        return true;
    }
    if (sc->skip_word) {
        sc->skip_word = false;
        return true;
    }

    uint8_t* context = &sc->contexts[sc->count - 1];
    switch (*context) {
    case SCAN_CASE_WORD:
        *context = SCAN_CASE_IN;
        return true;
    case SCAN_CASE_IN:
        *context = SCAN_CASE_PATTERN;
        sc->pattern_start = true;
        return true;
    case SCAN_CASE_PATTERN:
        if (sc->pattern_start && scan_word_is(w, n, "esac")) {
            --sc->count;
        }
        sc->pattern_start = false;
        return true;
    default:
        break;
    }

    if (!sc->command) {
        return true;
    }
    if (scan_word_is(w, n, "case")) {
        if (sc->count >= SCAN_MAX_CONTEXTS) {
            return false;
        }
        sc->contexts[sc->count++] = SCAN_CASE_WORD;
        sc->command = false;
        return true;
    }
    if (*context == SCAN_CASE_BODY && scan_word_is(w, n, "esac")) {
        --sc->count;
        sc->command = false;
        return true;
    }
    if (scan_word_is(w, n, "function")) {
        sc->skip_word = true;
        return true;
    }

    // a command still comes after these, and after NAME=value
    static const char* const before_command[] = {"if",    "then", "elif", "else", "while",
                                                 "until", "do",   "{",    "!",    "time"};
    for (size_t k = 0; k < sizeof(before_command) / sizeof(before_command[0]); ++k) {
        if (scan_word_is(w, n, before_command[k])) {
            return true;
        }
    }
    size_t name = 0;
    while (name < n && scan_is_name_char(w[name])) {
        ++name;
    }
    sc->command = name && name < n && (w[name] == '=' || w[name] == '[' || w[name] == '+');
    return true;
}

/* scan_redirection
 * At a < or > that isn't a process substitution. Returns: the index after the operator, and after the delimiter of a
 * here-document.
 */
[[nodiscard]]
static size_t scan_redirection(Scan* restrict sc, size_t i)
{
    const char* s = sc->s;
    size_t len = sc->len;
    bool heredoc = i + 1 < len && s[i] == '<' && s[i + 1] == '<' && !(i + 2 < len && s[i + 2] == '<');
    if (!heredoc || sc->list) {
        for (++i; i < len && (s[i] == '<' || s[i] == '>' || s[i] == '&' || s[i] == '|'); ++i) {
            if (i + 1 < len && s[i + 1] == '(') { // > >(commands)
                break;
            }
        }
        sc->skip_word = !sc->list;
        return i;
    }

    i += 2;
    bool strip_tabs = i < len && s[i] == '-';
    i += strip_tabs;
    while (i < len && (s[i] == ' ' || s[i] == '\t')) {
        ++i;
    }
    size_t end = scan_word_end(s, len, i);
    if (end <= len && end > i && sc->heredocs_count < SCAN_MAX_HEREDOCS) {
        sc->heredocs[sc->heredocs_count].start = i;
        sc->heredocs[sc->heredocs_count].end = end;
        sc->heredocs[sc->heredocs_count++].strip_tabs = strip_tabs;
    }
    return end;
}

[[nodiscard]]
static size_t scan_commands(const char* restrict s, size_t len, size_t i, bool list)
{
    Scan sc; // not initialized as a whole: contexts is large, and only used up to count
    sc.s = s;
    sc.len = len;
    sc.list = list;
    sc.contexts[0] = SCAN_PARENS;
    sc.count = 1;
    sc.command = true;
    sc.pattern_start = false;
    sc.skip_word = false;
    sc.heredocs_count = 0;

    for (++i; i < len;) {
        uint8_t* context = &sc.contexts[sc.count - 1];
        char c = s[i];
        char next = i + 1 < len ? s[i + 1] : 0;
        if (c == ' ' || c == '\t' || c == '\r') {
            ++i;
        }
        else if (c == '\n') {
            i = scan_heredocs_end(&sc, i + 1);
            sc.command = true;
        }
        else if (c == '\\' && next == '\n') {
            i += 2;
        }
        else if (c == '#') {
            const char* newline = memchr(s + i, '\n', len - i);
            i = newline ? (size_t)(newline - s) : len;
        }
        else if (c == ';' && (next == ';' || next == '&') && *context == SCAN_CASE_BODY) { // ;; ;& ;;&
            i += next == ';' && i + 2 < len && s[i + 2] == '&' ? 3 : 2;
            *context = SCAN_CASE_PATTERN;
            sc.pattern_start = true;
        }
        else if (c == '&' && next == '>') {
            i = scan_redirection(&sc, i + 1);
        }
        else if (c == ';' || c == '&' || c == '|') {
            ++i;
            sc.command = true;
        }
        else if ((c == '<' || c == '>') && next != '(') {
            i = scan_redirection(&sc, i);
        }
        else if (c == '(') {
            size_t arithmetic = sc.command && !list ? scan_arithmetic_end(s, len, i) : len;
            if (arithmetic < len) { // ((expr))
                i = arithmetic + 1;
                continue;
            }
            ++i;
            if (*context == SCAN_CASE_PATTERN && sc.pattern_start) { // (pattern)
                continue;
            }
            if (sc.count >= SCAN_MAX_CONTEXTS) {
                return len;
            }
            sc.contexts[sc.count++] = SCAN_PARENS;
            sc.command = true;
        }
        else if (c == ')') {
            if (*context == SCAN_CASE_PATTERN) {
                *context = SCAN_CASE_BODY;
                sc.command = true;
                ++i;
                continue;
            }
            while (sc.contexts[sc.count - 1] != SCAN_PARENS) { // a case without its esac: a syntax error in there
                --sc.count;
            }
            if (!--sc.count) {
                return i;
            }
            sc.command = true; // the { after f()
            ++i;
        }
        else {
            size_t end = scan_word_end(s, len, i);
            if (end > len || !scan_word(&sc, s + i, end - i)) {
                return len;
            }
            i = end;
        }
    }
    return len;
}

[[nodiscard]]
static size_t scan_commands_limited(const char* restrict s, size_t len, size_t i, bool list)
{
    if (scan_depth >= SCAN_MAX_DEPTH) {
        return len;
    }
    ++scan_depth;
    size_t end = scan_commands(s, len, i, list);
    --scan_depth;
    return end;
}

size_t scan_command_end(const char* restrict s, size_t len, size_t i)
{
    return scan_commands_limited(s, len, i, false);
}

size_t scan_list_end(const char* restrict s, size_t len, size_t i)
{
    return scan_commands_limited(s, len, i, true);
}

size_t scan_subscript_end(const char* restrict s, size_t len, size_t i)
{
    int depth = 0;
    for (++i; i < len; ++i) {
        if (s[i] == '[') {
            ++depth;
        }
        else if (s[i] == ']' && !depth--) {
            break;
        }
    }
    return i;
}

size_t scan_assignment_eq(const char* restrict s, size_t len)
{
    if (!len || !scan_is_name_start(s[0])) {
        return len;
    }
    size_t i = 1;
    while (i < len && scan_is_name_char(s[i])) {
        ++i;
    }
    if (i < len && s[i] == '[') {
        i = scan_subscript_end(s, len, i);
        if (i >= len) {
            return len;
        }
        ++i;
    }
    if (i < len && s[i] == '+') {
        ++i;
    }
    return i < len && s[i] == '=' ? i : len;
}
