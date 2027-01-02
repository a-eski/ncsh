/* Copyright ncsh (C) by Alex Eski 2025 */
/* jobs.c: the job table and signal names */

#define _POSIX_C_SOURCE 200809L
#ifndef _DEFAULT_SOURCE
#define _DEFAULT_SOURCE
#endif

#include <errno.h>
#include <signal.h>
#include <stdlib.h>
#include <string.h>
#include <sys/wait.h>
#include <unistd.h>

#include "../ttyio/ttyio.h"
#include "../arena.h"
#include "jobs.h"

static const struct {
    const char* name;
    int number;
} signals[] = {
    {"HUP", SIGHUP},     {"INT", SIGINT},       {"QUIT", SIGQUIT},   {"ILL", SIGILL},   {"TRAP", SIGTRAP},
    {"ABRT", SIGABRT},   {"BUS", SIGBUS},       {"FPE", SIGFPE},     {"KILL", SIGKILL}, {"USR1", SIGUSR1},
    {"SEGV", SIGSEGV},   {"USR2", SIGUSR2},     {"PIPE", SIGPIPE},   {"ALRM", SIGALRM}, {"TERM", SIGTERM},
    {"CHLD", SIGCHLD},   {"CONT", SIGCONT},     {"STOP", SIGSTOP},   {"TSTP", SIGTSTP}, {"TTIN", SIGTTIN},
    {"TTOU", SIGTTOU},   {"URG", SIGURG},       {"XCPU", SIGXCPU},   {"XFSZ", SIGXFSZ}, {"VTALRM", SIGVTALRM},
    {"PROF", SIGPROF},   {"WINCH", SIGWINCH},   {"IO", SIGIO},       {"SYS", SIGSYS},
};

int signal_number(const char* restrict name)
{
    if (!name || !*name) {
        return -1;
    }
    if (name[0] >= '0' && name[0] <= '9') {
        char* end;
        long n = strtol(name, &end, 10);
        return *end || n < 0 || n > 64 ? -1 : (int)n;
    }
    if (!strncmp(name, "SIG", 3)) {
        name += 3;
    }
    for (size_t i = 0; i < sizeof(signals) / sizeof(signals[0]); ++i) {
        if (!strcasecmp(name, signals[i].name)) {
            return signals[i].number;
        }
    }
    return -1;
}

const char* signal_name(int sig)
{
    for (size_t i = 0; i < sizeof(signals) / sizeof(signals[0]); ++i) {
        if (signals[i].number == sig) {
            return signals[i].name;
        }
    }
    return NULL;
}

void signal_list(FILE* restrict out)
{
    for (size_t i = 0; i < sizeof(signals) / sizeof(signals[0]); ++i) {
        tty_fprint(out, "%2d) SIG%s%s", signals[i].number, signals[i].name, (i + 1) % 5 ? "\t" : "\n");
    }
    tty_fprint(out, "\n");
}

/* Jobs */

size_t jobs_count(Processes* restrict pcs)
{
    return pcs->count;
}

void jobs_clear(Processes* restrict pcs)
{
    for (size_t i = 0; i < pcs->count; ++i) {
        free(pcs->jobs[i]);
    }
    free(pcs->jobs);
    free(pcs->finished);
    *pcs = (Processes){0};
}

[[nodiscard]]
static Job* jobs_by_number(Processes* restrict pcs, int number)
{
    for (size_t i = 0; number && i < pcs->count; ++i) {
        if (pcs->jobs[i]->number == number) {
            return pcs->jobs[i];
        }
    }
    return NULL;
}

Job* jobs_add(Processes* restrict pcs, pid_t pgid, pid_t* restrict pids, size_t count, const char* restrict text,
              Job_State state)
{
    if (pcs->count == pcs->capacity) {
        size_t capacity = pcs->capacity ? pcs->capacity * 2 : 16;
        Job** jobs = heap_malloc(capacity, Job*);
        if (pcs->count) {
            memcpy(jobs, pcs->jobs, pcs->count * sizeof(Job*));
        }
        free(pcs->jobs);
        pcs->jobs = jobs;
        pcs->capacity = capacity;
    }
    Job* job = heap_malloc(1, Job);
    *job = (Job){.number = pcs->count ? pcs->jobs[pcs->count - 1]->number + 1 : 1, .pgid = pgid, .state = state};
    pcs->jobs[pcs->count++] = job;
    job->count = count < JOB_MAX_PROCS ? count : JOB_MAX_PROCS;
    for (size_t i = 0; i < job->count; ++i) {
        job->pids[i] = pids[i];
    }
    snprintf(job->text, sizeof(job->text), "%s", text ? text : "");
    pcs->previous = pcs->current;
    pcs->current = job->number;
    return job;
}

void jobs_remove(Processes* restrict pcs, Job* restrict job)
{
    int number = job->number;
    size_t at = 0;
    while (at < pcs->count && pcs->jobs[at] != job) {
        ++at;
    }
    if (at == pcs->count) {
        return;
    }
    --pcs->count;
    memmove(pcs->jobs + at, pcs->jobs + at + 1, (pcs->count - at) * sizeof(Job*));
    free(job);

    if (pcs->current == number) {
        pcs->current = pcs->previous;
        pcs->previous = 0;
    }
    else if (pcs->previous == number) {
        pcs->previous = 0;
    }
    for (size_t i = pcs->count; !pcs->previous && i-- > 0;) { // the most recent job that isn't current
        if (pcs->jobs[i]->number != pcs->current) {
            pcs->previous = pcs->jobs[i]->number;
        }
    }
    if (!pcs->current) {
        pcs->current = pcs->previous;
        pcs->previous = 0;
    }
}

void jobs_remember(Processes* restrict pcs, pid_t pid, int status)
{
    if (!pcs->finished) {
        pcs->finished = heap_malloc(JOBS_MAX_FINISHED, Finished);
    }
    pcs->finished[pcs->finished_count++ % JOBS_MAX_FINISHED] = (Finished){.pid = pid, .status = status};
}

Finished* jobs_unwaited(Processes* restrict pcs, pid_t pid)
{
    size_t kept = pcs->finished_count < JOBS_MAX_FINISHED ? pcs->finished_count : JOBS_MAX_FINISHED;
    for (size_t i = pcs->finished_count - kept; i < pcs->finished_count; ++i) {
        Finished* f = &pcs->finished[i % JOBS_MAX_FINISHED];
        if (f->unwaited && (!pid || f->pid == pid)) {
            return f;
        }
    }
    return NULL;
}

void jobs_waited(Processes* restrict pcs, pid_t pid)
{
    Finished* f;
    while ((f = jobs_unwaited(pcs, pid))) {
        f->unwaited = false;
    }
}

bool jobs_recall(Processes* restrict pcs, pid_t pid, int* restrict status)
{
    size_t kept = pcs->finished_count < JOBS_MAX_FINISHED ? pcs->finished_count : JOBS_MAX_FINISHED;
    for (size_t i = 1; i <= kept; ++i) { // the last one first: the system reuses pids
        Finished* f = &pcs->finished[(pcs->finished_count - i) % JOBS_MAX_FINISHED];
        if (f->pid == pid) {
            *status = jobs_exit_status(f->status);
            return true;
        }
    }
    return false;
}

void jobs_finish(Processes* restrict pcs, Job* restrict job)
{
    for (size_t i = 0; i < job->count; ++i) {
        jobs_remember(pcs, job->pids[i], job->status[i]);
    }
    if (job->count) {
        pcs->finished[(pcs->finished_count - 1) % JOBS_MAX_FINISHED].unwaited = true;
    }
    jobs_remove(pcs, job);
}

Job* jobs_find_pid(Processes* restrict pcs, pid_t pid)
{
    for (size_t i = pcs->count; i-- > 0;) { // the last one first: the system reuses pids
        Job* job = pcs->jobs[i];
        if (job->pgid == pid) {
            return job;
        }
        for (size_t p = 0; p < job->count; ++p) {
            if (job->pids[p] == pid) {
                return job;
            }
        }
    }
    return NULL;
}

Job* jobs_find_spec(Processes* restrict pcs, const char* restrict spec, const char* restrict builtin)
{
    Job* job = NULL;
    if (!spec || !*spec || !strcmp(spec, "%") || !strcmp(spec, "%%") || !strcmp(spec, "%+")) {
        job = jobs_by_number(pcs, pcs->current);
        if (!job && builtin) {
            tty_fprintln(stderr, "ncsh: %s: %s: no such job", builtin, spec && *spec ? spec : "current");
        }
        return job;
    }
    if (!strcmp(spec, "%-")) {
        job = jobs_by_number(pcs, pcs->previous);
    }
    else if (spec[0] == '%' && spec[1] >= '0' && spec[1] <= '9') {
        job = jobs_by_number(pcs, atoi(spec + 1));
    }
    else if (spec[0] == '%') { // %string, %?string
        bool contains = spec[1] == '?';
        const char* text = spec + (contains ? 2 : 1);
        size_t len = strlen(text);
        for (size_t i = 0; i < pcs->count; ++i) {
            Job* j = pcs->jobs[i];
            bool match = contains ? strstr(j->text, text) != NULL : !strncmp(j->text, text, len);
            if (match) {
                if (job) {
                    tty_fprintln(stderr, "ncsh: %s: %s: ambiguous job spec", builtin, spec);
                    return NULL;
                }
                job = j;
            }
        }
    }
    else { // a pid
        char* end;
        long pid = strtol(spec, &end, 10);
        if (!*end && pid > 0) {
            job = jobs_find_pid(pcs, (pid_t)pid);
        }
    }
    if (!job) {
        tty_fprintln(stderr, "ncsh: %s: %s: no such job", builtin, spec);
    }
    return job;
}

static void jobs_refresh_state(Job* restrict job)
{
    bool all_done = true, any_stopped = false;
    for (size_t i = 0; i < job->count; ++i) {
        all_done &= job->done[i];
        any_stopped |= !job->done[i] && job->stopped[i];
    }
    job->state = all_done ? JOB_DONE : any_stopped ? JOB_STOPPED : JOB_RUNNING;
}

Job* jobs_update(Processes* restrict pcs, pid_t pid, int status)
{
    Job* job = jobs_find_pid(pcs, pid);
    if (!job) {
        return NULL;
    }
    for (size_t i = 0; i < job->count; ++i) {
        if (job->pids[i] != pid) {
            continue;
        }
        if (WIFSTOPPED(status)) {
            job->stopped[i] = true;
        }
        else if (WIFCONTINUED(status)) {
            job->stopped[i] = false;
        }
        else {
            job->done[i] = true;
            job->stopped[i] = false;
            job->status[i] = status;
        }
    }
    jobs_refresh_state(job);
    return job;
}

void jobs_poll(Processes* restrict pcs)
{
    int status;
    pid_t pid;
    while ((pid = waitpid(-1, &status, WNOHANG | WUNTRACED | WCONTINUED)) > 0) {
        if (!jobs_update(pcs, pid, status) && (WIFEXITED(status) || WIFSIGNALED(status))) {
            jobs_remember(pcs, pid, status); // a process substitution
        }
    }
}

int jobs_exit_status(int status)
{
    return WIFEXITED(status) ? WEXITSTATUS(status) : WIFSIGNALED(status) ? 128 + WTERMSIG(status) : 0;
}

int jobs_status(Job* restrict job)
{
    return job->count ? jobs_exit_status(job->status[job->count - 1]) : 0;
}

void jobs_print(Processes* restrict pcs, Job* restrict job, FILE* restrict out, bool long_format)
{
    char mark = job->number == pcs->current ? '+' : job->number == pcs->previous ? '-' : ' ';
    char state[32];
    const char* suffix = "";
    if (job->state == JOB_RUNNING) {
        snprintf(state, sizeof(state), "Running");
        suffix = " &";
    }
    else if (job->state == JOB_STOPPED) {
        snprintf(state, sizeof(state), "Stopped");
    }
    else {
        int s = job->status[job->count - 1];
        if (WIFSIGNALED(s)) {
            const char* desc = strsignal(WTERMSIG(s));
            snprintf(state, sizeof(state), "%s", desc ? desc : "Killed");
        }
        else if (WEXITSTATUS(s)) {
            snprintf(state, sizeof(state), "Exit %d", WEXITSTATUS(s));
        }
        else {
            snprintf(state, sizeof(state), "Done");
        }
    }
    if (long_format) {
        tty_fprint(out, "[%d]%c %d %-24s%s%s\n", job->number, mark, job->pgid, state, job->text, suffix);
    }
    else {
        tty_fprint(out, "[%d]%c  %-24s%s%s\n", job->number, mark, state, job->text, suffix);
    }
    fflush(out);
}

bool jobs_warn_stopped(Shell* restrict shell)
{
    if (!shell->interactive || shell->exit_warned || getpid() != shell->pid) { // not in a subshell
        return false;
    }
    jobs_poll(&shell->pcs);
    for (size_t i = 0; i < shell->pcs.count; ++i) {
        if (shell->pcs.jobs[i]->state == JOB_STOPPED) {
            tty_fprintln(stderr, "There are stopped jobs.");
            shell->exit_warned = 2; // this command and the next one, see interactive_run
            return true;
        }
    }
    return false;
}

void jobs_notify(Processes* restrict pcs, bool report)
{
    jobs_poll(pcs);
    for (size_t i = 0; i < pcs->count;) {
        Job* job = pcs->jobs[i];
        if (job->state != JOB_DONE) {
            ++i;
            continue;
        }
        if (report) {
            jobs_print(pcs, job, stdout, false);
        }
        pid_t last = job->count ? job->pids[job->count - 1] : 0;
        jobs_finish(pcs, job); // the next one is at i now
        if (report && last) { // wait -n doesn't return one the user was told about
            jobs_waited(pcs, last);
        }
    }
}
