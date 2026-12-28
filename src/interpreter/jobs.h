/* Copyright ncsh (C) by Alex Eski 2025 */
/* jobs.h: the job table (jobs, fg, bg, kill %1, wait %1) and signal names */

#pragma once

#include <stdio.h>
#include <sys/types.h>

#include "../types.h"

/* jobs_add
 * A new job. Returns: NULL when the table is full (the job runs but isn't tracked).
 */
Job* jobs_add(Processes* restrict pcs, pid_t pgid, pid_t* restrict pids, size_t count, const char* restrict text,
              Job_State state);

void jobs_remove(Processes* restrict pcs, Job* restrict job);

/* jobs_clear
 * Forget every job: in a subshell, the parent's jobs aren't its own.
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
 * A wait status for pid: marks the process done, stopped or running again. Returns: the job, NULL when pid isn't in one.
 */
Job* jobs_update(Processes* restrict pcs, pid_t pid, int status);

/* jobs_poll
 * Collect status changes of the jobs without waiting.
 */
void jobs_poll(Processes* restrict pcs);

/* jobs_status
 * The exit status of a finished job: its last process's, 128 + the signal number when a signal killed it.
 */
[[nodiscard]]
int jobs_status(Job* restrict job);

/* jobs_print
 * A line like jobs prints: [1]+  Running                 sleep 10 &. long_format adds the pids.
 */
void jobs_print(Processes* restrict pcs, Job* restrict job, FILE* restrict out, bool long_format);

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
