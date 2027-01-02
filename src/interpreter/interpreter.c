/* Copyright ncsh (C) by Alex Eski 2025 */
/* interpreter.h: interpreter implementation for ncsh */

#define _POSIX_C_SOURCE 200809L

#include <assert.h>
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/wait.h>
#include <unistd.h>

#include "../alias.h"
#include "../coverage.h"
#include "../defines.h" // used for macros like EXIT_FAILURE_CONTINUE
#include "exec.h"
#include "jobs.h"
#include "interpreter.h"
#include "lex.h"
#include "parse.h"
#include "script.h"
#include "../ttyio/ttyio.h"

/* Alias expansion
 * Like bash, aliases are expanded in the lexemes before parsing, so an alias can be any text: alias l='ls | less'.
 * Only a word where a command starts is replaced, never one with quotes or expansions, and an alias isn't expanded
 * inside its own replacement (alias ls='ls --color'). A replacement ending in a blank makes the next word a
 * candidate too (alias sudo='sudo ').
 */

typedef struct {
    Lexemes* out;
    size_t cap;
    Arena* scratch;
    bool cmd_pos;       // the next word starts a command
    bool redir_target;  // the next word is a redirection's target
    bool next_is_alias; // the last replacement ended in a blank
    bool case_word;     // after case, until its in
    bool case_pattern;  // where a pattern of case is, until its )
    int case_depth;     // case commands that haven't ended
} Alias_State;

static void alias_push(Alias_State* restrict st, enum Token tok, Str s, uint32_t line)
{
    Lexemes* out = st->out;
    if (out->count + 1 >= st->cap) {
        size_t capacity = st->cap * 2;
        uint8_t* ops = arena_malloc(st->scratch, capacity, uint8_t);
        Str* strs = arena_malloc(st->scratch, capacity, Str);
        uint32_t* lines = arena_malloc(st->scratch, capacity, uint32_t);
        memcpy(ops, out->ops, out->count);
        memcpy(strs, out->strs, out->count * sizeof(Str));
        memcpy(lines, out->lines, out->count * sizeof(uint32_t));
        out->ops = ops;
        out->strs = strs;
        out->lines = lines;
        st->cap = capacity;
    }
    out->ops[out->count] = (uint8_t)tok;
    out->strs[out->count] = s;
    out->lines[out->count] = line;
    ++out->count;
}

[[nodiscard]]
static bool alias_is_reserved_start(Str s)
{
    static const char* words[] = {"if", "then", "else", "elif", "do", "while", "until", "!", "{", "time"};
    for (size_t i = 0; i < sizeof(words) / sizeof(words[0]); ++i) {
        if (!strcmp(s.value, words[i])) {
            return true;
        }
    }
    return false;
}

[[nodiscard]]
static bool alias_is_word(enum Token tok)
{
    switch (tok) {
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
    case T_NONE:
        return false;
    default:
        return true;
    }
}

static void alias_expand_tokens(Alias_State* restrict st, Lexemes* restrict in, Str* active, size_t nactive,
                                uint32_t line_override, bool use_override);

static void alias_token(Alias_State* restrict st, enum Token tok, Str s, uint32_t line, Str* active, size_t nactive)
{
    if (st->case_pattern) { // a) b | c) (d): words that aren't commands
        alias_push(st, tok, s, line);
        if (tok == T_C_PARAN) {
            st->case_pattern = false;
            st->cmd_pos = true;
        }
        else if (alias_is_word(tok) && !strcmp(s.value, "esac")) {
            st->case_pattern = false;
            st->cmd_pos = false;
            --st->case_depth;
        }
        return;
    }
    if (!alias_is_word(tok)) {
        alias_push(st, tok, s, line);
        st->next_is_alias = false;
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
            st->redir_target = true;
            break;
        case T_IO_NUMBER:
        case T_IO_NAME:
            break;
        case T_ARITH:
            st->cmd_pos = false;
            break;
        case T_DSEMI:
        case T_SEMI_AND:
            st->case_pattern = st->case_depth > 0;
            st->cmd_pos = true;
            break;
        default:
            st->cmd_pos = true;
            break;
        }
        return;
    }

    if (st->redir_target) { // a file name: the command position is what it was
        st->redir_target = false;
        alias_push(st, tok, s, line);
        return;
    }

    if (st->case_word && !st->cmd_pos && !strcmp(s.value, "in")) {
        st->case_word = false;
        st->case_pattern = true;
        ++st->case_depth;
        alias_push(st, tok, s, line);
        return;
    }
    if (st->cmd_pos && !strcmp(s.value, "case")) {
        st->case_word = true;
    }
    else if (st->cmd_pos && st->case_depth && !strcmp(s.value, "esac")) {
        --st->case_depth;
    }

    bool candidate = (st->cmd_pos || st->next_is_alias) && tok != T_WORD && tok != T_ASSIGNMENT;
    st->next_is_alias = false;
    Str value = candidate ? alias_check(s) : Str_Empty;
    for (size_t i = 0; value.value && i < nactive; ++i) {
        if (estrcmp(active[i], s)) {
            value = Str_Empty; // not inside its own replacement
        }
    }
    if (value.value && nactive < 16) {
        Lexemes sub = {0};
        lex(value, &sub, st->scratch);
        Str* next_active = arena_malloc(st->scratch, nactive + 1, Str);
        if (nactive) {
            memcpy(next_active, active, nactive * sizeof(Str));
        }
        next_active[nactive] = s;
        st->next_is_alias = true; // the replacement's first word can be an alias too
        alias_expand_tokens(st, &sub, next_active, nactive + 1, line, true);
        size_t len = value.length ? value.length - 1 : 0;
        if (len && (value.value[len - 1] == ' ' || value.value[len - 1] == '\t')) {
            st->next_is_alias = true;
        }
        return;
    }

    alias_push(st, tok, s, line);
    if (tok == T_ASSIGNMENT && st->cmd_pos) {
        return; // X=1 cmd: cmd is still a command
    }
    st->cmd_pos = st->cmd_pos && alias_is_reserved_start(s);
}

static void alias_expand_tokens(Alias_State* restrict st, Lexemes* restrict in, Str* active, size_t nactive,
                                uint32_t line_override, bool use_override)
{
    for (size_t i = 0; i < in->count; ++i) {
        uint32_t line = use_override ? line_override : (in->lines ? in->lines[i] : 0);
        alias_token(st, (enum Token)in->ops[i], in->strs[i], line, active, nactive);
    }
}

/* interpreter_aliases
 * Replace aliases in lexemes. Returns: the lexemes to parse (lexemes itself when there are no aliases).
 */
static void interpreter_aliases(Lexemes* restrict lexemes, Arena* restrict scratch)
{
    bool any = false; // most lines have no aliases: nothing to copy
    for (size_t i = 0; i < lexemes->count && !any; ++i) {
        any = alias_is_word((enum Token)lexemes->ops[i]) && alias_check(lexemes->strs[i]).value;
    }
    if (!any) {
        return;
    }
    Lexemes out = *lexemes;
    Alias_State st = {.out = &out, .cap = lexemes->count * 2 + 16, .scratch = scratch, .cmd_pos = true};
    out.count = 0;
    out.ops = arena_malloc(scratch, st.cap, uint8_t);
    out.strs = arena_malloc(scratch, st.cap, Str);
    out.lines = arena_malloc(scratch, st.cap, uint32_t);
    alias_expand_tokens(&st, lexemes, NULL, 0, 0, false);
    *lexemes = out;
}

void interpreter_expand_aliases(Lexemes* restrict lexemes, Arena* restrict scratch)
{
    interpreter_aliases(lexemes, scratch);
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

    if (shell->shopt[SHOPT_EXPAND_ALIASES]) { // on in interactive shells (and the rc file), not in scripts
        interpreter_aliases(&lexemes, &scratch);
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

    if (shell->before_run) {
        void (*before_run)(Shell* restrict, Arena) = shell->before_run;
        shell->before_run = NULL; // not for what the command itself runs (eval, source)
        before_run(shell, scratch);
    }
    return exec_run(parsed.root, shell, scratch);
}

bool interpreter_run_next(Shell* restrict shell, Script* restrict script, size_t base, int* restrict rv, Arena scratch)
{
    assert(shell); assert(script); assert(rv);

    Str cmd;
    if (!script_next(script, &cmd, &scratch) || script->unterminated) {
        return false;
    }

    char* buffer = shell->input.buffer;
    size_t pos = shell->input.pos;
    size_t line_base = shell->line_base;
    shell->input.buffer = cmd.value;
    shell->input.pos = cmd.length;
    shell->line_base = base + script->cmd_line - 1;
    *rv = interpreter_run(shell, scratch);
    shell->input.buffer = buffer;
    shell->input.pos = pos;
    shell->line_base = line_base;
    return true;
}

int interpreter_run_source(Shell* restrict shell, Str source, Arena scratch)
{
    Script script = script_init(source);
    size_t base = shell->lineno ? shell->lineno : 1; // $( ) on line 5: its first line is line 5
    int rv;
    while (interpreter_run_next(shell, &script, base, &rv, scratch)) {
        if (rv == EXIT_SUCCESS_END || rv == EXIT_FAILURE || rv == EXIT_SYNTAX_ERROR) {
            return rv;
        }
    }
    if (script.unterminated) {
        tty_fprintln(stderr, "ncsh: unexpected end of file");
        shell->status = 2;
        return EXIT_SYNTAX_ERROR;
    }
    return EXIT_SUCCESS;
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

    pid_t pid = exec_fork_shell(shell, false);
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
        jobs_clear(&shell->pcs);
        shell->exit_requested = false;
        shell->opt.errexit = shell->opt.errexit && shell->shopt[SHOPT_INHERIT_ERREXIT]; // not by default, like bash
        Arena child_scratch = *scratch;
        // the source's length is its characters, without cmd's null terminator
        Str source = {.value = cmd.value, .length = cmd.length ? cmd.length - 1 : 0};
        (void)interpreter_run_source(shell, source, child_scratch);
        exec_exit_trap(shell, child_scratch);
        fflush(stdout);
        fflush(stderr);
        coverage_dump();
        exec_end_by_signal();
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
        if (n < 0 && errno == EINTR && !shell_terminating) {
            continue;
        }
        if (n <= 0) {
            break;
        }
        size_t end = len + (size_t)n;
        for (size_t i = len; i < end; ++i) { // without NULs, a value can't have them
            if (buf[i]) {
                buf[len++] = buf[i];
            }
        }
    }
    close(fds[0]);

    int wstatus = 0;
    while (waitpid(pid, &wstatus, 0) == -1 && errno == EINTR && !shell_terminating)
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

Str interpreter_process_substitution(Shell* restrict shell, Str cmd, bool output, Arena* restrict scratch)
{
    if (shell->procsub_count >= sizeof(shell->procsub_fds) / sizeof(shell->procsub_fds[0])) {
        tty_fprintln(stderr, "ncsh: too many process substitutions in one command");
        return Str_Lit("/dev/null");
    }
    int fds[2];
    if (pipe(fds) == -1) {
        tty_perror("ncsh: process substitution: pipe");
        return Str_Lit("/dev/null");
    }
    fflush(stdout);
    fflush(stderr);
    pid_t pid = exec_fork_shell(shell, false);
    if (pid < 0) {
        tty_perror("ncsh: process substitution: fork");
        close(fds[0]);
        close(fds[1]);
        return Str_Lit("/dev/null");
    }
    // <(cmd): cmd writes to the pipe, the command reads /dev/fd/N. >(cmd): the other way around
    int shell_end = output ? fds[1] : fds[0];
    int high = fcntl(shell_end, F_DUPFD, 60); // not one that a redirection like exec 3< <(cmd) uses
    if (high >= 0) {
        close(shell_end);
        shell_end = high;
    }
    int child_end = output ? fds[0] : fds[1];
    if (pid == 0) {
        close(shell_end);
        dup2(child_end, output ? STDIN_FILENO : STDOUT_FILENO);
        close(child_end);
        for (size_t i = 0; i < shell->procsub_count; ++i) { // the parent's other substitutions aren't its own
            close(shell->procsub_fds[i]);
        }
        shell->procsub_count = 0;
        shell->interactive = false;
        shell->exit_requested = false;
        jobs_clear(&shell->pcs);
        Arena child_scratch = *scratch;
        Str source = {.value = cmd.value, .length = cmd.length ? cmd.length - 1 : 0};
        (void)interpreter_run_source(shell, source, child_scratch);
        exec_exit_trap(shell, child_scratch);
        fflush(stdout);
        fflush(stderr);
        coverage_dump();
        exec_end_by_signal();
        _exit(shell->status & 0xFF);
    }
    close(child_end);
    shell->procsub_fds[shell->procsub_count] = shell_end;
    shell->procsub_pids[shell->procsub_count] = pid;
    ++shell->procsub_count;
    shell->last_bg_pid = pid; // $! like bash

    char path[32];
    int n = snprintf(path, sizeof(path), "/dev/fd/%d", shell_end);
    return estrndup(path, (size_t)n, scratch);
}

void interpreter_process_substitutions_end(Shell* restrict shell, size_t mark)
{
    for (size_t i = mark; i < shell->procsub_count; ++i) {
        close(shell->procsub_fds[i]);
    }
    // reap the ones that finished (usually all of them by now): like bash, the shell doesn't wait for the others
    for (size_t i = mark; i < shell->procsub_count; ++i) {
        int st;
        if (waitpid(shell->procsub_pids[i], &st, WNOHANG) > 0) {
            jobs_remember(&shell->pcs, shell->procsub_pids[i], st); // for wait $!
        }
    }
    shell->procsub_count = mark;
}
