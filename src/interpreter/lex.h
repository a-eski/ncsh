/* Copyright ncsh (C) by Alex Eski 2025 */

#pragma once

#include <stddef.h>

#include "../arena.h"
#include "../eskilib/str.h"

/* LEXER_TOKENS_LIMIT
 * Minimum capacity of the lexeme arrays. The arrays are sized from the input, so longer input (multi-line scripts)
 * can have more tokens.
 */
#define LEXER_TOKENS_LIMIT 128

/* LEX_MAX_INPUT
 * Maximum length of input lex accepts at once (a command line, or a multi-line construct in a script).
 * Longer input sets Lexemes.too_long and produces no lexemes.
 */
#define LEX_MAX_INPUT (1 << 14)

enum Token {
    T_NONE,
    T_CONST,
    T_NUM,
    T_QUOTE,     // '
    T_D_QUOTE,   // "
    T_BACKTICK,  // `
    T_O_PARAN,   // (
    T_C_PARAN,   // )
    T_O_BRACK,   // [
    T_C_BRACK,   // ]
    T_FSLASH,    // /
    // T_BSLASH,    // '\'
    T_SEMIC,     // ;
    T_STAR,      // *
    T_QUESTION,  // ?
    T_GLOB,      // *, ?
    T_BANG,      // !
    T_EQ,        // =
    T_GT,        // >
    T_LT,        // <
    T_PLUS,      // +
    T_MINUS,     // -
    T_MOD,       // %
    T_DOLLAR,    // $
    T_HOME,      // ~
    T_WS,        // whitespace \t, \r, \n, \0, ' '
    T_PIPE,      // |
    T_AMP,       // &
    T_IF,
    T_FI,
    T_THEN,
    T_ELSE,
    T_ELIF,
    T_DO,
    T_FOR,
    T_WHILE,
    T_DONE,
    T_IN,
    T_EQ_A,     // -eq
    T_GT_A,     // -gt
    T_GE_A,     // -ge
    T_LT_A,     // -lt
    T_LE_A,     // -le
    T_TRUE,     // true
    T_FALSE,    // false
};

typedef struct {
    size_t count;
    uint8_t* ops;
    Str* strs;
    bool too_long; // the input was longer than LEX_MAX_INPUT, count is 0
} Lexemes;

/* lex
 * Turns the inputted line into values, lengths, and bytecodes that can be parsed.
 * Populates lexemes with the output.
 */
void lex(Str line, Lexemes* lexemes, Arena* restrict scratch);

