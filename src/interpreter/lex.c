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
#include "symbols.h"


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
    lexemes->count = 0;
    lexemes->too_long = false;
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

    bool cmd_pos;        // the next word is in command position: reserved words and assignments are only found there
    bool full;           // more lexemes than capacity
} Lexer;

static void lexer_push(Lexer* restrict lx, const char* restrict value, size_t len, enum Token tok)
{
    Lexemes* lexemes = lx->lexemes;
    if (lexemes->count >= lx->capacity) {
        lx->full = true;
        return;
    }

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
    return c == ' ' || c == '\t' || c == '\n' || c == '\r';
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
static bool lex_is_assignment(const char* restrict word, size_t len)
{
    if (!len || !lex_is_name_start(word[0])) {
        return false;
    }
    for (size_t i = 1; i < len; ++i) {
        if (word[i] == EQ) {
            return true;
        }
        if (!lex_is_name_char(word[i])) {
            return false;
        }
    }
    return false;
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
}

/* scan_nested
 * After $( or ${ : add everything up to and including the matching close character, skipping over quotes.
 */
static void scan_nested(Lexer* restrict lx, char open, char close)
{
    int depth = 1;
    while (lx->pos < lx->line.length) {
        char c = lx->line.value[lx->pos];
        if (c == DOLLAR && lx->pos + 1 < lx->line.length && lx->line.value[lx->pos + 1] == SINGLE_QUOTE) {
            word_add(lx, c);
            ++lx->pos;
            scan_ansi_quote(lx);
            continue;
        }
        switch (c) {
        case SINGLE_QUOTE:
            scan_single_quote(lx);
            continue;
        case DOUBLE_QUOTE:
            scan_double_quote(lx);
            continue;
        case BACKTICK_QUOTE:
            scan_backtick(lx);
            continue;
        case '\\':
            word_add(lx, c);
            ++lx->pos;
            if (lx->pos < lx->line.length) {
                word_add(lx, lx->line.value[lx->pos++]);
            }
            continue;
        default:
            break;
        }

        word_add(lx, c);
        ++lx->pos;
        if (c == open) {
            ++depth;
        }
        else if (c == close && !--depth) {
            return;
        }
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
        word_add(lx, c);
        ++lx->pos;
        scan_nested(lx, O_PARAN, C_PARAN);
    }
    else if (c == '{') {
        word_add(lx, c);
        ++lx->pos;
        scan_nested(lx, '{', '}');
    }
    else if (c == SINGLE_QUOTE && !in_dq) {
        scan_ansi_quote(lx);
    }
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

    if ((len == 1 || len == 2) && w[0] == O_BRACKET && w[len - 1] == O_BRACKET) {
        tok = T_O_BRACK; // [ or [[, a lexeme for each bracket like before
    }
    else if ((len == 1 || len == 2) && w[0] == C_BRACKET && w[len - 1] == C_BRACKET) {
        tok = T_C_BRACK;
    }
    else if (lx->cmd_pos && lex_is_assignment(w, len)) {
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

    if (tok == T_O_BRACK || tok == T_C_BRACK) {
        for (size_t i = 0; i < len; ++i) {
            lexer_push(lx, w + i, 1, tok);
        }
    }
    else {
        lexer_push(lx, w, len, tok);
    }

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

static void operator_add(Lexer* restrict lx, char c, enum Token tok)
{
    word_end(lx);
    lexer_push(lx, &c, 1, tok);
    lx->cmd_pos = tok == T_SEMIC || tok == T_PIPE || tok == T_AMP || tok == T_O_PARAN;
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

    // every character adds at most one lexeme ([[ adds two for two characters), plus the last word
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

        if (lex_is_blank(c)) {
            word_end(&lx);
            ++lx.pos;
            continue;
        }

        // a comment runs to the end of the line: only a # at the start of a word starts one (echo a#b prints a#b)
        if (c == COMMENT && !lx.word_started) {
            while (lx.pos < end && line.value[lx.pos] != '\n') {
                ++lx.pos;
            }
            continue;
        }

        if (lex_is_operator(c)) {
            // (( expr )): the arithmetic command, and for ((i = 0; i < 3; i++))
            if (c == O_PARAN && !lx.word_started && lx.pos + 1 < end && line.value[lx.pos + 1] == O_PARAN &&
                scan_arith(&lx)) {
                continue;
            }

            enum Token tok;
            switch (c) {
            case PIPE: tok = T_PIPE; break;
            case AMP: tok = T_AMP; break;
            case SEMICOLON: tok = T_SEMIC; break;
            case O_PARAN: tok = T_O_PARAN; break;
            case C_PARAN: tok = T_C_PARAN; break;
            case LT: tok = T_LT; break;
            default: tok = T_GT; break;
            }
            operator_add(&lx, c, tok);
            ++lx.pos;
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

    if (lx.full) {
        lexemes->count = 0;
        lexemes->too_long = true;
        return;
    }

    debug_lexemes(lexemes);
}
