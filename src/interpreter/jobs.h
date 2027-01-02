/* Copyright ncsh (C) by Alex Eski 2025 */
/* jobs.h: the job table (jobs, fg, bg, kill %1, wait %1) and signal names */

#pragma once

#include <stdio.h>
#include <sys/types.h>

#include "../types.h"

/* jobs_add
 * A new job.
 */
Job* jobs_add(Processes* restrict pcs, pid_t pgid, pid_t* restrict pids, size_t count, const char* restrict text,
              Job_State state);

/* jobs_remove, jobs_finish
 * Forget a job. jobs_finish remembers the statuses of its processes for wait.
 */
void jobs_remove(Processes* restrict pcs, Job* restrict job);

void jobs_finish(Processes* restrict pcs, Job* restrict job);

/* jobs_remember, jobs_recall
 * The wait status of a process that isn't in a job (anymore). jobs_recall gives its exit status.
 * Returns: false when it isn't known.
 */
void jobs_remember(Processes* restrict pcs, pid_t pid, int status);

[[nodiscard]]
bool jobs_recall(Processes* restrict pcs, pid_t pid, int* restrict status);

/* jobs_unwaited, jobs_waited
 * The jobs that ended and that no wait returned yet, for wait -n. pid is the job's last process, 0 for any.
 * Returns: the one that ended first, or NULL.
 */
[[nodiscard]]
Finished* jobs_unwaited(Processes* restrict pcs, pid_t pid);

void jobs_waited(Processes* restrict pcs, pid_t pid);

/* jobs_clear
 * Forget every job and finished process: in a subshell, the parent's aren't its own.
 */
void jobs_clear(Processes* restrict pcs);

[[nodiscard]]
Job* jobs_find_pid(Processes* restrict pcs, pid_t pid);

/* jobs_find_spec
 * %N, %%, %+, %-, %string (a command starting with string), %?string (containing it). Errors are printed.
 */
[[nodiscard]]
Job* jobs_find_spec(Processes* restrict pcs, const char* restrict spec, const char* restrict builtin);

/* jobs_update
 * A wait status for pid: marks the process done, stopped or running again. Returns: the job, NULL when pid isn't in
 * one.
 */
Job* jobs_update(Processes* restrict pcs, pid_t pid, int status);

/* jobs_poll
 * Collect status changes of the jobs without waiting.
 */
void jobs_poll(Processes* restrict pcs);

/* jobs_exit_status
 * The exit status for a wait status: 128 + the signal number when a signal killed it.
 */
[[nodiscard]]
int jobs_exit_status(int status);

/* jobs_status
 * The exit status of a finished job: its last process's, 128 + the signal number when a signal killed it.
 */
[[nodiscard]]
int jobs_status(Job* restrict job);

/* jobs_print
 * A line like jobs prints: [1]+  Running                 sleep 10 &. long_format adds the pids.
 */
void jobs_print(Processes* restrict pcs, Job* restrict job, FILE* restrict out, bool long_format);

/* jobs_warn_stopped
 * The shell is about to exit: print that there are stopped jobs, the first time.
 * Returns: whether it did, and the shell should go on.
 */
[[nodiscard]]
bool jobs_warn_stopped(Shell* restrict shell);

/* jobs_notify
 * Print and forget the jobs that finished (at the prompt, and before jobs lists them).
 */
void jobs_notify(Processes* restrict pcs, bool report);

/* jobs_count
 * Jobs in the table.
 */
[[nodiscard]]
size_t jobs_count(Processes* restrict pcs);

/* signal_number, signal_name
 * Signal names without SIG (INT, TERM), with SIG, or as numbers. -1 when it isn't a signal.
 */
[[nodiscard]]
int signal_number(const char* restrict name);

[[nodiscard]]
const char* signal_name(int sig);

/* signal_list
 * kill -l, trap -l: the signals and their numbers.
 */
void signal_list(FILE* restrict out);
