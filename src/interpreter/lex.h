/* Copyright ncsh (C) by Alex Eski 2025 */

#pragma once

#include <stddef.h>
#include <stdint.h>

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
#define LEX_MAX_INPUT (1 << 18)

enum Token {
    T_NONE,
    T_CONST,     // a word without quotes, expansions, or pattern characters
    T_NUM,       // a word that is a number
    T_WORD,      // a word that needs expanding: quotes, backslashes, $, `, unquoted * ? [, or a leading ~
    T_ASSIGNMENT,// NAME=value in command position (the value can need expanding)
    T_O_PARAN,   // (
    T_C_PARAN,   // )
    T_SEMIC,     // ;
    T_PIPE,      // |
    T_PIPE_AND,  // |& (2>&1 |)
    T_AMP,       // &
    T_GT,        // >
    T_LT,        // <
    T_NEWLINE,   // an unquoted newline, separates commands like ;
    T_AND_IF,    // &&
    T_OR_IF,     // ||
    T_DSEMI,     // ;; (case)
    T_SEMI_AND,  // ;& (case: run the next item's commands too)
    T_DGREAT,    // >>
    T_DLESS,     // << (here-document)
    T_DLESSDASH, // <<- (here-document, leading tabs removed)
    T_TLESS,     // <<< (here-string)
    T_GREATAND,  // >&
    T_LESSAND,   // <&
    T_ANDGREAT,  // &>
    T_ANDDGREAT, // &>>
    T_LESSGREAT, // <>
    T_CLOBBER,   // >|
    T_IO_NUMBER, // the digits right before a redirection: the 2 of 2>err.txt
    T_IO_NAME,   // {name} right before a redirection: the variable its file descriptor is stored in
    T_ARITH,     // (( expr )): the lexeme is expr, the text between the parentheses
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

/* lex_is_word
 * Whether the lexeme is a word, not an operator. Numbers, assignments and reserved words are words too.
 */
[[nodiscard]]
static inline bool lex_is_word(enum Token tok)
{
    switch (tok) {
    case T_NONE:
    case T_O_PARAN:
    case T_C_PARAN:
    case T_SEMIC:
    case T_PIPE:
    case T_PIPE_AND:
    case T_AMP:
    case T_GT:
    case T_LT:
    case T_NEWLINE:
    case T_AND_IF:
    case T_OR_IF:
    case T_DSEMI:
    case T_SEMI_AND:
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
    case T_IO_NUMBER:
    case T_IO_NAME:
    case T_ARITH:
        return false;
    default:
        return true;
    }
}

/* Heredoc
 * The body of a here-document, in the order the << appear in the input.
 */
typedef struct {
    Str body;    // the lines up to the delimiter, each with its newline
    bool quoted; // the delimiter was quoted (<<'EOF'): the body isn't expanded
} Heredoc;

typedef struct {
    size_t count;
    uint8_t* ops;
    Str* strs;
    bool too_long;   // the input was longer than LEX_MAX_INPUT, count is 0
    bool incomplete; // the input ended inside a quote, $( ), ${ }, or after a trailing backslash: more lines are needed
    bool heredoc_eof; // a here-document ended at the end of the input, not at its delimiter
    Heredoc* heredocs;
    size_t heredocs_count;
    uint32_t* lines; // the line each lexeme starts on, 0 for the first line of the input
    size_t line_base; // added to lines by the parser: the line number of the input's first line (set by the caller)
} Lexemes;

/* lex_extglob
 * shopt -s extglob: words can have @(a|b), ?(a), *(a), +(a) and !(a). They always can after == and != in [[ ]].
 */
extern bool lex_extglob;

/* lex
 * Splits the line into words and operators, like other shells: only unquoted blanks and | & ; ( ) < > separate words.
 * Newlines are T_NEWLINE lexemes. The bodies of here-documents (the lines after the line with <<) are in heredocs.
 * Words keep their quotes, backslashes, and $ expressions, they're expanded when the command runs (word.h):
 * echo "a  b"$X'c d' is two lexemes, echo and "a  b"$X'c d' (T_WORD).
 * (( expr )) is one lexeme, T_ARITH, whose text is expr: the arithmetic command and C style for loops.
 * Populates lexemes with the output.
 */
void lex(Str line, Lexemes* lexemes, Arena* restrict scratch);

