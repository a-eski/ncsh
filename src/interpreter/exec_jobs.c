/* Copyright ncsh (C) by Alex Eski 2027 */
/* exec_jobs.c: the builtins for jobs: wait, jobs, fg, bg, disown and kill */

#define _POSIX_C_SOURCE 200809L

#include <errno.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/wait.h>
#include <termios.h>
#include <unistd.h>

#include "../ttyio/ttyio.h"
#include "../vars.h"
#include "builtin_options.h"
#include "exec.h"
#include "exec_internal.h"
#include "jobs.h"
#include "scan.h"

static void exec_child_handler([[maybe_unused]] int sig)
{
}

/* Wait_Signals
 * While a builtin waits for jobs, signals are blocked except in sigsuspend: one that arrives before it isn't missed.
 */
typedef struct {
    sigset_t old_mask;
    struct sigaction old_chld;
    bool default_chld;
} Wait_Signals;

static void wait_signals_begin(Wait_Signals* restrict w)
{
    sigset_t all;
    sigfillset(&all);
    sigprocmask(SIG_SETMASK, &all, &w->old_mask);
    struct sigaction chld = {.sa_handler = exec_child_handler};
    sigemptyset(&chld.sa_mask);
    sigaction(SIGCHLD, NULL, &w->old_chld);
    w->default_chld = !(w->old_chld.sa_flags & SA_SIGINFO) && w->old_chld.sa_handler == SIG_DFL;
    if (w->default_chld) { // without a handler it doesn't end sigsuspend
        sigaction(SIGCHLD, &chld, NULL);
    }
}

static void wait_signals_end(Wait_Signals* restrict w)
{
    if (w->default_chld) {
        sigaction(SIGCHLD, &w->old_chld, NULL);
    }
    sigprocmask(SIG_SETMASK, &w->old_mask, NULL);
}

/* exec_wait_background
 * Wait for a background job to finish (wait, not job control: a stopped job keeps it waiting). Returns: its status, or
 * 128 + the signal that interrupted it.
 */
[[nodiscard]]
static int exec_wait_background(Processes* restrict pcs, Job* restrict job, bool* restrict interrupted)
{
    Wait_Signals masked;
    wait_signals_begin(&masked);
    int status = 0;
    for (size_t i = 0; i < job->count && !*interrupted;) {
        int st;
        pid_t r = job->done[i] ? 0 : waitpid(job->pids[i], &st, WNOHANG);
        if (r > 0) {
            (void)jobs_update(pcs, r, st);
        }
        if (job->done[i] || r == -1) { // -1: reaped elsewhere
            job->done[i] = true;
            ++i;
            continue;
        }
        int sig = shell_interrupted ? SIGINT : trap_signal_pending();
        if (sig) { // Ctrl-C or a signal with a trap ends the wait, the job goes on
            *interrupted = true;
            status = 128 + sig;
            continue;
        }
        sigsuspend(&masked.old_mask);
    }
    wait_signals_end(&masked);
    if (*interrupted) {
        return status;
    }
    status = jobs_status(job);
    pid_t last = job->count ? job->pids[job->count - 1] : 0;
    jobs_finish(pcs, job);
    if (last) {
        jobs_waited(pcs, last);
    }
    return status;
}

/* exec_wait_next
 * wait -n: for the next one of the jobs in args to end, of all jobs without any. One that ended and that wait hasn't
 * returned yet counts too, like in bash 5.3. id is set to its process id, 0 when there's none to wait for.
 */
[[nodiscard]]
static int exec_wait_next(Exec* restrict ex, Str* restrict args, size_t count, pid_t* restrict id,
                          bool* restrict interrupted)
{
    Processes* pcs = &ex->sh->pcs;
    Wait_Signals masked;
    wait_signals_begin(&masked);
    int status = 127;
    while (true) {
        jobs_poll(pcs);
        bool running = false;
        Finished* ended = count ? NULL : jobs_unwaited(pcs, 0);
        Job* done = NULL;
        for (size_t i = 0; i < (count ? count : pcs->count) && !ended && !done; ++i) {
            Job* job;
            if (!count) {
                job = pcs->jobs[i];
            }
            else if (args[i].value[0] == '%') {
                job = jobs_find_spec(pcs, args[i].value, NULL);
            }
            else {
                pid_t pid = (pid_t)strtol(args[i].value, NULL, 10);
                job = jobs_find_pid(pcs, pid);
                ended = job || pid <= 0 ? NULL : jobs_unwaited(pcs, pid);
            }
            if (job && job->state == JOB_DONE) {
                done = job;
            }
            running |= job != NULL;
        }
        if (done) {
            *id = done->pids[done->count - 1];
            status = jobs_status(done);
            jobs_finish(pcs, done);
            jobs_waited(pcs, *id);
            break;
        }
        if (ended) {
            *id = ended->pid;
            status = jobs_exit_status(ended->status);
            ended->unwaited = false;
            break;
        }
        int sig = shell_interrupted ? SIGINT : trap_signal_pending();
        if (sig || !running) {
            *interrupted = sig;
            status = sig ? 128 + sig : 127;
            break;
        }
        sigsuspend(&masked.old_mask);
    }
    wait_signals_end(&masked);
    return status;
}

/* exec_wait_pid
 * wait PID: for a job, or a process that ended before.
 */
[[nodiscard]]
static int exec_wait_pid(Exec* restrict ex, pid_t pid, bool* restrict interrupted)
{
    Processes* pcs = &ex->sh->pcs;
    int status;
    Job* job = jobs_find_pid(pcs, pid);
    if (!job && jobs_recall(pcs, pid, &status)) {
        jobs_waited(pcs, pid);
        return status;
    }
    int st;
    pid_t child = job ? 0 : waitpid(pid, &st, WNOHANG);
    if (child > 0) { // a process substitution that ended
        jobs_remember(pcs, child, st);
        return jobs_exit_status(st);
    }
    if (!job && !child) { // one that runs
        job = jobs_add(pcs, 0, &pid, 1, "", JOB_RUNNING);
    }
    if (!job) {
        tty_fprintln(stderr, "ncsh: wait: pid %ld is not a child of this shell", (long)pid);
        return 127;
    }
    return exec_wait_background(pcs, job, interrupted);
}

int exec_builtin_wait(Exec* restrict ex, Str* restrict argv, size_t argc, Arena*)
{
    Processes* pcs = &ex->sh->pcs;
    bool interrupted = false, next = false;
    Str var = {0};
    Builtin_Options o = {.argv = argv, .argc = argc, .letters = "fnp:", .next = 1};
    for (char c; (c = builtin_options_next(&o));) {
        switch (c) {
        case 'n': next = true; break;
        case 'p': var = o.value; break;
        default: break; // f: without it, a job that changes state would also end bash's wait
        }
    }
    if (o.failed) {
        return 2;
    }
    size_t i = o.next;
    if (var.value && (!scan_is_name(var) || !vars_unset(ex->sh, var))) {
        tty_fprintln(stderr, "ncsh: wait: `%s': not a valid identifier", var.value);
        return EXIT_FAILURE;
    }

    int status = EXIT_SUCCESS;
    pid_t id = 0;
    if (next) {
        status = exec_wait_next(ex, argv + i, argc - i, &id, &interrupted);
    }
    else if (i >= argc) {
        while (jobs_count(pcs)) {
            int rv = exec_wait_background(pcs, pcs->jobs[0], &interrupted);
            if (interrupted) {
                return rv;
            }
        }
        jobs_waited(pcs, 0);
    }
    for (; !next && i < argc && !interrupted; ++i) {
        const char* arg = argv[i].value;
        if (arg[0] == '%') {
            Job* job = jobs_find_spec(pcs, arg, "wait");
            id = job && job->count ? job->pids[job->count - 1] : 0;
            status = job ? exec_wait_background(pcs, job, &interrupted) : 127;
            continue;
        }
        char* end;
        long pid = strtol(arg, &end, 10);
        if (*end || pid <= 0) {
            tty_fprintln(stderr, "ncsh: wait: `%s': not a pid or valid job spec", arg);
            status = EXIT_FAILURE;
            continue;
        }
        id = (pid_t)pid;
        status = exec_wait_pid(ex, id, &interrupted);
    }
    if (var.value && id && !vars_set_num(ex->sh, var, id)) {
        return EXIT_FAILURE;
    }
    return status;
}

int exec_builtin_jobs(Exec* restrict ex, Str* restrict argv, size_t argc, Arena*)
{
    Processes* pcs = &ex->sh->pcs;
    bool long_format = false, pids_only = false;
    Builtin_Options o = {.argv = argv, .argc = argc, .letters = "lprs", .next = 1};
    for (char c; (c = builtin_options_next(&o));) {
        long_format |= c == 'l';
        pids_only |= c == 'p';
    }
    if (o.failed) {
        return 2;
    }
    size_t i = o.next;
    fflush(stdout);
    jobs_poll(pcs);
    int status = EXIT_SUCCESS;
    for (size_t k = 0; k < pcs->count; ++k) {
        Job* job = pcs->jobs[k];
        if (i < argc) {
            bool listed = false;
            for (size_t a = i; a < argc; ++a) {
                Job* wanted = jobs_find_spec(pcs, argv[a].value, "jobs");
                listed |= wanted == job;
            }
            if (!listed) {
                continue;
            }
        }
        if (pids_only) {
            tty_println("%d", job->pgid ? job->pgid : job->pids[0]);
        }
        else {
            jobs_print(pcs, job, stdout, long_format);
        }
    }
    jobs_notify(pcs, false); // shown as Done above, now gone
    return status;
}

[[nodiscard]]
static Job* exec_job_arg(Exec* restrict ex, Str* restrict argv, size_t argc, const char* restrict builtin)
{
    return jobs_find_spec(&ex->sh->pcs, argc > 1 ? argv[1].value : NULL, builtin);
}

/* job_signal
 * Send sig to a job: its process group with job control, otherwise each process.
 */
static int job_signal(Job* restrict job, int sig)
{
    if (job->pgid) {
        return kill(-job->pgid, sig);
    }
    int rv = 0;
    for (size_t i = 0; i < job->count; ++i) {
        if (!job->done[i] && kill(job->pids[i], sig)) {
            rv = -1;
        }
    }
    return rv;
}

int exec_builtin_fg(Exec* restrict ex, Str* restrict argv, size_t argc, Arena* restrict scratch)
{
    if (!exec_job_control(ex)) {
        tty_fprintln(stderr, "ncsh: fg: no job control");
        return EXIT_FAILURE;
    }
    jobs_poll(&ex->sh->pcs);
    Job* job = exec_job_arg(ex, argv, argc, "fg");
    if (!job) {
        return EXIT_FAILURE;
    }
    tty_println("%s", job->text);
    Fg fg = {0};
    fg_begin(ex, &fg);
    if (job->has_tmodes) {
        tcsetattr(STDIN_FILENO, TCSADRAIN, &job->tmodes);
    }
    for (size_t i = 0; i < job->count; ++i) {
        job->stopped[i] = false;
    }
    job->state = JOB_RUNNING;
    if (job->pgid) {
        tcsetpgrp(STDIN_FILENO, job->pgid);
    }
    (void)job_signal(job, SIGCONT);
    Job_Source src = {0};
    pid_t pids[JOB_MAX_PROCS]; // copied: the job is freed when it ends
    memcpy(pids, job->pids, sizeof(pids));
    int status = exec_wait_job(ex, &fg, pids, job->count, &src, job, *scratch);
    fg_end(ex, &fg);
    return status;
}

int exec_builtin_bg(Exec* restrict ex, Str* restrict argv, size_t argc, Arena*)
{
    if (!exec_job_control(ex)) {
        tty_fprintln(stderr, "ncsh: bg: no job control");
        return EXIT_FAILURE;
    }
    Processes* pcs = &ex->sh->pcs;
    jobs_poll(pcs);
    int status = EXIT_SUCCESS;
    size_t i = 1;
    do {
        Job* job = jobs_find_spec(pcs, i < argc ? argv[i].value : NULL, "bg");
        if (!job) {
            status = EXIT_FAILURE;
            continue;
        }
        for (size_t p = 0; p < job->count; ++p) {
            job->stopped[p] = false;
        }
        job->state = JOB_RUNNING;
        (void)job_signal(job, SIGCONT);
        char mark = job->number == pcs->current ? '+' : job->number == pcs->previous ? '-' : ' ';
        tty_println("[%d]%c %s &", job->number, mark, job->text);
    } while (++i < argc);
    return status;
}

int exec_builtin_disown(Exec* restrict ex, Str* restrict argv, size_t argc, Arena*)
{
    Processes* pcs = &ex->sh->pcs;
    bool all = false;
    Builtin_Options o = {.argv = argv, .argc = argc, .letters = "a", .next = 1};
    for (char c; (c = builtin_options_next(&o));) {
        all |= c == 'a';
    }
    if (o.failed) {
        return 2;
    }
    if (all) {
        jobs_clear(pcs);
        return EXIT_SUCCESS;
    }
    int status = EXIT_SUCCESS;
    size_t i = o.next;
    do {
        Job* job = jobs_find_spec(pcs, i < argc ? argv[i].value : NULL, "disown");
        if (!job) {
            status = EXIT_FAILURE;
            continue;
        }
        jobs_remove(pcs, job);
    } while (++i < argc);
    return status;
}

int exec_builtin_kill(Exec* restrict ex, Str* restrict argv, size_t argc, Arena*)
{
    int sig = SIGTERM;
    size_t i = 1;
    if (i < argc && (estrcmp(argv[i], Str_Lit("-l")) || estrcmp(argv[i], Str_Lit("-L")))) {
        if (i + 1 < argc) { // kill -l 15: TERM, kill -l TERM: 15
            for (size_t k = i + 1; k < argc; ++k) {
                bool numeric = argv[k].value[0] >= '0' && argv[k].value[0] <= '9';
                int n = numeric ? atoi(argv[k].value) : signal_number(argv[k].value);
                if (numeric && n > 128) {
                    n -= 128; // an exit status, 128 + the signal
                }
                if (numeric && !signal_name(n)) {
                    n = -1;
                }
                if (n < 0) {
                    tty_fprintln(stderr, "ncsh: kill: %s: invalid signal specification", argv[k].value);
                    return EXIT_FAILURE;
                }
                if (numeric) {
                    tty_println("%s", signal_name(n));
                }
                else {
                    tty_println("%d", n);
                }
            }
        }
        else {
            signal_list(stdout);
        }
        return EXIT_SUCCESS;
    }
    if (i < argc && (estrcmp(argv[i], Str_Lit("-s")) || estrcmp(argv[i], Str_Lit("-n")))) {
        if (i + 1 >= argc || (sig = signal_number(argv[i + 1].value)) < 0) {
            tty_fprintln(stderr, "ncsh: kill: %s: invalid signal specification", i + 1 < argc ? argv[i + 1].value : "");
            return EXIT_FAILURE;
        }
        i += 2;
    }
    else if (i < argc && argv[i].value[0] == '-' && argv[i].value[1] && !estrcmp(argv[i], Str_Lit("--"))) {
        if ((sig = signal_number(argv[i].value + 1)) < 0) {
            tty_fprintln(stderr, "ncsh: kill: %s: invalid signal specification", argv[i].value + 1);
            return EXIT_FAILURE;
        }
        ++i;
    }
    if (i < argc && estrcmp(argv[i], Str_Lit("--"))) {
        ++i;
    }
    if (i >= argc) {
        tty_fprintln(stderr,
                     "kill: usage: kill [-s sigspec | -n signum | -sigspec] pid | jobspec ... or kill -l [sigspec]");
        return 2;
    }

    int status = EXIT_SUCCESS;
    for (; i < argc; ++i) {
        const char* target = argv[i].value;
        if (target[0] == '%') {
            Job* job = jobs_find_spec(&ex->sh->pcs, target, "kill");
            if (!job || job_signal(job, sig)) {
                if (job) {
                    tty_fprintln(stderr, "ncsh: kill: %s: %s", target, strerror(errno));
                }
                status = EXIT_FAILURE;
            }
            else if (job->state == JOB_STOPPED && sig != SIGSTOP && sig != SIGTSTP && sig != SIGTTIN &&
                     sig != SIGTTOU) {
                (void)job_signal(job, SIGCONT); // like bash: a stopped job gets the signal when it continues
                job->state = JOB_RUNNING;
            }
            continue;
        }
        char* end;
        long pid = strtol(target, &end, 10);
        if (*end || end == target) {
            tty_fprintln(stderr, "ncsh: kill: %s: arguments must be process or job IDs", target);
            status = EXIT_FAILURE;
            continue;
        }
        if (kill((pid_t)pid, sig)) {
            tty_fprintln(stderr, "ncsh: kill: (%ld) - %s", pid, strerror(errno));
            status = EXIT_FAILURE;
        }
    }
    return status;
}
