/* Copyright ncsh (C) by Alex Eski 2025 */
/* exec.c: runs the syntax tree from parse.c.
 *
 * Every node returns its exit status. Expansions are done when a command runs, into a copy of the scratch arena that
 * is dropped when the command finishes, so loops can run any number of times. break, continue, return and exit set
 * flags in Exec that unwind the nodes between them and the loop, function, or top level they apply to.
 */

#define _POSIX_C_SOURCE 200809L

#include <assert.h>
#include <errno.h>
#include <fcntl.h>
#include <fnmatch.h>
#include <regex.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#include "../alias.h"
#include "../defines.h"
#include "../signals.h"
#include "../ttyio/ttyio.h"
#include "../vars.h"
#include "builtins.h"
#include "exec.h"
#include "interpreter.h"
#include "lex.h"
#include "printf.h"
#include "test.h"
#include "word.h"

extern char** environ;

/* vm_child_pid: the foreground job, signals are forwarded to it (signals.h, main.c). Negative for a process group. */
extern sig_atomic_t vm_child_pid;

/* vm_output_fd: where builtins write their output. Pipes and redirections are on file descriptor 1 itself. */
int vm_output_fd = STDOUT_FILENO;

/* Func_Table
 * The shell's functions. Bodies are copied into the shell arena, they outlive the line that defined them.
 */
typedef struct Func_Table {
    Str* names;
    Node** bodies;
    size_t count;
    size_t capacity;
} Func_Table;

/* Saved_Var
 * A variable's value before local or a NAME=value prefix changed it, restored afterwards.
 */
typedef struct Saved_Var Saved_Var;
struct Saved_Var {
    Str name;
    bool had_value;
    Var value;
    char* env; // the environment's value when the variable was exported, NULL when it wasn't
    Saved_Var* next;
};

typedef struct {
    Shell* sh;
    bool forked;      // in a child process (pipeline, subshell, background job): no job control
    int loop_depth;
    int breaks;       // break N: loops left to break out of
    int continues;    // continue N: > 0 while unwinding to the loop to continue
    bool returning;   // return: unwinding to the function call
    int return_status;
    int func_depth;
    int no_errexit;   // > 0 in conditions (if, while, && ...): set -e doesn't apply to failures there
    bool aborted;     // an expansion error in interactive mode: the rest of the line doesn't run
    Saved_Var* locals; // local variables of the functions running, innermost first
} Exec;

#define EXEC_MAX_FUNC_DEPTH 1000

[[nodiscard]]
static inline bool exec_stopping(Exec* restrict ex)
{
    return ex->breaks || ex->continues || ex->returning || ex->aborted || ex->sh->exit_requested;
}

static int exec_node(Exec* restrict ex, Node* restrict n, Arena scratch);

/* Exit statuses */

[[nodiscard]]
static int exec_status_normalize(int status)
{
    if (status == EXIT_SYNTAX_ERROR) {
        return 2;
    }
    if (status < 0) {
        return EXIT_FAILURE;
    }
    return status & 0xFF;
}

/* exec_expand_words
 * Brace expansion, then word expansion, of each word into out. Returns: false when expansion failed.
 */
[[nodiscard]]
static bool exec_expand_words(Shell* restrict sh, Str* restrict words, size_t count, Fields* restrict out,
                              Arena* restrict scratch)
{
    for (size_t i = 0; i < count; ++i) {
        if (!memchr(words[i].value, '{', words[i].length - 1)) {
            if (!word_expand(words[i], WF_NONE, sh, scratch, out)) {
                return false;
            }
            continue;
        }
        Str* braced;
        size_t n = word_braces(words[i], scratch, &braced);
        for (size_t k = 0; k < n; ++k) {
            if (!word_expand(braced[k], WF_NONE, sh, scratch, out)) {
                return false;
            }
        }
    }
    return true;
}

/* exec_expansion_failed
 * Like ${X:?message}: the command doesn't run. Scripts stop, the interactive shell skips the rest of the line.
 */
[[nodiscard]]
static int exec_expansion_failed(Exec* restrict ex)
{
    int status = ex->sh->status ? ex->sh->status : EXIT_FAILURE;
    if (!ex->sh->interactive) {
        ex->sh->exit_requested = true;
    }
    else {
        ex->aborted = true;
    }
    return status;
}

/* Variables */

static void var_save(Exec* restrict ex, Str name, Saved_Var** restrict list)
{
    Saved_Var* s = arena_malloc(&ex->sh->arena, 1, Saved_Var);
    s->name = *estrdup(&name, &ex->sh->arena);
    Var* v = vars_get(ex->sh->vars, name);
    s->had_value = v != NULL;
    if (v) {
        s->value = *v;
    }
    const char* env = getenv(s->name.value);
    if (env) {
        size_t len = strlen(env);
        s->env = arena_malloc(&ex->sh->arena, len + 1, char);
        memcpy(s->env, env, len + 1);
    }
    s->next = *list;
    *list = s;
}

static void var_restore(Exec* restrict ex, Saved_Var* restrict s)
{
    Var* v = vars_add_or_get(ex->sh->vars, s->name, &ex->sh->arena);
    if (v) {
        *v = s->had_value ? s->value : (Var){0};
    }
    if (s->env) {
        setenv(s->name.value, s->env, 1);
    }
    else {
        unsetenv(s->name.value);
    }
}

/* vars_restore_to
 * Restore the saved variables down to (not including) mark.
 */
static void vars_restore_to(Exec* restrict ex, Saved_Var** restrict list, Saved_Var* mark)
{
    while (*list && *list != mark) {
        var_restore(ex, *list);
        *list = (*list)->next;
    }
}

/* assign_split
 * NAME=value into the name and the (unexpanded) value.
 */
static void assign_split(Str assign, Str* restrict name, Str* restrict value, Arena* restrict scratch)
{
    char* eq = memchr(assign.value, '=', assign.length - 1);
    assert(eq);
    size_t name_len = (size_t)(eq - assign.value);
    char* n = arena_malloc(scratch, name_len + 1, char);
    memcpy(n, assign.value, name_len);
    *name = (Str){.value = n, .length = name_len + 1};
    *value = (Str){.value = eq + 1, .length = assign.length - name_len - 1};
}

/* Functions */

[[nodiscard]]
static Node* func_find(Shell* restrict sh, Str name)
{
    Func_Table* t = sh->funcs;
    if (!t) {
        return NULL;
    }
    for (size_t i = 0; i < t->count; ++i) {
        if (estrcmp(t->names[i], name)) {
            return t->bodies[i];
        }
    }
    return NULL;
}

bool exec_is_function(Shell* restrict shell, Str name)
{
    return func_find(shell, name) != NULL;
}

void exec_unset_function(Shell* restrict shell, Str name)
{
    Func_Table* t = shell->funcs;
    if (!t) {
        return;
    }
    for (size_t i = 0; i < t->count; ++i) {
        if (estrcmp(t->names[i], name)) {
            t->names[i] = t->names[t->count - 1];
            t->bodies[i] = t->bodies[t->count - 1];
            --t->count;
            return;
        }
    }
}

static void func_define(Shell* restrict sh, Str name, Node* restrict body)
{
    if (!sh->funcs) {
        sh->funcs = arena_malloc(&sh->arena, 1, Func_Table);
    }
    Func_Table* t = sh->funcs;
    Node* copy = ast_copy(body, &sh->arena); // redefining doesn't free the old body: the arena can't free
    for (size_t i = 0; i < t->count; ++i) {
        if (estrcmp(t->names[i], name)) {
            t->bodies[i] = copy;
            return;
        }
    }
    if (t->count == t->capacity) {
        size_t capacity = t->capacity ? t->capacity * 2 : 16;
        Str* names = arena_malloc(&sh->arena, capacity, Str);
        Node** bodies = arena_malloc(&sh->arena, capacity, Node*);
        if (t->count) {
            memcpy(names, t->names, t->count * sizeof(Str));
            memcpy(bodies, t->bodies, t->count * sizeof(Node*));
        }
        t->names = names;
        t->bodies = bodies;
        t->capacity = capacity;
    }
    t->names[t->count] = *estrdup(&name, &sh->arena);
    t->bodies[t->count] = copy;
    ++t->count;
}

/* Redirections */

typedef struct {
    struct {
        int fd;
        int saved; // a copy of the original, -1 when fd wasn't open
    } fds[16];
    size_t count;
} Redir_Save;

static void redir_save_fd(Redir_Save* restrict save, int fd)
{
    if (!save) {
        return;
    }
    for (size_t i = 0; i < save->count; ++i) {
        if (save->fds[i].fd == fd) {
            return;
        }
    }
    if (save->count >= sizeof(save->fds) / sizeof(save->fds[0])) {
        return;
    }
    int saved = fcntl(fd, F_DUPFD_CLOEXEC, 10);
    save->fds[save->count].fd = fd;
    save->fds[save->count].saved = saved;
    ++save->count;
}

static void redirs_restore(Redir_Save* restrict save)
{
    fflush(stdout);
    fflush(stderr);
    for (size_t i = save->count; i-- > 0;) {
        if (save->fds[i].saved >= 0) {
            dup2(save->fds[i].saved, save->fds[i].fd);
            close(save->fds[i].saved);
        }
        else {
            close(save->fds[i].fd);
        }
    }
    save->count = 0;
}

/* redir_move
 * Put the open file descriptor fd on target.
 */
static void redir_move(int fd, int target, Redir_Save* restrict save)
{
    if (fd == target) {
        return;
    }
    redir_save_fd(save, target);
    dup2(fd, target);
    close(fd);
}

/* redir_content
 * A here-document or here-string: a file descriptor to read the text from. A pipe when it fits, a temporary file
 * otherwise (writing more than the pipe holds would block).
 */
[[nodiscard]]
static int redir_content(Str text)
{
    size_t len = text.length ? text.length - 1 : 0;
    if (len < 60000) {
        int fds[2];
        if (pipe(fds)) {
            return -1;
        }
        size_t written = 0;
        while (written < len) {
            ssize_t w = write(fds[1], text.value + written, len - written);
            if (w <= 0) {
                break;
            }
            written += (size_t)w;
        }
        close(fds[1]);
        return fds[0];
    }

    char path[] = "/tmp/ncsh-heredoc-XXXXXX";
    int fd = mkstemp(path);
    if (fd < 0) {
        return -1;
    }
    unlink(path);
    size_t written = 0;
    while (written < len) {
        ssize_t w = write(fd, text.value + written, len - written);
        if (w <= 0) {
            break;
        }
        written += (size_t)w;
    }
    lseek(fd, 0, SEEK_SET);
    return fd;
}

[[nodiscard]]
static bool redir_is_fd_number(const char* restrict s, int* restrict fd)
{
    if (!*s) {
        return false;
    }
    int n = 0;
    for (; *s; ++s) {
        if (*s < '0' || *s > '9' || n > 100000) {
            return false;
        }
        n = n * 10 + (*s - '0');
    }
    *fd = n;
    return true;
}

/* redirs_apply
 * Apply the redirections in order. save (NULL in a child that's about to exec) gets what's needed to undo them.
 * Returns: false on an error (printed).
 */
[[nodiscard]]
static bool redirs_apply(Exec* restrict ex, Redir* restrict redirs, Arena* restrict scratch, Redir_Save* restrict save)
{
    fflush(stdout);
    fflush(stderr);
    for (Redir* r = redirs; r; r = r->next) {
        Str target = r->target;
        if (r->type == R_HEREDOC) {
            if (!r->quoted) {
                Str* body = word_expand_heredoc(target, ex->sh, scratch);
                if (!body) {
                    return false;
                }
                target = *body;
            }
            int fd = redir_content(target);
            if (fd < 0) {
                tty_perror("ncsh: here-document");
                return false;
            }
            redir_move(fd, r->fd, save);
            continue;
        }

        Str* expanded = word_expand_str(target, WF_NONE, ex->sh, scratch);
        if (!expanded) {
            return false;
        }
        target = *expanded;

        if (r->type == R_HERESTRING) {
            Str with_newline = {.value = arena_malloc(scratch, target.length + 1, char), .length = target.length + 1};
            memcpy(with_newline.value, target.value, target.length - 1);
            with_newline.value[target.length - 1] = '\n';
            int fd = redir_content(with_newline);
            if (fd < 0) {
                tty_perror("ncsh: here-string");
                return false;
            }
            redir_move(fd, r->fd, save);
            continue;
        }

        if (r->type == R_DUP_IN || r->type == R_DUP_OUT) {
            int from;
            if (!strcmp(target.value, "-")) { // n>&- closes n
                redir_save_fd(save, r->fd);
                close(r->fd);
                continue;
            }
            if (redir_is_fd_number(target.value, &from)) {
                if (fcntl(from, F_GETFD) < 0) {
                    tty_fprintln(stderr, "ncsh: %s: bad file descriptor", target.value);
                    return false;
                }
                if (from != r->fd) {
                    redir_save_fd(save, r->fd);
                    dup2(from, r->fd);
                }
                continue;
            }
            if (r->type == R_DUP_IN || r->fd != 1) {
                tty_fprintln(stderr, "ncsh: %s: ambiguous redirect", target.value);
                return false;
            }
            // >&file is &>file, like bash
        }

        if (r->type == R_OUT && ex->sh->opt.noclobber) { // set -C: > doesn't overwrite a file, >| does
            struct stat st;
            if (!stat(target.value, &st) && S_ISREG(st.st_mode)) {
                tty_fprintln(stderr, "ncsh: %s: cannot overwrite existing file", target.value);
                return false;
            }
        }

        int flags;
        switch (r->type) {
        case R_IN: flags = O_RDONLY; break;
        case R_INOUT: flags = O_RDWR | O_CREAT; break;
        case R_APPEND:
        case R_APPEND_ERR: flags = O_WRONLY | O_CREAT | O_APPEND; break;
        default: flags = O_WRONLY | O_CREAT | O_TRUNC; break;
        }
        int fd = open(target.value, flags, 0666);
        if (fd < 0) {
            tty_fprintln(stderr, "ncsh: %s: %s", target.value, strerror(errno));
            return false;
        }
        if (r->type == R_OUT_ERR || r->type == R_APPEND_ERR || r->type == R_DUP_OUT) {
            redir_save_fd(save, STDERR_FILENO);
            dup2(fd, STDERR_FILENO);
            redir_move(fd, STDOUT_FILENO, save);
        }
        else {
            redir_move(fd, r->fd, save);
        }
    }
    return true;
}

/* Processes */

/* exec_wait_pid
 * Wait for pid to exit. Returns: its exit status, 128 + the signal number when a signal killed it.
 */
[[nodiscard]]
static int exec_wait_pid(pid_t pid)
{
    int s = 0;
    while (true) {
        pid_t r = waitpid(pid, &s, WUNTRACED);
        if (r == -1) {
            if (errno == EINTR) {
                continue;
            }
            tty_perror("ncsh: Error waiting for child process to exit");
            return EXIT_FAILURE;
        }
        if (WIFEXITED(s)) {
            return WEXITSTATUS(s);
        }
        if (WIFSIGNALED(s)) {
            return 128 + WTERMSIG(s);
        }
        if (WIFSTOPPED(s)) {
            continue; // stopped (Ctrl-Z): there's no job control to resume it, keep waiting like before
        }
        return EXIT_FAILURE;
    }
}

/* Foreground jobs
 * With job control (the interactive shell, not in a child), a foreground job gets its own process group and the
 * terminal. SIGINT and SIGQUIT are blocked while forking and waiting: they're meant for the job.
 */
typedef struct {
    bool active;
    sigset_t old_mask;
} Fg;

[[nodiscard]]
static inline bool exec_job_control(Exec* restrict ex)
{
    return ex->sh->interactive && !ex->forked;
}

static void fg_begin(Exec* restrict ex, Fg* restrict fg)
{
    fflush(stdout);
    fflush(stderr);
    fg->active = exec_job_control(ex);
    if (!fg->active) {
        return;
    }
    sigset_t block;
    sigemptyset(&block);
    sigaddset(&block, SIGINT);
    sigaddset(&block, SIGQUIT);
    sigprocmask(SIG_BLOCK, &block, &fg->old_mask);
}

static void fg_end(Exec* restrict ex, Fg* restrict fg)
{
    vm_child_pid = 0;
    if (!fg->active) {
        return;
    }
    tcsetpgrp(STDIN_FILENO, ex->sh->pgid);

    // the signals were meant for the job, not the shell
    sigset_t block;
    sigemptyset(&block);
    sigaddset(&block, SIGINT);
    sigaddset(&block, SIGQUIT);
    sigset_t pending;
    sigpending(&pending);
    if (sigismember(&pending, SIGINT) || sigismember(&pending, SIGQUIT)) {
        struct timespec timeout = {0, 0};
        siginfo_t info;
        while (sigtimedwait(&block, &info, &timeout) > 0) {
        }
    }
    sigprocmask(SIG_SETMASK, &fg->old_mask, NULL);
}

/* exec_fork
 * Fork a process for part of a job. pgid is the job's process group, 0 to start a new one (job control only).
 * Returns: like fork. In the child, ex is marked as forked.
 */
[[nodiscard]]
static pid_t exec_fork(Exec* restrict ex, Fg* restrict fg, pid_t pgid)
{
    pid_t pid = fork();
    if (pid < 0) {
        tty_perror("ncsh: Error when forking process");
        return pid;
    }
    if (pid == 0) {
        if (fg && fg->active) {
            setpgid(0, pgid);
            sigprocmask(SIG_SETMASK, &fg->old_mask, NULL);
        }
        signal_reset();
        ex->forked = true;
        return 0;
    }
    if (fg && fg->active) {
        setpgid(pid, pgid ? pgid : pid);
    }
    return pid;
}

/* exec_wait_job
 * Wait for the processes of a foreground job. Returns: the status of the last one.
 */
[[nodiscard]]
static int exec_wait_job(Exec* restrict ex, Fg* restrict fg, pid_t* restrict pids, size_t count)
{
    if (fg->active) {
        tcsetpgrp(STDIN_FILENO, pids[0]);
        vm_child_pid = -pids[0];
    }
    else {
        vm_child_pid = pids[count - 1];
    }
    // the status of the last command, or with set -o pipefail of the last one that failed
    int status = 0;
    for (size_t i = 0; i < count; ++i) {
        if (pids[i] > 0) {
            int s = exec_wait_pid(pids[i]);
            if (ex->sh->opt.pipefail) {
                status = s ? s : status;
            }
            else if (i == count - 1) {
                status = s;
            }
        }
    }
    return status;
}

/* exec_child_exit
 * End a forked child with status, without running the parent's atexit handlers.
 */
[[noreturn]]
static void exec_child_exit(int status)
{
    fflush(stdout);
    fflush(stderr);
    _exit(exec_status_normalize(status));
}

/* exec_argv
 * Replace the process with the command. 127 when it can't be found, 126 when it can't be run, like other shells.
 */
[[noreturn]]
static void exec_argv(Str* restrict argv, size_t argc, Arena* restrict scratch)
{
    char** args = estrtoarr(argv, argc, scratch);
    if (!args || !*args) {
        _exit(EXIT_FAILURE);
    }
#ifdef NCSH_FUZZ_NO_EXEC
    _exit(127); // fuzzers run their input: never as commands on the machine
#else
    execvp(*args, args);
    int exec_errno = errno;
    // not found in PATH (an entry that isn't a directory gives ENOTDIR), like bash
    bool not_found = exec_errno == ENOENT || (exec_errno == ENOTDIR && !strchr(*args, '/'));
    if (not_found && !strchr(*args, '/')) {
        tty_fprintln(stderr, "ncsh: %s: command not found", *args);
    }
    else {
        tty_fprintln(stderr, "ncsh: %s: %s", *args, strerror(exec_errno));
    }
    _exit(not_found ? 127 : 126);
#endif /* NCSH_FUZZ_NO_EXEC */
}

void exec_check_background(Processes* restrict pcs, bool report)
{
    int s;
    pid_t pid;
    while ((pid = waitpid(-1, &s, WNOHANG)) > 0) {
        size_t j;
        for (j = 0; j < pcs->job_number; ++j) {
            if (pcs->pids[j] == pid) {
                break;
            }
        }
        if (j == pcs->job_number || !(WIFEXITED(s) || WIFSIGNALED(s))) {
            continue; // not a background job, or still running (stopped)
        }

        if (report && WIFEXITED(s)) {
            tty_println("job [%zu] pid [%d]: exited with code %d", j + 1, pid, WEXITSTATUS(s));
        }
        else if (report) {
            tty_println("job [%zu] pid [%d]: killed by signal %d", j + 1, pid, WTERMSIG(s));
        }

        for (size_t k = j; k + 1 < pcs->job_number; ++k) {
            pcs->pids[k] = pcs->pids[k + 1];
        }
        --pcs->job_number;
    }
}

/* Builtins that need the executor */

static int exec_source_text(Exec* restrict ex, Str source, size_t line_base, Arena scratch);

[[nodiscard]]
static bool exec_parse_count(Str* restrict argv, size_t argc, const char* restrict name, int* restrict n)
{
    *n = 1;
    if (argc < 2) {
        return true;
    }
    char* end;
    long v = strtol(argv[1].value, &end, 10);
    if (*end || end == argv[1].value || v < 1) {
        tty_fprintln(stderr, "ncsh: %s: %s: loop count out of range", name, argv[1].value);
        return false;
    }
    *n = v > 100000 ? 100000 : (int)v;
    return true;
}

[[nodiscard]]
static int exec_builtin_loop_control(Exec* restrict ex, Str* restrict argv, size_t argc, bool is_break)
{
    int n;
    if (!exec_parse_count(argv, argc, argv[0].value, &n)) {
        return EXIT_FAILURE;
    }
    if (!ex->loop_depth) {
        // like bash: only meaningful in a loop, otherwise a no-op
        return EXIT_SUCCESS;
    }
    if (n > ex->loop_depth) {
        n = ex->loop_depth;
    }
    if (is_break) {
        ex->breaks = n;
    }
    else {
        ex->continues = n;
    }
    return EXIT_SUCCESS;
}

[[nodiscard]]
static int exec_builtin_return(Exec* restrict ex, Str* restrict argv, size_t argc)
{
    int status = ex->sh->status;
    if (argc > 1) {
        char* end;
        long v = strtol(argv[1].value, &end, 10);
        if (*end || end == argv[1].value) {
            tty_fprintln(stderr, "ncsh: return: %s: numeric argument required", argv[1].value);
            status = 2;
        }
        else {
            status = (int)(v & 0xFF);
        }
    }
    if (!ex->func_depth) {
        tty_fprintln(stderr, "ncsh: return: can only `return' from a function or sourced script");
        return EXIT_FAILURE;
    }
    ex->returning = true;
    ex->return_status = status;
    return status;
}

[[nodiscard]]
static int exec_builtin_local(Exec* restrict ex, Str* restrict argv, size_t argc, Arena* restrict scratch)
{
    if (!ex->func_depth) {
        tty_fprintln(stderr, "ncsh: local: can only be used in a function");
        return EXIT_FAILURE;
    }
    int status = EXIT_SUCCESS;
    for (size_t i = 1; i < argc; ++i) {
        Str arg = argv[i];
        Str name = arg, value = {0};
        char* eq = memchr(arg.value, '=', arg.length - 1);
        if (eq) {
            assign_split(arg, &name, &value, scratch);
        }
        bool valid = name.length > 1 && !(name.value[0] >= '0' && name.value[0] <= '9');
        for (size_t k = 0; valid && k + 1 < name.length; ++k) {
            char c = name.value[k];
            valid = (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '_';
        }
        if (!valid) {
            tty_fprintln(stderr, "ncsh: local: `%s': not a valid identifier", arg.value);
            status = EXIT_FAILURE;
            continue;
        }

        // saved once per function call: the innermost function's locals come first, up to its marker
        bool saved = false;
        for (Saved_Var* s = ex->locals; s && s->name.value; s = s->next) {
            if (estrcmp(s->name, name)) {
                saved = true;
                break;
            }
        }
        if (!saved) {
            var_save(ex, name, &ex->locals);
        }
        if (eq) {
            vars_set_str(ex->sh, name, value);
        }
        else if (!saved) {
            Var* v = vars_get(ex->sh->vars, name);
            if (v) {
                *v = (Var){0}; // local NAME: unset in the function until assigned, like bash
            }
        }
    }
    return status;
}

[[nodiscard]]
static int exec_builtin_eval(Exec* restrict ex, Str* restrict argv, size_t argc, Arena* restrict scratch)
{
    if (argc < 2) {
        return EXIT_SUCCESS;
    }
    Str* joined = estrsjoin(argv + 1, argc - 1, ' ', scratch);
    if (!joined) {
        return EXIT_SUCCESS;
    }
    return exec_source_text(ex, *joined, ex->sh->lineno, *scratch);
}

[[nodiscard]]
static int exec_builtin_source(Exec* restrict ex, Str* restrict argv, size_t argc, Arena* restrict scratch)
{
    if (argc < 2) {
        tty_fprintln(stderr, "ncsh: %s: filename argument required", argv[0].value);
        return 2;
    }
    const char* path = argv[1].value;
    char* found = NULL;
    if (!strchr(path, '/')) { // like bash: search PATH, then the current directory
        const char* env_path = getenv("PATH");
        if (env_path) {
            size_t plen = strlen(path);
            const char* p = env_path;
            while (*p && !found) {
                const char* colon = strchr(p, ':');
                size_t dlen = colon ? (size_t)(colon - p) : strlen(p);
                char* candidate = arena_malloc(scratch, dlen + plen + 2, char);
                memcpy(candidate, p, dlen);
                candidate[dlen] = '/';
                memcpy(candidate + dlen + 1, path, plen + 1);
                if (dlen && !access(candidate, R_OK)) {
                    found = candidate;
                }
                p = colon ? colon + 1 : p + dlen;
            }
        }
    }
    FILE* f = fopen(found ? found : path, "r");
    if (!f) {
        tty_fprintln(stderr, "ncsh: %s: %s", path, strerror(errno));
        return EXIT_FAILURE;
    }
    size_t capacity = 4096, len = 0;
    char* buf = arena_malloc(scratch, capacity, char);
    size_t r;
    while ((r = fread(buf + len, 1, capacity - len - 1, f)) > 0) {
        len += r;
        if (len + 1 >= capacity) {
            char* grown = arena_malloc(scratch, capacity * 2, char);
            memcpy(grown, buf, len);
            buf = grown;
            capacity *= 2;
        }
    }
    fclose(f);
    buf[len] = 0;

    // arguments after the file are its positional parameters while it runs
    Str* saved_params = ex->sh->params;
    size_t saved_count = ex->sh->params_count;
    if (argc > 2) {
        ex->sh->params = argv + 2;
        ex->sh->params_count = argc - 2;
    }
    ++ex->func_depth; // return works in a sourced file
    int status = exec_source_text(ex, (Str){.value = buf, .length = len + 1}, 1, *scratch);
    --ex->func_depth;
    if (ex->returning) {
        ex->returning = false;
        status = ex->return_status;
    }
    if (argc > 2) {
        ex->sh->params = saved_params;
        ex->sh->params_count = saved_count;
    }
    return status;
}

[[nodiscard]]
static char* exec_find_in_path(const char* restrict name, Arena* restrict scratch)
{
    if (strchr(name, '/')) {
        return access(name, X_OK) ? NULL : (char*)name;
    }
    const char* env_path = getenv("PATH");
    if (!env_path) {
        return NULL;
    }
    size_t nlen = strlen(name);
    const char* p = env_path;
    while (*p) {
        const char* colon = strchr(p, ':');
        size_t dlen = colon ? (size_t)(colon - p) : strlen(p);
        char* candidate = arena_malloc(scratch, dlen + nlen + 2, char);
        memcpy(candidate, dlen ? p : ".", dlen ? dlen : 1);
        size_t base = dlen ? dlen : 1;
        candidate[base] = '/';
        memcpy(candidate + base + 1, name, nlen + 1);
        if (!access(candidate, X_OK)) {
            return candidate;
        }
        if (!colon) {
            break;
        }
        p = colon + 1;
    }
    return NULL;
}

static const char* exec_reserved_words[] = {"if",   "then",  "else", "elif",     "fi", "do", "done", "while", "until",
                                            "for",  "in",    "case", "esac",     "{",  "}",  "!",    "[[",    "]]",
                                            "function", "select", "time", "coproc"};

static const char* exec_own_builtins[] = {"break", "continue", "return", "local", "eval",   ".",    "source",
                                          "exec",  "command",  "type",   ":",     "test",   "[",    "wait",
                                          "export", "read",    "readonly", "printf"};

[[nodiscard]]
static bool exec_is_own_builtin(Str name)
{
    for (size_t i = 0; i < sizeof(exec_own_builtins) / sizeof(exec_own_builtins[0]); ++i) {
        if (!strcmp(name.value, exec_own_builtins[i])) {
            return true;
        }
    }
    return false;
}

[[nodiscard]]
static int exec_builtin_type(Exec* restrict ex, Str* restrict argv, size_t argc, Arena* restrict scratch)
{
    int status = EXIT_SUCCESS;
    for (size_t i = 1; i < argc; ++i) {
        Str name = argv[i];
        bool reserved = false;
        for (size_t k = 0; k < sizeof(exec_reserved_words) / sizeof(exec_reserved_words[0]); ++k) {
            reserved |= !strcmp(name.value, exec_reserved_words[k]);
        }
        Str alias = alias_check(name);
        if (alias.length) {
            tty_println("%s is aliased to `%s'", name.value, alias.value);
        }
        else if (reserved) {
            tty_println("%s is a shell keyword", name.value);
        }
        else if (func_find(ex->sh, name)) {
            tty_println("%s is a function", name.value);
        }
        else if (exec_is_own_builtin(name) || builtins_is(name)) {
            tty_println("%s is a shell builtin", name.value);
        }
        else {
            char* path = exec_find_in_path(name.value, scratch);
            if (path) {
                tty_println("%s is %s", name.value, path);
            }
            else {
                tty_fprintln(stderr, "ncsh: type: %s: not found", name.value);
                status = EXIT_FAILURE;
            }
        }
    }
    fflush(stdout);
    return status;
}

static int exec_command(Exec* restrict ex, Str* restrict argv, size_t argc, Str* restrict names,
                        Str* restrict values, size_t assigns, Redir* restrict redirs, Arena scratch, bool no_fork,
                        bool skip_functions);

/* exec_builtin_wait
 * wait [PID...]: wait for background jobs, all of them without arguments. The status is the last one's.
 */
[[nodiscard]]
static int exec_builtin_wait(Exec* restrict ex, Str* restrict argv, size_t argc)
{
    Processes* pcs = &ex->sh->pcs;
    int status = EXIT_SUCCESS;
    if (argc < 2) {
        for (size_t i = 0; i < pcs->job_number; ++i) {
            status = exec_wait_pid(pcs->pids[i]);
        }
        pcs->job_number = 0;
        return status;
    }
    for (size_t i = 1; i < argc; ++i) {
        char* end;
        long pid = strtol(argv[i].value, &end, 10);
        if (*end || pid <= 0) {
            tty_fprintln(stderr, "ncsh: wait: `%s': not a pid", argv[i].value);
            status = 2;
            continue;
        }
        size_t j = 0;
        while (j < pcs->job_number && pcs->pids[j] != (pid_t)pid) {
            ++j;
        }
        if (j == pcs->job_number) {
            tty_fprintln(stderr, "ncsh: wait: pid %ld is not a child of this shell", pid);
            status = 127;
            continue;
        }
        status = exec_wait_pid((pid_t)pid);
        for (size_t k = j; k + 1 < pcs->job_number; ++k) {
            pcs->pids[k] = pcs->pids[k + 1];
        }
        --pcs->job_number;
    }
    return status;
}

[[nodiscard]]
static bool exec_is_name(Str name)
{
    if (name.length < 2 || (name.value[0] >= '0' && name.value[0] <= '9')) {
        return false;
    }
    for (size_t i = 0; i + 1 < name.length; ++i) {
        char c = name.value[i];
        if (!((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '_')) {
            return false;
        }
    }
    return true;
}

/* exec_builtin_export
 * export NAME[=VALUE]...: put variables in the environment of the commands the shell runs. export -p lists them.
 */
[[nodiscard]]
static int exec_builtin_export(Exec* restrict ex, Str* restrict argv, size_t argc, Arena* restrict scratch)
{
    size_t i = 1;
    if (i < argc && !strcmp(argv[i].value, "-p")) {
        ++i;
    }
    if (i >= argc) {
        for (char** e = environ; *e; ++e) {
            const char* eq = strchr(*e, '=');
            if (eq) {
                tty_println("declare -x %.*s=\"%s\"", (int)(eq - *e), *e, eq + 1);
            }
        }
        fflush(stdout);
        return EXIT_SUCCESS;
    }
    int status = EXIT_SUCCESS;
    for (; i < argc; ++i) {
        Str name = argv[i], value = {0};
        bool has_value = memchr(argv[i].value, '=', argv[i].length - 1) != NULL;
        if (has_value) {
            assign_split(argv[i], &name, &value, scratch);
        }
        if (!exec_is_name(name)) {
            tty_fprintln(stderr, "ncsh: export: `%s': not a valid identifier", argv[i].value);
            status = EXIT_FAILURE;
            continue;
        }
        if (has_value) {
            vars_set_str(ex->sh, name, value);
            setenv(name.value, value.value, 1);
            continue;
        }
        Var* v = vars_get(ex->sh->vars, name);
        if (v && v->type == V_STR) {
            setenv(name.value, v->val.s.value, 1);
        }
        else if (v && v->type == V_NUM) {
            setenv(name.value, numtostr(v->val.n, scratch)->value, 1);
        }
    }
    return status;
}

/* exec_builtin_readonly
 * readonly NAME[=VALUE]...: the variables can't be assigned or unset anymore. readonly -p lists them.
 */
[[nodiscard]]
static int exec_builtin_readonly(Exec* restrict ex, Str* restrict argv, size_t argc, Arena* restrict scratch)
{
    size_t i = 1;
    if (i < argc && !strcmp(argv[i].value, "-p")) {
        ++i;
    }
    Vars* vars = ex->sh->vars;
    if (i >= argc) {
        for (size_t k = 0; k < var_size; ++k) {
            Var* v = &vars->vals[k];
            if (vars->keys[k].value && v->readonly) {
                if (v->type == V_STR) {
                    tty_println("declare -r %s=\"%s\"", vars->keys[k].value, v->val.s.value);
                }
                else {
                    tty_println("declare -r %s", vars->keys[k].value);
                }
            }
        }
        fflush(stdout);
        return EXIT_SUCCESS;
    }
    int status = EXIT_SUCCESS;
    for (; i < argc; ++i) {
        Str name = argv[i], value = {0};
        bool has_value = memchr(argv[i].value, '=', argv[i].length - 1) != NULL;
        if (has_value) {
            assign_split(argv[i], &name, &value, scratch);
        }
        if (!exec_is_name(name)) {
            tty_fprintln(stderr, "ncsh: readonly: `%s': not a valid identifier", argv[i].value);
            status = EXIT_FAILURE;
            continue;
        }
        if (has_value && !vars_set_str(ex->sh, name, value)) {
            status = EXIT_FAILURE;
            continue;
        }
        Var* v = vars_add_or_get(vars, name, &ex->sh->arena);
        if (v) {
            if (v->type == V_EMPTY) {
                *v = Var_s(Str_Lit("")); // readonly NAME without a value: set to nothing, like an empty value
                v->type = V_EMPTY;
            }
            v->readonly = true;
        }
    }
    return status;
}

/* exec_builtin_read
 * read [-r] [-p PROMPT] [NAME...]: read a line from standard input, split it on IFS into the names (the last one gets
 * the rest of the line), REPLY without names. A backslash escapes the next character unless -r. 1 when the input
 * ends before a newline (the names are still set), like bash.
 * Reads a byte at a time, so the rest of the input is left for the commands after it.
 */
[[nodiscard]]
static int exec_builtin_read(Exec* restrict ex, Str* restrict argv, size_t argc, Arena* restrict scratch)
{
    bool raw = false;
    size_t i = 1;
    while (i < argc && argv[i].value[0] == '-' && argv[i].value[1]) {
        if (!strcmp(argv[i].value, "--")) {
            ++i;
            break;
        }
        if (!strcmp(argv[i].value, "-r")) {
            raw = true;
        }
        else if (!strcmp(argv[i].value, "-p") && i + 1 < argc) {
            if (isatty(STDIN_FILENO)) {
                tty_fprint(stderr, "%s", argv[++i].value);
                fflush(stderr);
            }
            else {
                ++i;
            }
        }
        else {
            tty_fprintln(stderr, "ncsh: read: %s: invalid option", argv[i].value);
            return 2;
        }
        ++i;
    }

    size_t capacity = 128, len = 0;
    char* line = arena_malloc(scratch, capacity, char);
    bool* escaped = arena_malloc(scratch, capacity, bool); // escaped characters aren't split on
    bool got_newline = false;
    while (true) {
        char c;
        ssize_t r = read(STDIN_FILENO, &c, 1);
        if (r < 0 && errno == EINTR) {
            continue;
        }
        if (r <= 0) {
            break;
        }
        bool esc = false;
        if (c == '\\' && !raw) {
            r = read(STDIN_FILENO, &c, 1);
            if (r <= 0) {
                break;
            }
            if (c == '\n') {
                continue; // a line continuation
            }
            esc = true;
        }
        else if (c == '\n') {
            got_newline = true;
            break;
        }
        if (len + 1 >= capacity) {
            char* grown = arena_malloc(scratch, capacity * 2, char);
            bool* grown_esc = arena_malloc(scratch, capacity * 2, bool);
            memcpy(grown, line, len);
            memcpy(grown_esc, escaped, len * sizeof(bool));
            line = grown;
            escaped = grown_esc;
            capacity *= 2;
        }
        escaped[len] = esc;
        line[len++] = c;
    }
    line[len] = 0;

    Str ifs = Str_Lit(" \t\n");
    Var* ifs_var = vars_get(ex->sh->vars, Str_Lit("IFS"));
    if (ifs_var && ifs_var->type == V_STR) {
        ifs = ifs_var->val.s;
    }
    else if (getenv("IFS")) {
        ifs = (Str){.value = getenv("IFS"), .length = strlen(getenv("IFS")) + 1};
    }
    size_t ifs_len = ifs.length ? ifs.length - 1 : 0;
#define READ_IS_IFS(k) (!escaped[k] && ifs_len && memchr(ifs.value, line[k], ifs_len))
#define READ_IS_IFS_WS(k) (READ_IS_IFS(k) && (line[k] == ' ' || line[k] == '\t' || line[k] == '\n'))

    size_t names = argc > i ? argc - i : 0;
    if (!names) { // REPLY gets the line as it is
        vars_set_str(ex->sh, Str_Lit("REPLY"), (Str){.value = line, .length = len + 1});
        return got_newline ? EXIT_SUCCESS : EXIT_FAILURE;
    }

    size_t pos = 0;
    while (pos < len && READ_IS_IFS_WS(pos)) {
        ++pos;
    }
    for (size_t n = 0; n < names; ++n) {
        Str name = argv[i + n];
        if (!exec_is_name(name)) {
            tty_fprintln(stderr, "ncsh: read: `%s': not a valid identifier", name.value);
            return EXIT_FAILURE;
        }
        size_t start = pos;
        size_t end = pos;
        if (n + 1 == names) { // the last name: the rest, without trailing IFS whitespace
            end = len;
            while (end > start && READ_IS_IFS_WS(end - 1)) {
                --end;
            }
            pos = len;
        }
        else {
            while (end < len && !READ_IS_IFS(end)) {
                ++end;
            }
            pos = end;
            while (pos < len && READ_IS_IFS_WS(pos)) {
                ++pos;
            }
            if (pos < len && READ_IS_IFS(pos)) { // one non-whitespace separator
                ++pos;
                while (pos < len && READ_IS_IFS_WS(pos)) {
                    ++pos;
                }
            }
        }
        char* v = arena_malloc(scratch, end - start + 1, char);
        memcpy(v, line + start, end - start);
        v[end - start] = 0;
        vars_set_str(ex->sh, name, (Str){.value = v, .length = end - start + 1});
    }
#undef READ_IS_IFS
#undef READ_IS_IFS_WS
    return got_newline ? EXIT_SUCCESS : EXIT_FAILURE;
}

/* exec_own_builtin
 * The builtins that need the executor. Returns false when argv[0] isn't one of them.
 */
[[nodiscard]]
static bool exec_own_builtin(Exec* restrict ex, Str* restrict argv, size_t argc, Arena* restrict scratch,
                             int* restrict status)
{
    const char* name = argv[0].value;
    if (!strcmp(name, ":")) {
        *status = EXIT_SUCCESS;
    }
    else if (!strcmp(name, "test") || !strcmp(name, "[")) {
        *status = test_builtin(argv, argc);
    }
    else if (!strcmp(name, "break") || !strcmp(name, "continue")) {
        *status = exec_builtin_loop_control(ex, argv, argc, name[0] == 'b');
    }
    else if (!strcmp(name, "return")) {
        *status = exec_builtin_return(ex, argv, argc);
    }
    else if (!strcmp(name, "local")) {
        *status = exec_builtin_local(ex, argv, argc, scratch);
    }
    else if (!strcmp(name, "eval")) {
        *status = exec_builtin_eval(ex, argv, argc, scratch);
    }
    else if (!strcmp(name, ".") || !strcmp(name, "source")) {
        *status = exec_builtin_source(ex, argv, argc, scratch);
    }
    else if (!strcmp(name, "type")) {
        *status = exec_builtin_type(ex, argv, argc, scratch);
    }
    else if (!strcmp(name, "command")) { // command NAME ARGS: skip functions (and aliases, already expanded)
        size_t skip = 1;
        bool describe = false;
        while (skip < argc && argv[skip].value[0] == '-' && argv[skip].value[1]) {
            if (!strcmp(argv[skip].value, "--")) {
                ++skip;
                break;
            }
            describe |= strchr(argv[skip].value, 'v') || strchr(argv[skip].value, 'V');
            ++skip;
        }
        if (skip >= argc) {
            *status = EXIT_SUCCESS;
        }
        else if (describe) {
            Str name_str = argv[skip];
            if (exec_is_own_builtin(name_str) || builtins_is(name_str) || func_find(ex->sh, name_str)) {
                tty_println("%s", name_str.value);
                *status = EXIT_SUCCESS;
            }
            else {
                char* path = exec_find_in_path(name_str.value, scratch);
                if (path) {
                    tty_println("%s", path);
                }
                *status = path ? EXIT_SUCCESS : EXIT_FAILURE;
            }
            fflush(stdout);
        }
        else {
            *status = exec_command(ex, argv + skip, argc - skip, NULL, NULL, 0, NULL, *scratch, false, true);
        }
    }
    else if (!strcmp(name, "wait")) {
        *status = exec_builtin_wait(ex, argv, argc);
    }
    else if (!strcmp(name, "export")) {
        *status = exec_builtin_export(ex, argv, argc, scratch);
    }
    else if (!strcmp(name, "printf")) {
        fflush(stdout);
        *status = printf_builtin(argv, argc, ex->sh, scratch);
    }
    else if (!strcmp(name, "readonly")) {
        *status = exec_builtin_readonly(ex, argv, argc, scratch);
    }
    else if (!strcmp(name, "read")) {
        *status = exec_builtin_read(ex, argv, argc, scratch);
    }
    else if (!strcmp(name, "exec")) {
        if (argc < 2) { // exec with only redirections: they stay, handled by the caller
            *status = EXIT_SUCCESS;
        }
        else {
            fflush(stdout);
            fflush(stderr);
            exec_argv(argv + 1, argc - 1, scratch);
        }
    }
    else {
        return false;
    }
    return true;
}

/* Simple commands */

/* exec_call
 * Run a function: its arguments are the positional parameters while it runs.
 */
[[nodiscard]]
static int exec_call(Exec* restrict ex, Node* restrict body, Str* restrict argv, size_t argc, Arena scratch)
{
    if (ex->func_depth >= EXEC_MAX_FUNC_DEPTH) {
        tty_fprintln(stderr, "ncsh: %s: maximum function nesting level exceeded (%d)", argv[0].value,
                     EXEC_MAX_FUNC_DEPTH);
        return EXIT_FAILURE;
    }
    Shell* sh = ex->sh;
    Str* saved_params = sh->params;
    size_t saved_count = sh->params_count;
    sh->params = argv + 1;
    sh->params_count = argc - 1;

    // a marker for this call's locals: local stops looking for an existing one at it
    Saved_Var* marker = arena_malloc(&scratch, 1, Saved_Var);
    *marker = (Saved_Var){.next = ex->locals};
    Saved_Var* outer = ex->locals;
    ex->locals = marker;
    int saved_loop_depth = ex->loop_depth;
    ex->loop_depth = 0; // break in a function doesn't reach the caller's loops

    ++ex->func_depth;
    int status = exec_node(ex, body, scratch);
    --ex->func_depth;
    if (ex->returning) {
        ex->returning = false;
        status = ex->return_status;
    }
    ex->breaks = 0;
    ex->continues = 0;
    ex->loop_depth = saved_loop_depth;

    vars_restore_to(ex, &ex->locals, marker);
    ex->locals = outer;
    sh->params = saved_params;
    sh->params_count = saved_count;
    return status;
}

/* exec_external
 * Run a program: in a child process, or in this one when it's a child that has nothing else to do (no_fork).
 */
[[nodiscard]]
static int exec_external(Exec* restrict ex, Str* restrict argv, size_t argc, Str* restrict names,
                         Str* restrict values, size_t assigns, Redir* restrict redirs, Arena scratch, bool no_fork)
{
    Fg fg = {0};
    pid_t pid = 0;
    if (!no_fork) {
        fg_begin(ex, &fg);
        pid = exec_fork(ex, &fg, 0);
        if (pid < 0) {
            fg_end(ex, &fg);
            return EXIT_FAILURE;
        }
    }
    if (pid == 0) {
        if (!redirs_apply(ex, redirs, &scratch, NULL)) {
            exec_child_exit(EXIT_FAILURE);
        }
        for (size_t i = 0; i < assigns; ++i) { // X=1 cmd: only in cmd's environment
            setenv(names[i].value, values[i].value ? values[i].value : "", 1);
        }
        exec_argv(argv, argc, &scratch);
    }
    int status = exec_wait_job(ex, &fg, &pid, 1);
    fg_end(ex, &fg);
    return status;
}

/* exec_command
 * Run a command whose words are expanded: a function, a builtin, or a program.
 */
static int exec_command(Exec* restrict ex, Str* restrict argv, size_t argc, Str* restrict names,
                        Str* restrict values, size_t assigns, Redir* restrict redirs, Arena scratch, bool no_fork,
                        bool skip_functions)
{
    Shell* sh = ex->sh;
    Node* func = skip_functions ? NULL : func_find(sh, argv[0]);
    bool own = exec_is_own_builtin(argv[0]);
    bool builtin = !func && !own && builtins_is(argv[0]);
    if (!func && !own && !builtin) {
        return exec_external(ex, argv, argc, names, values, assigns, redirs, scratch, no_fork);
    }

    // functions and builtins run in the shell: redirections and NAME=value prefixes are undone afterwards
    bool keep_redirs = own && !strcmp(argv[0].value, "exec") && argc == 1; // exec >file: for the rest of the shell
    Redir_Save save = {0};
    if (!redirs_apply(ex, redirs, &scratch, keep_redirs ? NULL : &save)) {
        redirs_restore(&save);
        return EXIT_FAILURE;
    }
    Saved_Var* prefixes = NULL;
    for (size_t i = 0; i < assigns; ++i) {
        var_save(ex, names[i], &prefixes);
        vars_set_str(sh, names[i], values[i]);
    }

    int status = EXIT_SUCCESS;
    if (func) {
        status = exec_call(ex, func, argv, argc, scratch);
    }
    else if (own) {
        (void)exec_own_builtin(ex, argv, argc, &scratch, &status);
    }
    else {
        (void)builtins_run(argv, argc, sh, &scratch, &status);
    }
    fflush(stdout);

    vars_restore_to(ex, &prefixes, NULL);
    redirs_restore(&save);
    return status;
}

/* xtrace_word
 * A word as set -x shows it: quoted when it has characters the shell would treat specially.
 */
static void xtrace_word(Str word)
{
    const char* w = word.value;
    bool plain = *w;
    for (const char* c = w; *c && plain; ++c) {
        plain = (*c >= 'a' && *c <= 'z') || (*c >= 'A' && *c <= 'Z') || (*c >= '0' && *c <= '9') ||
                strchr("_@%+=:,./-", *c);
    }
    if (plain) {
        fputs(w, stderr);
        return;
    }
    fputc('\'', stderr);
    for (const char* c = w; *c; ++c) {
        if (*c == '\'') {
            fputs("'\\''", stderr);
        }
        else {
            fputc(*c, stderr);
        }
    }
    fputc('\'', stderr);
}

/* xtrace
 * set -x: print what's about to run to stderr, after PS4 (+ by default).
 */
static void xtrace(Exec* restrict ex, const char* restrict prefix, Str* restrict names, Str* restrict values,
                   size_t assigns, Str* restrict words, size_t count, const char* restrict suffix, Arena scratch)
{
    Str ps4 = Str_Lit("+ ");
    Var* v = vars_get(ex->sh->vars, Str_Lit("PS4"));
    if (v && v->type == V_STR) {
        Str* expanded = word_expand_str(v->val.s, WF_NONE, ex->sh, &scratch);
        ps4 = expanded ? *expanded : v->val.s;
    }
    fflush(stdout);
    fputs(ps4.value, stderr);
    bool first = true;
    if (prefix) {
        fputs(prefix, stderr);
        first = false;
    }
    for (size_t i = 0; i < assigns; ++i) {
        if (!first) {
            fputc(' ', stderr);
        }
        first = false;
        fprintf(stderr, "%s=", names[i].value);
        if (values[i].length > 1) {
            xtrace_word(values[i]);
        }
    }
    for (size_t i = 0; i < count; ++i) {
        if (!first) {
            fputc(' ', stderr);
        }
        first = false;
        xtrace_word(words[i]);
    }
    if (suffix) {
        fputs(suffix, stderr);
    }
    fputc('\n', stderr);
    fflush(stderr);
}

/* exec_alias
 * The command name is an alias (and wasn't quoted): its words replace it.
 */
static void exec_alias(Fields* restrict f, Str raw, Arena* restrict scratch)
{
    if (!f->count || word_needs_expansion(raw)) {
        return;
    }
    Str alias = alias_check(f->strs[0]);
    if (!alias.length || alias.length < 2) {
        return;
    }
    // split the alias on blanks
    size_t words = 0;
    Str* parts = arena_malloc(scratch, alias.length + f->count + 1, Str);
    const char* a = alias.value;
    while (*a) {
        while (*a == ' ' || *a == '\t') {
            ++a;
        }
        if (!*a) {
            break;
        }
        const char* start = a;
        while (*a && *a != ' ' && *a != '\t') {
            ++a;
        }
        size_t len = (size_t)(a - start);
        char* w = arena_malloc(scratch, len + 1, char);
        memcpy(w, start, len);
        parts[words++] = (Str){.value = w, .length = len + 1};
    }
    if (!words) {
        return;
    }
    for (size_t i = 1; i < f->count; ++i) {
        parts[words++] = f->strs[i];
    }
    parts[words] = (Str){0};
    f->strs = parts;
    f->count = words;
    f->cap = words + 1;
}

[[nodiscard]]
static int exec_simple(Exec* restrict ex, Node* restrict n, Arena scratch, bool no_fork)
{
    Shell* sh = ex->sh;
    sh->cmdsub_ran = false;

    size_t assigns = n->cmd.assigns_count;
    Str* names = NULL;
    Str* values = NULL;
    if (assigns) {
        names = arena_malloc(&scratch, assigns, Str);
        values = arena_malloc(&scratch, assigns, Str);
        for (size_t i = 0; i < assigns; ++i) {
            Str raw;
            assign_split(n->cmd.assigns[i], &names[i], &raw, &scratch);
            Str* value = word_expand_str(raw, WF_ASSIGNMENT, sh, &scratch);
            if (!value) {
                return exec_expansion_failed(ex);
            }
            values[i] = *value;
        }
    }

    Fields f = {0};
    if (!exec_expand_words(sh, n->cmd.words, n->cmd.count, &f, &scratch)) {
        return exec_expansion_failed(ex);
    }
    if (n->cmd.count) {
        exec_alias(&f, n->cmd.words[0], &scratch);
    }
    if (sh->opt.xtrace) {
        xtrace(ex, NULL, names, values, assigns, f.strs, f.count, NULL, scratch);
    }

    if (!f.count) {
        // only assignments (and redirections): they're for the shell
        int status = sh->cmdsub_ran ? sh->cmdsub_status : EXIT_SUCCESS;
        for (size_t i = 0; i < assigns; ++i) {
            if (!vars_set_str(sh, names[i], values[i])) { // a readonly variable: like bash, a script stops
                sh->status = EXIT_FAILURE;
                return exec_expansion_failed(ex);
            }
        }
        if (n->redirs) {
            Redir_Save save = {0};
            if (!redirs_apply(ex, n->redirs, &scratch, &save)) {
                status = EXIT_FAILURE;
            }
            redirs_restore(&save);
        }
        return status;
    }

    return exec_command(ex, f.strs, f.count, names, values, assigns, n->redirs, scratch, no_fork, false);
}

/* Compound commands */

[[nodiscard]]
static int exec_pipeline(Exec* restrict ex, Node* restrict n, Arena scratch)
{
    size_t count = n->list.count;
    pid_t* pids = arena_malloc(&scratch, count, pid_t);
    Fg fg = {0};
    fg_begin(ex, &fg);

    int prev_read = -1;
    pid_t pgid = 0;
    for (size_t i = 0; i < count; ++i) {
        int fds[2] = {-1, -1};
        if (i + 1 < count && pipe(fds)) {
            tty_perror("ncsh: Error when piping process");
            break;
        }
        pid_t pid = exec_fork(ex, &fg, pgid);
        if (pid < 0) {
            if (fds[0] >= 0) {
                close(fds[0]);
                close(fds[1]);
            }
            break;
        }
        if (pid == 0) {
            if (prev_read >= 0) {
                dup2(prev_read, STDIN_FILENO);
                close(prev_read);
            }
            if (fds[1] >= 0) {
                dup2(fds[1], STDOUT_FILENO);
                close(fds[1]);
                close(fds[0]);
            }
            Node* item = n->list.items[i];
            int status = item->type == N_CMD ? exec_simple(ex, item, scratch, true) : exec_node(ex, item, scratch);
            exec_child_exit(status);
        }
        if (!pgid) {
            pgid = pid;
        }
        pids[i] = pid;
        if (prev_read >= 0) {
            close(prev_read);
        }
        if (fds[1] >= 0) {
            close(fds[1]);
        }
        prev_read = fds[0];
    }
    if (prev_read >= 0) {
        close(prev_read);
    }

    int status = pgid ? exec_wait_job(ex, &fg, pids, count) : EXIT_FAILURE;
    fg_end(ex, &fg);
    return status;
}

[[nodiscard]]
static int exec_background(Exec* restrict ex, Node* restrict n, Arena scratch)
{
    fflush(stdout);
    fflush(stderr);
    bool job_control = exec_job_control(ex);
    pid_t pid = fork();
    if (pid < 0) {
        tty_perror("ncsh: Error when forking process");
        return EXIT_FAILURE;
    }
    if (pid == 0) {
        if (job_control) {
            setpgid(0, 0);
        }
        signal_reset();
        ex->forked = true;
        Node* child = n->one.child;
        int status = child->type == N_CMD ? exec_simple(ex, child, scratch, true) : exec_node(ex, child, scratch);
        exec_child_exit(status);
    }

    if (job_control) {
        setpgid(pid, pid);
    }
    Processes* pcs = &ex->sh->pcs;
    if (pcs->job_number < NCSH_MAX_PROCESSES) { // past the limit the job runs but isn't tracked
        size_t job_number = ++pcs->job_number;
        if (ex->sh->interactive && !ex->forked) {
            tty_println("job [%zu] pid [%d]", job_number, pid);
        }
        pcs->pids[job_number - 1] = pid;
    }
    ex->sh->last_bg_pid = pid;
    return EXIT_SUCCESS;
}

[[nodiscard]]
static int exec_subshell(Exec* restrict ex, Node* restrict n, Arena scratch)
{
    Fg fg = {0};
    fg_begin(ex, &fg);
    pid_t pid = exec_fork(ex, &fg, 0);
    if (pid < 0) {
        fg_end(ex, &fg);
        return EXIT_FAILURE;
    }
    if (pid == 0) {
        if (!redirs_apply(ex, n->redirs, &scratch, NULL)) {
            exec_child_exit(EXIT_FAILURE);
        }
        ex->loop_depth = 0;
        int status = exec_node(ex, n->one.child, scratch);
        exec_child_exit(status);
    }
    int status = exec_wait_job(ex, &fg, &pid, 1);
    fg_end(ex, &fg);
    return status;
}

/* exec_loop_body
 * After a loop body ran: handle break and continue. Returns: true when the loop should stop.
 */
[[nodiscard]]
static bool exec_loop_stop(Exec* restrict ex)
{
    if (ex->breaks) {
        --ex->breaks;
        return true;
    }
    if (ex->continues) {
        if (--ex->continues > 0) {
            return true; // continue N: the outer loop continues
        }
        return false;
    }
    return ex->returning || ex->aborted || ex->sh->exit_requested;
}

[[nodiscard]]
static int exec_while(Exec* restrict ex, Node* restrict n, Arena scratch)
{
    int status = EXIT_SUCCESS;
    ++ex->loop_depth;
    while (true) {
        ++ex->no_errexit;
        int cond = exec_node(ex, n->loop.cond, scratch);
        --ex->no_errexit;
        if (exec_stopping(ex)) {
            if (exec_loop_stop(ex)) {
                break;
            }
            continue;
        }
        if ((cond == EXIT_SUCCESS) == (n->type == N_UNTIL)) {
            break;
        }
        status = exec_node(ex, n->loop.body, scratch);
        if (exec_stopping(ex) && exec_loop_stop(ex)) {
            break;
        }
    }
    --ex->loop_depth;
    return status;
}

[[nodiscard]]
static int exec_for(Exec* restrict ex, Node* restrict n, Arena scratch)
{
    Shell* sh = ex->sh;
    Fields words = {0};
    if (n->for_.has_in) {
        if (!exec_expand_words(sh, n->for_.words, n->for_.count, &words, &scratch)) {
            return exec_expansion_failed(ex);
        }
    }
    else { // for NAME; do: the positional parameters
        words.strs = sh->params;
        words.count = sh->params_count;
    }

    int status = EXIT_SUCCESS;
    ++ex->loop_depth;
    for (size_t i = 0; i < words.count; ++i) {
        if (sh->opt.xtrace) {
            char prefix[300];
            snprintf(prefix, sizeof(prefix), "for %s in", n->for_.name.value);
            xtrace(ex, prefix, NULL, NULL, 0, words.strs, words.count, NULL, scratch);
        }
        vars_set_str(sh, n->for_.name, words.strs[i]);
        status = exec_node(ex, n->for_.body, scratch);
        if (exec_stopping(ex) && exec_loop_stop(ex)) {
            break;
        }
    }
    --ex->loop_depth;
    return status;
}

[[nodiscard]]
static int exec_for_arith(Exec* restrict ex, Node* restrict n, Arena scratch)
{
    Shell* sh = ex->sh;
    int64_t v;
    if (!word_arith(n->for_arith.init, sh, &scratch, &v)) {
        return EXIT_FAILURE;
    }
    int status = EXIT_SUCCESS;
    ++ex->loop_depth;
    while (true) {
        Arena expr_scratch = scratch;
        if (!word_arith(n->for_arith.cond, sh, &expr_scratch, &v)) {
            status = EXIT_FAILURE;
            break;
        }
        if (!v) {
            break;
        }
        status = exec_node(ex, n->for_arith.body, scratch);
        if (exec_stopping(ex) && exec_loop_stop(ex)) {
            break;
        }
        expr_scratch = scratch;
        if (!word_arith(n->for_arith.step, sh, &expr_scratch, &v)) {
            status = EXIT_FAILURE;
            break;
        }
    }
    --ex->loop_depth;
    return status;
}

[[nodiscard]]
static int exec_case(Exec* restrict ex, Node* restrict n, Arena scratch)
{
    Str* word = word_expand_str(n->case_.word, WF_NONE, ex->sh, &scratch);
    if (!word) {
        return exec_expansion_failed(ex);
    }
    int status = EXIT_SUCCESS;
    bool fall = false;
    for (size_t i = 0; i < n->case_.count; ++i) {
        Case_Item* item = &n->case_.items[i];
        bool match = fall;
        for (size_t p = 0; !match && p < item->count; ++p) {
            Arena pattern_scratch = scratch;
            Str* pattern = word_expand_pattern(item->patterns[p], ex->sh, &pattern_scratch);
            if (!pattern) {
                return exec_expansion_failed(ex);
            }
            match = !fnmatch(pattern->value, word->value, 0);
        }
        if (!match) {
            continue;
        }
        status = item->body ? exec_node(ex, item->body, scratch) : EXIT_SUCCESS;
        if (exec_stopping(ex) || item->end == CASE_BREAK) {
            break;
        }
        fall = item->end == CASE_FALLTHROUGH;
    }
    return status;
}

/* [[ ]] */

typedef struct {
    Exec* ex;
    Str* words;
    size_t count;
    size_t pos;
    Arena* scratch;
    bool error;
} Cond;

[[nodiscard]]
static bool cond_at(Cond* restrict c, const char* restrict op)
{
    return c->pos < c->count && !strcmp(c->words[c->pos].value, op);
}

[[nodiscard]]
static Str cond_expand(Cond* restrict c, Str word)
{
    Str* s = word_expand_str(word, WF_NONE, c->ex->sh, c->scratch);
    if (!s) {
        c->error = true;
        return Str_Lit("");
    }
    return *s;
}

static int cond_or(Cond* restrict c, bool eval);

/* cond_primary
 * eval is false in a branch that isn't evaluated (false && ...): words aren't expanded, nothing runs.
 */
[[nodiscard]]
static int cond_primary(Cond* restrict c, bool eval)
{
    if (c->pos >= c->count) {
        tty_fprintln(stderr, "ncsh: [[: unexpected end of the expression");
        c->error = true;
        return 2;
    }
    if (cond_at(c, "(")) {
        ++c->pos;
        int r = cond_or(c, eval);
        if (!cond_at(c, ")")) {
            tty_fprintln(stderr, "ncsh: [[: expected `)'");
            c->error = true;
            return 2;
        }
        ++c->pos;
        return r;
    }

    Str first = c->words[c->pos];
    if (c->pos + 1 < c->count && test_is_unary(first.value) && !(c->pos + 2 < c->count &&
                                                                 test_is_binary(c->words[c->pos + 1].value))) {
        Str arg = c->words[c->pos + 1];
        c->pos += 2;
        if (!eval) {
            return 1;
        }
        return test_unary(first.value, cond_expand(c, arg).value);
    }

    if (c->pos + 2 < c->count + 0 && (test_is_binary(c->words[c->pos + 1].value) ||
                                      !strcmp(c->words[c->pos + 1].value, "=~"))) {
        const char* op = c->words[c->pos + 1].value;
        Str rhs = c->words[c->pos + 2];
        c->pos += 3;
        if (!eval) {
            return 1;
        }
        Str left = cond_expand(c, first);
        if (!strcmp(op, "==") || !strcmp(op, "=") || !strcmp(op, "!=")) {
            Str* pattern = word_expand_pattern(rhs, c->ex->sh, c->scratch);
            if (!pattern) {
                c->error = true;
                return 2;
            }
            bool match = !fnmatch(pattern->value, left.value, 0);
            return (op[0] == '!') == match ? 1 : 0;
        }
        if (!strcmp(op, "=~")) {
            Str re_text = cond_expand(c, rhs);
            regex_t re;
            if (regcomp(&re, re_text.value, REG_EXTENDED | REG_NOSUB)) {
                tty_fprintln(stderr, "ncsh: [[: %s: invalid regular expression", re_text.value);
                return 2;
            }
            int r = regexec(&re, left.value, 0, NULL, 0) ? 1 : 0;
            regfree(&re);
            return r;
        }
        if (op[0] == '-' && strcmp(op, "-nt") && strcmp(op, "-ot") && strcmp(op, "-ef")) {
            // -eq and the others: the operands are arithmetic expressions in [[ ]]
            int64_t a, b;
            if (!word_arith(first, c->ex->sh, c->scratch, &a) || !word_arith(rhs, c->ex->sh, c->scratch, &b)) {
                c->error = true;
                return 2;
            }
            char sa[32], sb[32];
            snprintf(sa, sizeof(sa), "%lld", (long long)a);
            snprintf(sb, sizeof(sb), "%lld", (long long)b);
            return test_binary(op, sa, sb);
        }
        return test_binary(op, left.value, cond_expand(c, rhs).value);
    }

    ++c->pos;
    if (!eval) {
        return 1;
    }
    return *cond_expand(c, first).value ? 0 : 1;
}

[[nodiscard]]
static int cond_not(Cond* restrict c, bool eval)
{
    if (cond_at(c, "!")) {
        ++c->pos;
        int r = cond_not(c, eval);
        return r == 2 ? 2 : !r;
    }
    return cond_primary(c, eval);
}

[[nodiscard]]
static int cond_and(Cond* restrict c, bool eval)
{
    int r = cond_not(c, eval);
    while (!c->error && cond_at(c, "&&")) {
        ++c->pos;
        int r2 = cond_not(c, eval && r == 0);
        if (eval && r == 0) {
            r = r2;
        }
    }
    return r;
}

static int cond_or(Cond* restrict c, bool eval)
{
    int r = cond_and(c, eval);
    while (!c->error && cond_at(c, "||")) {
        ++c->pos;
        int r2 = cond_and(c, eval && r != 0);
        if (eval && r != 0) {
            r = r2;
        }
    }
    return r;
}

[[nodiscard]]
static int exec_cond(Exec* restrict ex, Node* restrict n, Arena scratch)
{
    Cond c = {.ex = ex, .words = n->cond.words, .count = n->cond.count, .scratch = &scratch};
    int r = cond_or(&c, true);
    if (!c.error && c.pos < c.count) {
        tty_fprintln(stderr, "ncsh: [[: syntax error near `%s'", c.words[c.pos].value);
        return 2;
    }
    return c.error ? 2 : r;
}

/* exec_node */

[[nodiscard]]
static int exec_node_inner(Exec* restrict ex, Node* restrict n, Arena scratch)
{
    switch (n->type) {
    case N_CMD:
        return exec_simple(ex, n, scratch, false);
    case N_PIPE:
        return exec_pipeline(ex, n, scratch);
    case N_AND: {
        ++ex->no_errexit;
        int status = exec_node(ex, n->bin.left, scratch);
        --ex->no_errexit;
        if (status != EXIT_SUCCESS || exec_stopping(ex)) {
            return status;
        }
        return exec_node(ex, n->bin.right, scratch);
    }
    case N_OR: {
        ++ex->no_errexit;
        int status = exec_node(ex, n->bin.left, scratch);
        --ex->no_errexit;
        if (status == EXIT_SUCCESS || exec_stopping(ex)) {
            return status;
        }
        return exec_node(ex, n->bin.right, scratch);
    }
    case N_NOT: {
        ++ex->no_errexit;
        int status = exec_node(ex, n->one.child, scratch);
        --ex->no_errexit;
        return status == EXIT_SUCCESS ? EXIT_FAILURE : EXIT_SUCCESS;
    }
    case N_LIST: {
        int status = EXIT_SUCCESS;
        for (size_t i = 0; i < n->list.count && !exec_stopping(ex); ++i) {
            status = exec_node(ex, n->list.items[i], scratch);
        }
        return status;
    }
    case N_BG:
        return exec_background(ex, n, scratch);
    case N_IF: {
        ++ex->no_errexit;
        int cond = exec_node(ex, n->if_.cond, scratch);
        --ex->no_errexit;
        if (exec_stopping(ex)) {
            return cond;
        }
        if (cond == EXIT_SUCCESS) {
            return exec_node(ex, n->if_.then, scratch);
        }
        return n->if_.els ? exec_node(ex, n->if_.els, scratch) : EXIT_SUCCESS;
    }
    case N_WHILE:
    case N_UNTIL:
        return exec_while(ex, n, scratch);
    case N_FOR:
        return exec_for(ex, n, scratch);
    case N_FOR_ARITH:
        return exec_for_arith(ex, n, scratch);
    case N_CASE:
        return exec_case(ex, n, scratch);
    case N_GROUP:
        return exec_node(ex, n->one.child, scratch);
    case N_SUBSHELL:
        return exec_subshell(ex, n, scratch);
    case N_ARITH: {
        int64_t v;
        if (ex->sh->opt.xtrace) {
            xtrace(ex, "((", NULL, NULL, 0, &n->arith.expr, 1, " ))", scratch);
        }
        if (!word_arith(n->arith.expr, ex->sh, &scratch, &v)) {
            return EXIT_FAILURE;
        }
        return v ? EXIT_SUCCESS : EXIT_FAILURE;
    }
    case N_COND:
        if (ex->sh->opt.xtrace) {
            xtrace(ex, "[[", NULL, NULL, 0, n->cond.words, n->cond.count, " ]]", scratch);
        }
        return exec_cond(ex, n, scratch);
    case N_FUNC:
        func_define(ex->sh, n->func.name, n->func.body);
        return EXIT_SUCCESS;
    }
    return EXIT_FAILURE;
}

static int exec_node(Exec* restrict ex, Node* restrict n, Arena scratch)
{
    if (!n) {
        return EXIT_SUCCESS;
    }
    // redirections on compound commands apply to everything inside them (a subshell applies its own)
    bool redirected = n->redirs && n->type != N_CMD && n->type != N_SUBSHELL && n->type != N_FUNC;
    Redir_Save save = {0};
    if (redirected && !redirs_apply(ex, n->redirs, &scratch, &save)) {
        redirs_restore(&save);
        ex->sh->status = EXIT_FAILURE;
        return EXIT_FAILURE;
    }

    if (n->line) {
        ex->sh->lineno = n->line;
    }
    int status = exec_node_inner(ex, n, scratch);

    if (redirected) {
        redirs_restore(&save);
    }
    // $? is the status of the last command, also inside lists and loops
    if (!ex->sh->exit_requested) {
        ex->sh->status = exec_status_normalize(status);
    }

    // set -e: a failing command (not a list or a compound command, whose failure came from one) exits
    if (status && ex->sh->opt.errexit && !ex->no_errexit && !exec_stopping(ex) &&
        (n->type == N_CMD || n->type == N_PIPE || n->type == N_SUBSHELL || n->type == N_ARITH || n->type == N_COND)) {
        ex->sh->exit_requested = true;
    }
    return exec_status_normalize(status);
}

/* exec_source_text
 * eval and .: parse and run text in this shell.
 */
static int exec_source_text(Exec* restrict ex, Str source, size_t line_base, Arena scratch)
{
    Lexemes lexemes = {0};
    lex(source, &lexemes, &scratch);
    if (lexemes.too_long) {
        tty_fprintln(stderr, "ncsh: input too long, the limit is %d characters", LEX_MAX_INPUT);
        return 2;
    }
    lexemes.line_base = line_base ? line_base : 1;
    Parser_Output parsed = parse(&lexemes, &scratch);
    if (parsed.parser_errno == PE_NOTHING) {
        return EXIT_SUCCESS;
    }
    if (parsed.parser_errno) {
        tty_fprintln(stderr, "ncsh: %s", parsed.msg);
        return 2;
    }
    return exec_node(ex, parsed.root, scratch);
}

int exec_run(Node* restrict root, Shell* restrict shell, Arena scratch)
{
    assert(root); assert(shell);
    if (shell->pcs.job_number > 0) {
        exec_check_background(&shell->pcs, shell->interactive);
    }

    Exec ex = {.sh = shell};
    (void)exec_node(&ex, root, scratch);
    if (shell->exit_requested) {
        return EXIT_SUCCESS_END;
    }
    return EXIT_SUCCESS;
}
