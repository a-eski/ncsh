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

#include "../ttyio/ttyio.h"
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
        fprintf(out, "%2d) SIG%s%s", signals[i].number, signals[i].name, (i + 1) % 5 ? "\t" : "\n");
    }
    fputc('\n', out);
}

/* Jobs */

size_t jobs_count(Processes* restrict pcs)
{
    size_t n = 0;
    for (size_t i = 0; i < NCSH_MAX_PROCESSES; ++i) {
        n += pcs->jobs[i].number != 0;
    }
    return n;
}

void jobs_clear(Processes* restrict pcs)
{
    for (size_t i = 0; i < NCSH_MAX_PROCESSES; ++i) {
        pcs->jobs[i].number = 0;
    }
    pcs->current = pcs->previous = 0;
}

[[nodiscard]]
static Job* jobs_by_number(Processes* restrict pcs, int number)
{
    for (size_t i = 0; number && i < NCSH_MAX_PROCESSES; ++i) {
        if (pcs->jobs[i].number == number) {
            return &pcs->jobs[i];
        }
    }
    return NULL;
}

Job* jobs_add(Processes* restrict pcs, pid_t pgid, pid_t* restrict pids, size_t count, const char* restrict text,
              Job_State state)
{
    int number = 0;
    Job* slot = NULL;
    for (size_t i = 0; i < NCSH_MAX_PROCESSES; ++i) {
        if (pcs->jobs[i].number > number) {
            number = pcs->jobs[i].number;
        }
        if (!slot && !pcs->jobs[i].number) {
            slot = &pcs->jobs[i];
        }
    }
    if (!slot) {
        return NULL;
    }
    *slot = (Job){.number = number + 1, .pgid = pgid, .state = state};
    slot->count = count < JOB_MAX_PROCS ? count : JOB_MAX_PROCS;
    for (size_t i = 0; i < slot->count; ++i) {
        slot->pids[i] = pids[i];
    }
    snprintf(slot->text, sizeof(slot->text), "%s", text ? text : "");
    pcs->previous = pcs->current;
    pcs->current = slot->number;
    return slot;
}

void jobs_remove(Processes* restrict pcs, Job* restrict job)
{
    int number = job->number;
    job->number = 0;
    if (pcs->current == number) {
        pcs->current = pcs->previous;
        pcs->previous = 0;
    }
    else if (pcs->previous == number) {
        pcs->previous = 0;
    }
    if (!pcs->previous) { // the most recent job that isn't current
        for (size_t i = 0; i < NCSH_MAX_PROCESSES; ++i) {
            int n = pcs->jobs[i].number;
            if (n && n != pcs->current && n > pcs->previous) {
                pcs->previous = n;
            }
        }
    }
    if (!pcs->current) {
        pcs->current = pcs->previous;
        pcs->previous = 0;
    }
}

Job* jobs_find_pid(Processes* restrict pcs, pid_t pid)
{
    for (size_t i = 0; i < NCSH_MAX_PROCESSES; ++i) {
        Job* job = &pcs->jobs[i];
        if (!job->number) {
            continue;
        }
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
        if (!job) {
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
        for (size_t i = 0; i < NCSH_MAX_PROCESSES; ++i) {
            Job* j = &pcs->jobs[i];
            if (!j->number) {
                continue;
            }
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
        (void)jobs_update(pcs, pid, status);
    }
}

int jobs_status(Job* restrict job)
{
    if (!job->count) {
        return 0;
    }
    int s = job->status[job->count - 1];
    if (WIFEXITED(s)) {
        return WEXITSTATUS(s);
    }
    if (WIFSIGNALED(s)) {
        return 128 + WTERMSIG(s);
    }
    return 0;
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
        fprintf(out, "[%d]%c %d %-24s%s%s\n", job->number, mark, job->pgid, state, job->text, suffix);
    }
    else {
        fprintf(out, "[%d]%c  %-24s%s%s\n", job->number, mark, state, job->text, suffix);
    }
    fflush(out);
}

void jobs_notify(Processes* restrict pcs, bool report)
{
    jobs_poll(pcs);
    for (size_t i = 0; i < NCSH_MAX_PROCESSES; ++i) {
        Job* job = &pcs->jobs[i];
        if (job->number && job->state == JOB_DONE) {
            if (report) {
                jobs_print(pcs, job, stdout, false);
            }
            jobs_remove(pcs, job);
        }
    }
}
