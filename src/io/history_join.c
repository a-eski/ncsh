/* Copyright ncsh (C) by Alex Eski 2027 */
/* history_join.c: commands typed over several lines as one line, see history_join.h */

#include <string.h>

#include "../interpreter/lex.h"
#include "../interpreter/parse.h"
#include "history_join.h"

/* Join
 * The state of history_join_lines: what's open, for what a newline means there.
 */
typedef struct {
    char* out;
    size_t n;
    char parens[64];   // c: commands, a: the values of an array, p: other parentheses
    size_t depth;
    bool case_word;    // after case, until its in
    bool pattern;      // where a pattern of case can start
    bool after_pattern; // right after the ) of a pattern
} Join;

/* join_word_is
 * Whether what was written so far ends with the word.
 */
[[nodiscard]]
static bool join_word_is(const Join* restrict j, const char* restrict word)
{
    size_t len = strlen(word);
    return j->n >= len && !memcmp(j->out + j->n - len, word, len) &&
           (j->n == len || strchr(" \t;&|()", j->out[j->n - len - 1]));
}

/* join_newline
 * Write what a newline is on one line: "; ", or a space after something that takes a command next.
 */
static void join_newline(Join* restrict j)
{
    while (j->n && (j->out[j->n - 1] == ' ' || j->out[j->n - 1] == '\t')) {
        --j->n;
    }
    if (!j->n) {
        return;
    }
    static const char* continues[] = {"then", "do", "else", "elif", "if", "while", "until", "{", "!"};
    char last = j->out[j->n - 1];
    bool space = j->pattern || j->after_pattern || strchr("|&;(", last) ||
                 (j->depth && j->parens[j->depth - 1] == 'a') ||
                 (j->n > 2 && last == ')' && j->out[j->n - 2] == '('); // f()
    for (size_t i = 0; !space && i < sizeof(continues) / sizeof(continues[0]); ++i) {
        space = join_word_is(j, continues[i]);
    }
    if (!space) {
        j->out[j->n++] = ';';
    }
    j->out[j->n++] = ' ';
}

/* join_same_command
 * Whether the line is the same command as the text it was made from. The text of their syntax trees is compared
 * without blanks and ;, $( ) has them in different places.
 */
[[nodiscard]]
static bool join_same_command(const char* restrict text, char* restrict line, Arena scratch)
{
    char* trees[2];
    const char* sources[] = {text, line};
    for (size_t i = 0; i < 2; ++i) {
        Lexemes lexemes = {0};
        lex(Str_Get((char*)sources[i]), &lexemes, &scratch);
        if (lexemes.too_long) {
            return false;
        }
        Parser_Output parsed = parse(&lexemes, &scratch);
        if (parsed.parser_errno) {
            return i == 0 && parsed.parser_errno != PE_INCOMPLETE; // it was an error before too: kept as one line
        }
        trees[i] = ast_text(parsed.root, &scratch);
        size_t n = 0;
        bool comment = false;
        for (const char* c = trees[i]; *c; ++c) {
            comment = *c == '#' && c != trees[i] && strchr(" \n", c[-1]) ? true : comment && *c != '\n';
            if (!comment && !strchr(" \t\n;", *c)) {
                trees[i][n++] = *c;
            }
        }
        trees[i][n] = 0;
    }
    return !strcmp(trees[0], trees[1]);
}

char* history_join_lines(const char* restrict text, bool* restrict joinable, Arena* restrict scratch)
{
    size_t len = strlen(text);
    Join j = {.out = arena_malloc(scratch, len * 2 + 1, char)};
    char quote = 0;
    *joinable = !strstr(text, "<<");
    for (size_t i = 0; i < len && *joinable; ++i) {
        char c = text[i];
        if (quote) {
            if (c == '\n') {
                *joinable = false;
            }
            if (c == '\\' && quote != '\'' && i + 1 < len) {
                j.out[j.n++] = c;
                c = text[++i];
            }
            else if (c == quote) {
                quote = 0;
            }
            j.out[j.n++] = c;
            continue;
        }
        if (c == '#' && (!j.n || strchr(" \t;&|(", j.out[j.n - 1]))) { // a comment: up to the newline
            while (i + 1 < len && text[i + 1] != '\n') {
                ++i;
            }
            continue;
        }
        if (c == '\\' && i + 1 < len) {
            if (text[++i] != '\n') { // a line continuation is nothing
                j.out[j.n++] = c;
                j.out[j.n++] = text[i];
            }
            continue;
        }
        if (strchr(" \t;\n", c)) { // the end of a word
            if (join_word_is(&j, "case")) {
                j.case_word = true;
            }
            else if (j.case_word && join_word_is(&j, "in")) {
                j.case_word = false;
                j.pattern = true;
            }
        }
        else if (j.pattern && join_word_is(&j, "esac")) {
            j.pattern = false;
        }
        if (c == '\n') {
            join_newline(&j);
            while (i + 1 < len && (text[i + 1] == ' ' || text[i + 1] == '\t')) { // the next line's indentation
                ++i;
            }
            continue;
        }
        bool pattern_end = false;
        if (c == '(' && !(j.pattern && (!j.n || j.out[j.n - 1] != '$'))) {
            if (j.depth == sizeof(j.parens)) {
                *joinable = false;
                break;
            }
            j.parens[j.depth++] = j.n && j.out[j.n - 1] == '=' ? 'a' : 'c';
        }
        else if (c == ')' && j.pattern) {
            j.pattern = false;
            pattern_end = true;
        }
        else if (c == ')' && j.depth) {
            --j.depth;
        }
        else if (c == ';' && j.n && j.out[j.n - 1] == ';') { // ;; in a case: a pattern is next, or esac
            j.pattern = true;
        }
        else if (c == '\'' || c == '"' || c == '`') {
            quote = c;
        }
        j.out[j.n++] = c;
        j.after_pattern = pattern_end || (j.after_pattern && (c == ' ' || c == '\t'));
    }
    while (j.n && (j.out[j.n - 1] == ' ' || j.out[j.n - 1] == ';')) {
        --j.n;
    }
    j.out[j.n] = 0;
    if (*joinable && !join_same_command(text, j.out, *scratch)) {
        *joinable = false; // rather a command that can't be recalled than another one
    }
    return *joinable ? j.out : (char*)text;
}
