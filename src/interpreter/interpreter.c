/* Copyright ncsh (C) by Alex Eski 2025 */
/* interpreter.h: interpreter implementation for ncsh */

#include <stdlib.h>

#include "../defines.h" // used for macros like EXIT_FAILURE_CONTINUE
#include "interpreter.h"
#include "lex.h"
#include "parse.h"
#include "vm.h"
#include "../ttyio/ttyio.h"

/* interpreter_segment_end
 * Find the end of the part of the line starting at start: the next ';' that isn't inside quotes, parentheses
 * (for ((i = 0; i < 3; i++))), or an if/fi, for/done or while/done construct (those use ';' in their own syntax).
 * Returns: index of the ';', or lexemes->count when there isn't one.
 */
[[nodiscard]]
static size_t interpreter_segment_end(Lexemes* restrict lexemes, size_t start)
{
    enum Token quote = T_NONE;
    int depth = 0;
    for (size_t i = start; i < lexemes->count; ++i) {
        enum Token op = lexemes->ops[i];
        if (quote != T_NONE) {
            if (op == quote) {
                quote = T_NONE;
            }
            continue;
        }

        switch (op) {
        case T_QUOTE:
        case T_D_QUOTE:
        case T_BACKTICK:
            quote = op;
            break;
        case T_IF:
        case T_FOR:   // for and while open the construct: for ((;;)); do has a ';' before do
        case T_WHILE:
        case T_O_PARAN:
            ++depth;
            break;
        case T_FI:
        case T_DONE:
        case T_C_PARAN:
            --depth;
            break;
        case T_SEMIC:
            if (depth <= 0) {
                return i;
            }
            break;
        default:
            break;
        }
    }
    return lexemes->count;
}

[[nodiscard]]
int interpreter_run(Shell* restrict shell, Arena scratch)
{
    Lexemes lexemes = {0};
    lex(Str(shell->input.buffer, shell->input.pos), &lexemes, &scratch);
    if (lexemes.too_long) {
        tty_fprintln(stderr, "ncsh: input too long, the limit is %d characters", LEX_MAX_INPUT);
        shell->status = 2;
        return EXIT_SYNTAX_ERROR;
    }

    // a line can be several commands separated by ';' (echo a; echo b), each parsed on its own.
    // parse all of them before running any, like other shells: a syntax error anywhere runs nothing.
    size_t segments_count = 0;
    for (size_t start = 0; start < lexemes.count; start = interpreter_segment_end(&lexemes, start) + 1) {
        ++segments_count;
    }
    if (!segments_count) { // empty line or only a comment
        return EXIT_SUCCESS;
    }

    Statements** segments = arena_malloc(&scratch, segments_count, Statements*);
    size_t n = 0;
    for (size_t start = 0; start < lexemes.count;) {
        size_t end = interpreter_segment_end(&lexemes, start);
        Lexemes segment = {.count = end - start, .ops = lexemes.ops + start, .strs = lexemes.strs + start};
        start = end + 1;

        Parser_Output parse_rv = parse(&segment, &scratch);
        if (parse_rv.parser_errno == PE_NOTHING) { // empty, like after a trailing ';'
            continue;
        }
        if (parse_rv.parser_errno) {
            tty_fprintln(stderr, "ncsh parser: %s", parse_rv.output.msg);
            shell->status = 2; // syntax error, like other shells
            return EXIT_SYNTAX_ERROR;
        }
        segments[n++] = parse_rv.output.stmts;
    }

    for (size_t i = 0; i < n; ++i) {
        int rv = vm_execute(segments[i], shell, &scratch);
        if (rv == EXIT_SUCCESS_END || rv == EXIT_FAILURE) { // the exit builtin, or an unrecoverable failure
            return rv;
        }
    }
    return EXIT_SUCCESS;
}
