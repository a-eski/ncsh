/* Copyright ncsh (C) by Alex Eski 2025 */

#include <assert.h>
#include <glob.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "../debug.h"
#include "../defines.h" // used for macros like NCSH_MAX_INPUT
#include "lex.h"
#include "scan.h"
#include "symbols.h"

bool lex_extglob = false;

[[nodiscard]]
static inline enum Token get_const_type(Str s)
{
    // estrisnum accepts a lone - or +
    return estrisnum(s) && strpbrk(s.value, "0123456789") ? T_NUM : T_CONST;
}


/* ops_2char_str
 * A constant array that contains all shell operations that are 2 characters long, like ">>", "||", "&&".
 * Size of the array is stored as constant expression in ops_2char_len
 * Bytecodes (opcodes) equivalents are stored in the array of enum Ops, ops_2char
 * Only the first 2 characters are compared, the extra byte holds the NUL terminator (gcc 15 errors without it).
 */
static constexpr char ops_2char_str[4][3] = {IF, FI, DO, IN};

static constexpr size_t ops_2char_len = sizeof(ops_2char_str) / sizeof(ops_2char_str[0]);

static constexpr enum Token ops_2char[] = {T_IF, T_FI, T_DO, T_IN};

/* ops_3char_str
 * A constant array that contain all shell operations that are 3 characters long, like "&>>".
 * Size of the array is stored as constant expression in ops_3char_len
 * Bytecodes (opcodes) equivalents are stored in the array of enum Ops, ops_3char
 * Only the first 3 characters are compared, the extra byte holds the NUL terminator (gcc 15 errors without it).
 */
static constexpr char ops_3char_str[6][4] = {EQUALS,
                                             LESS_THAN,
                                             LESS_THAN_OR_EQUALS,
                                             GREATER_THAN,
                                             GREATER_THAN_OR_EQUALS,
                                             FOR};

static constexpr size_t ops_3char_len = sizeof(ops_3char_str) / sizeof(ops_3char_str[0]);

static constexpr enum Token ops_3char[] = {T_EQ_A,
                                           T_LT_A,
                                           T_LE_A,
                                           T_GT_A,
                                           T_GE_A,
                                           T_FOR};

[[nodiscard]]
static inline enum Token tok_check_len_one(Str s)
{
    return get_const_type(s);
}

[[nodiscard]]
static inline enum Token tok_check_len_two(Str s)
{
    for (size_t i = 0; i < ops_2char_len; ++i) {
        if (CMP_2(s.value, ops_2char_str[i])) {
            return ops_2char[i];
        }
    }

    return get_const_type(s);
}

[[nodiscard]]
static inline enum Token tok_check_len_three(Str s)
{
    for (size_t i = 0; i < ops_3char_len; ++i) {
        if (CMP_3(s.value, ops_3char_str[i])) {
            return ops_3char[i];
        }
    }

    return get_const_type(s);
}

[[nodiscard]]
static inline enum Token tok_check_len_four(Str s)
{
    switch (s.value[0]) {
    case 't': {
        if (!memcmp(s.value, BOOL_TRUE, sizeof(BOOL_TRUE) - 1))
            return T_TRUE;
        else if (!memcmp(s.value, THEN, sizeof(THEN) - 1))
            return T_THEN;
        break;
    }
    case 'e': {
        if (!memcmp(s.value, ELSE, sizeof(ELSE) - 1))
            return T_ELSE;
        else if (!memcmp(s.value, ELIF, sizeof(ELIF) - 1))
            return T_ELIF;
        break;
    }
    case 'd': {
        if (!memcmp(s.value, DONE, sizeof(DONE) - 1))
            return T_DONE;
        break;
    }
    }
    return get_const_type(s);
}

[[nodiscard]]
static inline enum Token tok_check_len_five(Str s)
{
    switch (s.value[0]) {
    case 'f': {
        if (!memcmp(s.value, BOOL_FALSE, sizeof(BOOL_FALSE) - 1))
            return T_FALSE;
        break;
    }
    case 'w': {
        if (!memcmp(s.value, WHILE, sizeof(WHILE) - 1))
            return T_WHILE;
        break;
    }
    }
    return get_const_type(s);
}

/* tok_get
 * Internal function used to map the inputted line to a bytecode.
 * Returns: a value from enum Ops, the bytecode relevant to the input
 */
[[nodiscard]]
enum Token tok_get(Str s)
{
    assert(s.value);

    switch (s.length - 1) {
    case 0: {
        return T_NONE;
    }

    case 1: {
        return tok_check_len_one(s);
    }

    case 2: {
        return tok_check_len_two(s);
    }

    case 3: {
        return tok_check_len_three(s);
    }

    case 4: {
        return tok_check_len_four(s);
    }

    case 5: {
        return tok_check_len_five(s);
    }

    default: {
        return get_const_type(s);
    }
    }
}

void lexemes_init(Lexemes* restrict lexemes, size_t capacity, Arena* restrict scratch)
{
    assert(lexemes);

    lexemes->ops = arena_malloc(scratch, capacity, uint8_t);
    lexemes->strs = arena_malloc(scratch, capacity, Str);
    lexemes->lines = arena_malloc(scratch, capacity, uint32_t);
    lexemes->count = 0;
    lexemes->too_long = false;
    lexemes->incomplete = false;
    lexemes->heredoc_eof = false;
    lexemes->heredocs = NULL;
    lexemes->heredocs_count = 0;
}

/* Lexer
 * State while lexing one line.
 */
typedef struct {
    Str line;
    size_t pos;
    Lexemes* lexemes;
    size_t capacity;
    Arena* scratch;

    char* word;          // the word being read
    size_t word_len;
    bool word_expands;   // it has quotes, backslashes, $, `, unquoted * ? [, or starts with ~
    bool word_started;   // '' and "" start a word even though they add no characters to it
    size_t word_start;   // where the word starts in line

    size_t line_scanned; // newlines before this position are counted in line_count
    uint32_t line_count;

    bool cmd_pos;        // the next word is in command position: reserved words and assignments are only found there
    bool full;           // more lexemes than capacity

    // [[ x =~ regex ]]: the word after =~ keeps ( ) and | (they're the regex's), up to unquoted whitespace
    bool in_cond;
    bool regex_next;

    // here-documents: the word after << is the delimiter, the body starts on the next line
    enum Token heredoc_op;   // T_DLESS or T_DLESSDASH when the next word is a delimiter
    struct {
        Str delim;
        bool strip_tabs; // <<-
        bool quoted;
    } pending[16];
    size_t pending_count;
} Lexer;

static void lexer_push(Lexer* restrict lx, const char* restrict value, size_t len, enum Token tok)
{
    Lexemes* lexemes = lx->lexemes;
    if (lexemes->count >= lx->capacity) {
        lx->full = true;
        return;
    }

    // the line the lexeme starts on: a word started at word_start, an operator at pos
    size_t start = lx->word_started ? lx->word_start : lx->pos;
    if (start > lx->line.length) {
        start = lx->line.length;
    }
    for (; lx->line_scanned < start; ++lx->line_scanned) {
        lx->line_count += lx->line.value[lx->line_scanned] == '\n';
    }
    lexemes->lines[lexemes->count] = lx->line_count;

    Str* s = &lexemes->strs[lexemes->count];
    s->length = len + 1;
    s->value = arena_malloc(lx->scratch, len + 1, char);
    memcpy(s->value, value, len);
    lexemes->ops[lexemes->count] = (uint8_t)tok;
    ++lexemes->count;
}

[[nodiscard]]
static inline bool lex_is_blank(char c)
{
    return c == ' ' || c == '\t' || c == '\r';
}

/* is_operator
 * Characters that end a word when they're not quoted.
 */
[[nodiscard]]
static inline bool lex_is_operator(char c)
{
    return c == PIPE || c == AMP || c == SEMICOLON || c == O_PARAN || c == C_PARAN || c == LT || c == GT;
}

[[nodiscard]]
static inline bool lex_is_name_start(char c)
{
    return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || c == '_';
}

[[nodiscard]]
static inline bool lex_is_name_char(char c)
{
    return lex_is_name_start(c) || (c >= '0' && c <= '9');
}

/* is_assignment
 * NAME=... where NAME is a valid variable name (not quoted, so the = comes before any quote).
 */
[[nodiscard]]
static size_t lex_assignment_eq(const char* restrict word, size_t len);

static bool lex_is_assignment(const char* restrict word, size_t len)
{
    return lex_assignment_eq(word, len) < len;
}

/* lex_assignment_eq
 * NAME=, NAME+=, NAME[sub]= and NAME[sub]+=: the index of the =, len when word doesn't start like an assignment.
 */
[[nodiscard]]
static size_t lex_assignment_eq(const char* restrict word, size_t len)
{
    if (!len || !lex_is_name_start(word[0])) {
        return len;
    }
    size_t i = 1;
    while (i < len && lex_is_name_char(word[i])) {
        ++i;
    }
    if (i < len && word[i] == O_BRACKET) { // a subscript, up to the matching ]
        int depth = 0;
        for (++i; i < len; ++i) {
            if (word[i] == O_BRACKET) {
                ++depth;
            }
            else if (word[i] == C_BRACKET && !depth--) {
                break;
            }
        }
        if (i >= len) {
            return len;
        }
        ++i;
    }
    if (i < len && word[i] == PLUS) {
        ++i;
    }
    return i < len && word[i] == EQ ? i : len;
}

[[nodiscard]]
static bool lex_is_reserved(enum Token tok)
{
    switch (tok) {
    case T_IF:
    case T_FI:
    case T_THEN:
    case T_ELSE:
    case T_ELIF:
    case T_DO:
    case T_FOR:
    case T_WHILE:
    case T_DONE:
    case T_IN:
        return true;
    default:
        return false;
    }
}

static inline void word_add(Lexer* restrict lx, char c)
{
    if (!lx->word_started) {
        lx->word_start = lx->pos;
    }
    lx->word[lx->word_len++] = c;
    lx->word_started = true;
}

/* scan_single_quote
 * At a ' : add everything up to and including the closing ' to the word (or to the end, an unterminated quote).
 */
static void scan_single_quote(Lexer* restrict lx)
{
    word_add(lx, lx->line.value[lx->pos++]);
    while (lx->pos < lx->line.length) {
        char c = lx->line.value[lx->pos++];
        word_add(lx, c);
        if (c == SINGLE_QUOTE) {
            return;
        }
    }
    lx->lexemes->incomplete = true;
}

static void scan_dollar(Lexer* restrict lx, bool in_dq);

/* scan_ansi_quote
 * At the ' of $'...' : like a single quote, but a backslash escapes the next character (\' doesn't end it).
 */
static void scan_ansi_quote(Lexer* restrict lx)
{
    word_add(lx, lx->line.value[lx->pos++]);
    while (lx->pos < lx->line.length) {
        char c = lx->line.value[lx->pos++];
        word_add(lx, c);
        if (c == '\\' && lx->pos < lx->line.length) {
            word_add(lx, lx->line.value[lx->pos++]);
        }
        else if (c == SINGLE_QUOTE) {
            return;
        }
    }
    lx->lexemes->incomplete = true;
}

/* scan_backtick
 * At a ` : add everything up to and including the closing ` to the word, backslashes escape the next character.
 */
static void scan_backtick(Lexer* restrict lx)
{
    word_add(lx, lx->line.value[lx->pos++]);
    while (lx->pos < lx->line.length) {
        char c = lx->line.value[lx->pos++];
        word_add(lx, c);
        if (c == '\\' && lx->pos < lx->line.length) {
            word_add(lx, lx->line.value[lx->pos++]);
        }
        else if (c == BACKTICK_QUOTE) {
            return;
        }
    }
    lx->lexemes->incomplete = true;
}

/* scan_double_quote
 * At a " : add everything up to and including the closing " to the word.
 * $( ), ${ } and ` ` inside can contain " of their own.
 */
static void scan_double_quote(Lexer* restrict lx)
{
    word_add(lx, lx->line.value[lx->pos++]);
    while (lx->pos < lx->line.length) {
        char c = lx->line.value[lx->pos];
        if (c == '\\') {
            word_add(lx, c);
            ++lx->pos;
            if (lx->pos < lx->line.length) {
                word_add(lx, lx->line.value[lx->pos++]);
            }
        }
        else if (c == DOLLAR) {
            scan_dollar(lx, true);
        }
        else if (c == BACKTICK_QUOTE) {
            scan_backtick(lx);
        }
        else {
            word_add(lx, c);
            ++lx->pos;
            if (c == DOUBLE_QUOTE) {
                return;
            }
        }
    }
    lx->lexemes->incomplete = true;
}

/* word_add_expansion
 * Add an expansion to the word whole, up to its closing character at end. It's missing when end isn't in the line.
 */
static void word_add_expansion(Lexer* restrict lx, size_t end)
{
    if (end >= lx->line.length) {
        lx->lexemes->incomplete = true;
        end = lx->line.length - 1;
    }
    while (lx->pos <= end) {
        word_add(lx, lx->line.value[lx->pos]);
        ++lx->pos;
    }
}

/* scan_dollar
 * At a $ : $( ... ), $(( ... )) and ${ ... } are added to the word whole, they can contain blanks and operators.
 * So is $'...', except inside double quotes.
 */
static void scan_dollar(Lexer* restrict lx, bool in_dq)
{
    word_add(lx, lx->line.value[lx->pos++]);
    lx->word_expands = true;
    if (lx->pos >= lx->line.length) {
        return;
    }

    char c = lx->line.value[lx->pos];
    if (c == O_PARAN) {
        word_add_expansion(lx, scan_substitution_end(lx->line.value, lx->line.length, lx->pos));
    }
    else if (c == '{') {
        word_add_expansion(lx, scan_brace_end(lx->line.value, lx->line.length, lx->pos));
    }
    else if (c == SINGLE_QUOTE && !in_dq) {
        scan_ansi_quote(lx);
    }
}

/* lex_heredoc_delim
 * The word after << : remember the delimiter (quotes removed) until the end of the line, where the body starts.
 */
static void lex_heredoc_delim(Lexer* restrict lx, const char* restrict w, size_t len)
{
    bool strip_tabs = lx->heredoc_op == T_DLESSDASH;
    lx->heredoc_op = T_NONE;
    if (lx->pending_count >= sizeof(lx->pending) / sizeof(lx->pending[0])) {
        return;
    }

    char* d = arena_malloc(lx->scratch, len + 1, char);
    size_t n = 0;
    bool quoted = false;
    char quote = 0;
    for (size_t i = 0; i < len; ++i) {
        char c = w[i];
        if (quote) {
            if (c == quote) {
                quote = 0;
                continue;
            }
            if (c == '\\' && quote == DOUBLE_QUOTE && i + 1 < len) {
                c = w[++i];
            }
            d[n++] = c;
            continue;
        }
        if (c == SINGLE_QUOTE || c == DOUBLE_QUOTE) {
            quote = c;
            quoted = true;
            continue;
        }
        if (c == '\\' && i + 1 < len) {
            quoted = true;
            c = w[++i];
        }
        d[n++] = c;
    }
    d[n] = 0;
    lx->pending[lx->pending_count].delim = (Str){.value = d, .length = n + 1};
    lx->pending[lx->pending_count].strip_tabs = strip_tabs;
    lx->pending[lx->pending_count].quoted = quoted;
    ++lx->pending_count;
}

/* lex_heredoc_bodies
 * At the start of the line after one with << : read each pending here-document's lines up to its delimiter.
 */
static void lex_heredoc_bodies(Lexer* restrict lx)
{
    Lexemes* lexemes = lx->lexemes;
    const char* line = lx->line.value;
    size_t end = lx->line.length;
    for (size_t h = 0; h < lx->pending_count; ++h) {
        char* body = arena_malloc(lx->scratch, end - lx->pos + 1, char);
        size_t n = 0;
        bool found = false;
        while (lx->pos < end) {
            size_t start = lx->pos;
            const char* newline = memchr(line + start, '\n', end - start);
            size_t line_end = newline ? (size_t)(newline - line) : end;
            lx->pos = newline ? line_end + 1 : end;
            if (lx->pending[h].strip_tabs) {
                while (start < line_end && line[start] == '\t') {
                    ++start;
                }
            }
            Str delim = lx->pending[h].delim;
            if (line_end - start == delim.length - 1 && !memcmp(line + start, delim.value, delim.length - 1)) {
                found = true;
                break;
            }
            memcpy(body + n, line + start, line_end - start);
            n += line_end - start;
            body[n++] = '\n';
        }
        body[n] = 0;
        if (!found) {
            lexemes->heredoc_eof = true;
        }

        if (lexemes->heredocs_count % 8 == 0) {
            Heredoc* grown = arena_malloc(lx->scratch, lexemes->heredocs_count + 8, Heredoc);
            if (lexemes->heredocs_count) {
                memcpy(grown, lexemes->heredocs, lexemes->heredocs_count * sizeof(Heredoc));
            }
            lexemes->heredocs = grown;
        }
        lexemes->heredocs[lexemes->heredocs_count++] =
            (Heredoc){.body = {.value = body, .length = n + 1}, .quoted = lx->pending[h].quoted};
    }
    lx->pending_count = 0;
}

/* word_end
 * Add the word being read as a lexeme, if there is one.
 */
static void word_end(Lexer* restrict lx)
{
    if (!lx->word_started) {
        return;
    }

    char* w = lx->word;
    size_t len = lx->word_len;
    enum Token tok;

    if (lx->heredoc_op) {
        lex_heredoc_delim(lx, w, len);
    }
    if (len == 2 && w[0] == '[' && w[1] == '[' && lx->cmd_pos) {
        lx->in_cond = true;
    }
    else if (len == 2 && w[0] == ']' && w[1] == ']') {
        lx->in_cond = false;
    }
    else if (lx->in_cond && len == 2 && w[0] == '=' && w[1] == '~') {
        lx->regex_next = true;
    }

    if (lx->cmd_pos && lex_is_assignment(w, len)) {
        tok = T_ASSIGNMENT;
    }
    else if (lx->word_expands) {
        tok = T_WORD;
    }
    else {
        w[len] = 0;
        tok = tok_get((Str){.value = w, .length = len + 1});
        if (lex_is_reserved(tok)) {
            Lexemes* lexemes = lx->lexemes;
            bool after_for_name = lexemes->count >= 2 && lexemes->ops[lexemes->count - 2] == T_FOR;
            if (tok == T_IN ? !after_for_name : !lx->cmd_pos) {
                tok = T_CONST;
            }
        }
    }

    lexer_push(lx, w, len, tok);

    // what can follow: reserved words that start a list, and assignments, keep command position
    switch (tok) {
    case T_ASSIGNMENT:
    case T_IF:
    case T_THEN:
    case T_ELSE:
    case T_ELIF:
    case T_DO:
    case T_WHILE:
        lx->cmd_pos = true;
        break;
    default:
        lx->cmd_pos = false;
        break;
    }

    lx->word_len = 0;
    lx->word_expands = false;
    lx->word_started = false;
}

/* lex_is_redirection
 * Operators that take a word after them, the target.
 */
[[nodiscard]]
static bool lex_is_redirection(enum Token tok)
{
    switch (tok) {
    case T_GT:
    case T_LT:
    case T_DGREAT:
    case T_DLESS:
    case T_DLESSDASH:
    case T_TLESS:
    case T_GREATAND:
    case T_LESSAND:
    case T_ANDGREAT:
    case T_ANDDGREAT:
    case T_LESSGREAT:
    case T_CLOBBER:
        return true;
    default:
        return false;
    }
}

/* operator_add
 * At an operator character: the longest operator that starts here. Returns: its length.
 */
static size_t operator_add(Lexer* restrict lx)
{
    const char* s = lx->line.value + lx->pos;
    size_t rem = lx->line.length - lx->pos;
    static const struct {
        const char* op;
        enum Token tok;
    } ops[] = {
        {"&>>", T_ANDDGREAT}, {"<<<", T_TLESS},  {"<<-", T_DLESSDASH}, {"&&", T_AND_IF},   {"||", T_OR_IF},
        {"|&", T_PIPE_AND},   {";;", T_DSEMI},      {";&", T_SEMI_AND}, {">>", T_DGREAT},  {"<<", T_DLESS},      {">&", T_GREATAND}, {"<&", T_LESSAND},
        {"&>", T_ANDGREAT},   {"<>", T_LESSGREAT}, {">|", T_CLOBBER},  {"|", T_PIPE},      {"&", T_AMP},
        {";", T_SEMIC},       {"(", T_O_PARAN},  {")", T_C_PARAN},     {"<", T_LT},        {">", T_GT},
    };
    enum Token tok = T_NONE;
    size_t n = 0;
    for (size_t i = 0; i < sizeof(ops) / sizeof(ops[0]); ++i) {
        size_t len = strlen(ops[i].op);
        if (len <= rem && !memcmp(s, ops[i].op, len)) {
            tok = ops[i].tok;
            n = len;
            break;
        }
    }

    // 2>file: digits right before < or > are the file descriptor
    bool io_number = false;
    if (lx->word_started && !lx->word_expands && lx->word_len && lx->word_len <= 4 && (s[0] == LT || s[0] == GT)) {
        io_number = true;
        for (size_t i = 0; i < lx->word_len; ++i) {
            if (lx->word[i] < '0' || lx->word[i] > '9') {
                io_number = false;
            }
        }
    }
    // {name}>file: the file descriptor is stored in the variable
    bool io_name = lx->word_started && !lx->word_expands && lx->word_len > 2 && (s[0] == LT || s[0] == GT) &&
                   lx->word[0] == '{' && lx->word[lx->word_len - 1] == '}' && lex_is_name_start(lx->word[1]);
    for (size_t i = 2; io_name && i < lx->word_len - 1; ++i) {
        io_name = lex_is_name_char(lx->word[i]);
    }
    if (io_number || io_name) {
        lexer_push(lx, lx->word, lx->word_len, io_number ? T_IO_NUMBER : T_IO_NAME);
        lx->word_len = 0;
        lx->word_started = false;
    }
    else {
        word_end(lx);
    }

    lexer_push(lx, s, n, tok);
    if (tok == T_DLESS || tok == T_DLESSDASH) {
        lx->heredoc_op = tok;
    }
    // a command can start after these
    lx->cmd_pos = !lex_is_redirection(tok) && tok != T_C_PARAN;
    return n;
}

/* scan_arith
 * At (( : the text up to the matching )) is one lexeme, the expression.
 * Returns: false when there's no matching )), then it isn't arithmetic.
 */
[[nodiscard]]
static bool scan_arith(Lexer* restrict lx)
{
    const char* line = lx->line.value;
    size_t len = lx->line.length;
    size_t start = lx->pos + 2;
    int depth = 0;
    for (size_t i = start; i < len; ++i) {
        char c = line[i];
        if (c == '\\') {
            ++i;
        }
        else if (c == SINGLE_QUOTE || c == DOUBLE_QUOTE || c == BACKTICK_QUOTE) {
            char quote = c;
            for (++i; i < len && line[i] != quote; ++i) {
                if (line[i] == '\\' && quote != SINGLE_QUOTE) {
                    ++i;
                }
            }
        }
        else if (c == O_PARAN) {
            ++depth;
        }
        else if (c == C_PARAN) {
            if (depth == 0) {
                if (i + 1 >= len || line[i + 1] != C_PARAN) {
                    return false;
                }
                lexer_push(lx, line + start, i - start, T_ARITH);
                lx->pos = i + 2;
                lx->cmd_pos = true; // for (( ... )) do
                return true;
            }
            --depth;
        }
    }
    return false;
}

/* lex_is_ext_pattern
 * At a character before a (: whether they start an extended pattern, like @(a|b).
 */
[[nodiscard]]
static bool lex_is_ext_pattern(Lexer* restrict lx)
{
    const char* s = lx->line.value + lx->pos;
    if (lx->pos + 1 >= lx->line.length || s[1] != O_PARAN || !strchr("@?*+!", s[0])) {
        return false;
    }
    if (lex_extglob) {
        return true;
    }
    if (!lx->in_cond || !lx->lexemes->count) {
        return false;
    }
    const char* before = lx->lexemes->strs[lx->lexemes->count - 1].value;
    return !strcmp(before, "==") || !strcmp(before, "!=") || !strcmp(before, "=");
}

/* lex
 * Splits the line into words and operators.
 */
void lex(Str line, Lexemes* lexemes, Arena* restrict scratch)
{
    if (!lexemes) {
        return;
    }
    assert(line.value); assert(scratch);
    if (!line.value || !*line.value || line.length < 2) {
        lexemes_init(lexemes, LEXER_TOKENS_LIMIT, scratch);
        return;
    }
    if (line.length > LEX_MAX_INPUT) {
        lexemes_init(lexemes, LEXER_TOKENS_LIMIT, scratch);
        lexemes->too_long = true;
        return;
    }

    estrtrim(&line);

    debug_lexer_input(line);

    // every character adds at most one lexeme, plus the last word
    size_t capacity = line.length + 4 > LEXER_TOKENS_LIMIT ? line.length + 4 : LEXER_TOKENS_LIMIT;
    lexemes_init(lexemes, capacity, scratch);

    Lexer lx = {
        .line = line,
        .lexemes = lexemes,
        .capacity = capacity,
        .scratch = scratch,
        .word = arena_malloc(scratch, line.length + 1, char),
        .cmd_pos = true,
    };
    // line.length includes the null terminator
    size_t end = line.length - 1;
    lx.line.length = end;

    while (lx.pos < end && !lx.full) {
        char c = line.value[lx.pos];
        if (!c) {
            break;
        }

        if (c == '\n') {
            word_end(&lx);
            lexer_push(&lx, "\n", 1, T_NEWLINE);
            lx.cmd_pos = true;
            ++lx.pos;
            if (lx.pending_count) {
                lex_heredoc_bodies(&lx);
            }
            continue;
        }

        if (c == '\\' && lx.pos + 1 < end && line.value[lx.pos + 1] == '\n') { // line continuation
            lx.pos += 2;
            if (lx.pos >= end) {
                lexemes->incomplete = true; // the next line continues the command
            }
            continue;
        }

        if (lex_is_blank(c)) {
            word_end(&lx);
            ++lx.pos;
            continue;
        }

        if (lx.regex_next && !lx.word_started) { // the regex after =~
            lx.regex_next = false;
            lx.word_expands = true;
            int depth = 0;
            while (lx.pos < end) {
                char r = line.value[lx.pos];
                if ((r == ' ' || r == '\t' || r == '\n') && depth <= 0) {
                    break;
                }
                if (r == SINGLE_QUOTE) {
                    scan_single_quote(&lx);
                    continue;
                }
                if (r == DOUBLE_QUOTE) {
                    scan_double_quote(&lx);
                    continue;
                }
                if (r == DOLLAR) {
                    scan_dollar(&lx, false);
                    continue;
                }
                if (r == '\\') {
                    word_add(&lx, r);
                    ++lx.pos;
                    if (lx.pos < end) {
                        word_add(&lx, line.value[lx.pos++]);
                    }
                    continue;
                }
                if (r == O_PARAN) {
                    ++depth;
                }
                else if (r == C_PARAN) {
                    --depth;
                }
                word_add(&lx, r);
                ++lx.pos;
            }
            continue;
        }

        // a comment runs to the end of the line: only a # at the start of a word starts one (echo a#b prints a#b)
        if (c == COMMENT && !lx.word_started) {
            while (lx.pos < end && line.value[lx.pos] != '\n') {
                ++lx.pos;
            }
            continue;
        }

        if (lex_is_ext_pattern(&lx)) {
            lx.word_expands = true;
            word_add(&lx, c);
            ++lx.pos;
            word_add_expansion(&lx, scan_paren_end(line.value, end, lx.pos));
            continue;
        }

        if (lex_is_operator(c)) {
            // (( expr )): the arithmetic command, and for ((i = 0; i < 3; i++))
            if (c == O_PARAN && !lx.word_started && lx.pos + 1 < end && line.value[lx.pos + 1] == O_PARAN &&
                scan_arith(&lx)) {
                continue;
            }

            // <(cmd) and >(cmd): process substitution, part of a word like $(cmd) (bash)
            if ((c == LT || c == GT) && lx.pos + 1 < end && line.value[lx.pos + 1] == O_PARAN) {
                lx.word_expands = true;
                word_add_expansion(&lx, scan_command_end(line.value, end, lx.pos + 1));
                continue;
            }

            // NAME=( ... ): an array assignment, the list is part of the word (also after local and declare)
            if (c == O_PARAN && lx.word_started && lx.word_len &&
                lex_assignment_eq(lx.word, lx.word_len) == lx.word_len - 1) {
                lx.word_expands = true;
                word_add_expansion(&lx, scan_list_end(line.value, end, lx.pos));
                continue;
            }

            lx.pos += operator_add(&lx);
            continue;
        }

        switch (c) {
        case SINGLE_QUOTE:
            lx.word_expands = true;
            scan_single_quote(&lx);
            break;
        case DOUBLE_QUOTE:
            lx.word_expands = true;
            scan_double_quote(&lx);
            break;
        case BACKTICK_QUOTE:
            lx.word_expands = true;
            scan_backtick(&lx);
            break;
        case DOLLAR:
            scan_dollar(&lx, false);
            break;
        case '\\':
            lx.word_expands = true;
            word_add(&lx, c);
            ++lx.pos;
            if (lx.pos < end) {
                word_add(&lx, line.value[lx.pos++]);
            }
            else {
                lexemes->incomplete = true; // a backslash at the end: the line continues
            }
            break;
        case STAR:
        case QUESTION:
        case O_BRACKET:
            lx.word_expands = true; // a pattern. [ and [[ on their own are test conditions, word_end checks for them
            word_add(&lx, c);
            ++lx.pos;
            break;
        case TILDE:
            // ~ at the start, or after = and : in a word like an assignment (a=~/x:~/y)
            if (!lx.word_started || (lx.word_len && (lx.word[lx.word_len - 1] == EQ || lx.word[lx.word_len - 1] == ':'))) {
                lx.word_expands = true;
            }
            word_add(&lx, c);
            ++lx.pos;
            break;
        default:
            word_add(&lx, c);
            ++lx.pos;
            break;
        }
    }

    word_end(&lx);
    if (lx.pending_count) { // << on the last line: the body is missing
        lex_heredoc_bodies(&lx);
    }

    if (lx.full) {
        lexemes->count = 0;
        lexemes->too_long = true;
        return;
    }

    debug_lexemes(lexemes);
}
