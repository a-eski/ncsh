/* Copyright ncsh (C) by Alex Eski 2025 */
/* interpreter.h: interpreter implementation for ncsh */

#define _POSIX_C_SOURCE 200809L

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <sys/wait.h>
#include <unistd.h>

#include "../defines.h" // used for macros like EXIT_FAILURE_CONTINUE
#include "exec.h"
#include "interpreter.h"
#include "lex.h"
#include "parse.h"
#include "script.h"
#include "../ttyio/ttyio.h"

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

    // the whole line is parsed before anything runs, like other shells: a syntax error anywhere runs nothing
    lexemes.line_base = shell->line_base ? shell->line_base : 1;
    Parser_Output parsed = parse(&lexemes, &scratch);
    if (shell->interactive && (parsed.parser_errno == PE_INCOMPLETE || lexemes.heredoc_eof)) {
        return EXIT_INCOMPLETE; // the prompt reads more lines
    }
    if (parsed.parser_errno == PE_NOTHING) { // empty line or only a comment
        return EXIT_SUCCESS;
    }
    if (parsed.parser_errno) {
        tty_fprintln(stderr, "ncsh parser: %s", parsed.msg);
        shell->status = 2; // syntax error, like other shells
        return EXIT_SYNTAX_ERROR;
    }
    if (lexemes.heredoc_eof) {
        tty_fprintln(stderr, "ncsh: warning: here-document delimited by end-of-file");
    }

    return exec_run(parsed.root, shell, scratch);
}

int interpreter_run_source(Shell* restrict shell, Str source, Arena scratch)
{
    Script script = script_init(source);
    size_t base = shell->lineno ? shell->lineno : 1; // $( ) on line 5: its first line is line 5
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
        shell->line_base = base + script.cmd_line - 1;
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
        shell->opt.errexit = false; // like bash: $( ) doesn't inherit set -e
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
