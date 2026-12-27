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
    T_CONST,     // a word without quotes, expansions, or pattern characters
    T_NUM,       // a word that is a number
    T_WORD,      // a word that needs expanding: quotes, backslashes, $, `, unquoted * ? [, or a leading ~
    T_ASSIGNMENT,// NAME=value in command position (the value can need expanding)
    T_O_PARAN,   // (
    T_C_PARAN,   // )
    T_O_BRACK,   // [ (the whole word [ or [[, test conditions)
    T_C_BRACK,   // ] (the whole word ] or ]])
    T_SEMIC,     // ;
    T_PIPE,      // |
    T_AMP,       // &
    T_GT,        // >
    T_LT,        // <
    // operators only produced inside (( )), like for ((i = 0; i < 3; i++))
    T_FSLASH,    // /
    T_STAR,      // *
    T_BANG,      // !
    T_EQ,        // =
    T_PLUS,      // +
    T_MINUS,     // -
    T_MOD,       // %
    // reserved words, only in command position (echo if prints if)
    T_IF,
    T_FI,
    T_THEN,
    T_ELSE,
    T_ELIF,
    T_DO,
    T_FOR,
    T_WHILE,
    T_DONE,
    T_IN,        // only after for NAME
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
 * Splits the line into words and operators, like other shells: only unquoted blanks and | & ; ( ) < > separate words.
 * Words keep their quotes, backslashes, and $ expressions, they're expanded when the command runs (word.h):
 * echo "a  b"$X'c d' is two lexemes, echo and "a  b"$X'c d' (T_WORD).
 * Inside (( )) (C style for loops) arithmetic operators are separate lexemes too.
 * Populates lexemes with the output.
 */
void lex(Str line, Lexemes* lexemes, Arena* restrict scratch);

