/* Copyright ncsh (C) by Alex Eski 2025 */
/* interpreter.h: interpreter implementation for ncsh */

#define _POSIX_C_SOURCE 200809L

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <sys/wait.h>
#include <unistd.h>

#include "../defines.h" // used for macros like EXIT_FAILURE_CONTINUE
#include "interpreter.h"
#include "lex.h"
#include "parse.h"
#include "script.h"
#include "vm.h"
#include "../ttyio/ttyio.h"

/* interpreter_segment_end
 * Find the end of the part of the line starting at start: the next ';' that isn't inside parentheses
 * (for ((i = 0; i < 3; i++))), or an if/fi, for/done or while/done construct (those use ';' in their own syntax).
 * A ';' in quotes or in $( ) is part of a word, not a lexeme of its own.
 * Returns: index of the ';', or lexemes->count when there isn't one.
 */
[[nodiscard]]
static size_t interpreter_segment_end(Lexemes* restrict lexemes, size_t start)
{
    int depth = 0;
    for (size_t i = start; i < lexemes->count; ++i) {
        enum Token op = lexemes->ops[i];
        switch (op) {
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

int interpreter_run_source(Shell* restrict shell, Str source, Arena scratch)
{
    Script script = script_init(source);
    while (true) {
        Arena cmd_scratch = scratch; // reset for each command
        Str cmd;
        if (!script_next(&script, &cmd, &cmd_scratch)) {
            return EXIT_SUCCESS;
        }
        if (script.unterminated) {
            tty_fprintln(stderr, "ncsh: unexpected end of file");
            shell->status = 2;
            return EXIT_SYNTAX_ERROR;
        }

        char* buffer = shell->input.buffer;
        size_t pos = shell->input.pos;
        shell->input.buffer = cmd.value;
        shell->input.pos = cmd.length;
        int rv = interpreter_run(shell, cmd_scratch);
        shell->input.buffer = buffer;
        shell->input.pos = pos;

        if (rv == EXIT_SUCCESS_END || rv == EXIT_FAILURE || rv == EXIT_SYNTAX_ERROR) {
            return rv;
        }
    }
}

Str interpreter_command_substitution(Shell* restrict shell, Str cmd, Arena* restrict scratch, int* restrict status)
{
    *status = EXIT_FAILURE;
    int fds[2];
    if (pipe(fds) == -1) {
        tty_perror("ncsh: command substitution: pipe");
        return Str_Lit("");
    }

    // the child is a copy of the shell: anything buffered would be written twice
    fflush(stdout);
    fflush(stderr);

    pid_t pid = fork();
    if (pid < 0) {
        tty_perror("ncsh: command substitution: fork");
        close(fds[0]);
        close(fds[1]);
        return Str_Lit("");
    }

    if (pid == 0) {
        close(fds[0]);
        if (fds[1] != STDOUT_FILENO) {
            dup2(fds[1], STDOUT_FILENO);
            close(fds[1]);
        }
        // a subshell: no job control, no background jobs of the parent to report
        shell->interactive = false;
        shell->pcs.job_number = 0;
        shell->exit_requested = false;
        Arena child_scratch = *scratch;
        // the source's length is its characters, without cmd's null terminator
        Str source = {.value = cmd.value, .length = cmd.length ? cmd.length - 1 : 0};
        (void)interpreter_run_source(shell, source, child_scratch);
        fflush(stdout);
        fflush(stderr);
        _exit(shell->status & 0xFF); // not exit: atexit handlers belong to the parent shell
    }

    close(fds[1]);
    size_t capacity = 256;
    size_t len = 0;
    char* buf = arena_malloc(scratch, capacity, char);
    while (true) {
        if (len + 1 >= capacity) {
            buf = arena_realloc(scratch, capacity * 2, char, buf, capacity);
            capacity *= 2;
        }
        ssize_t n = read(fds[0], buf + len, capacity - len - 1);
        if (n < 0 && errno == EINTR) {
            continue;
        }
        if (n <= 0) {
            break;
        }
        len += (size_t)n;
    }
    close(fds[0]);

    int wstatus = 0;
    while (waitpid(pid, &wstatus, 0) == -1 && errno == EINTR)
        ;
    if (WIFEXITED(wstatus)) {
        *status = WEXITSTATUS(wstatus);
    }
    else if (WIFSIGNALED(wstatus)) {
        *status = 128 + WTERMSIG(wstatus);
    }

    while (len && buf[len - 1] == '\n') { // trailing newlines are removed
        --len;
    }
    buf[len] = 0;
    return (Str){.value = buf, .length = len + 1};
}
