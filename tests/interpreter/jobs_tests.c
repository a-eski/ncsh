/* jobs_tests.c: tests for the job table and signal names (jobs.c). Wait statuses are made up, no processes run:
 * job control at a terminal is tested in tests/interactive_tests.py. */

#define _POSIX_C_SOURCE 200809L

#include <setjmp.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <fcntl.h>
#include <sys/wait.h>
#include <unistd.h>

#include "../../src/interpreter/jobs.h"
#include "../../src/ttyio/ttyio.h"
#include "../etest.h"

// globals the interpreter expects (normally defined in main.c)
jmp_buf env_jmp_buf;
sig_atomic_t vm_child_pid;
volatile int sigwinch_caught;

// wait statuses like waitpid returns on Linux
#define EXITED(code) ((code) << 8)
#define SIGNALED(sig) (sig)
#define STOPPED(sig) (((sig) << 8) | 0x7f)
#define CONTINUED 0xffff

static Processes pcs;

static void reset()
{
    memset(&pcs, 0, sizeof(pcs));
}

static Job* add(pid_t pid, const char* text)
{
    pid_t pids[] = {pid};
    return jobs_add(&pcs, pid, pids, 1, text, JOB_RUNNING);
}

static char* printed(Job* job, bool long_format)
{
    static char buf[512];
    FILE* out = fmemopen(buf, sizeof(buf), "w");
    jobs_print(&pcs, job, out, long_format);
    fclose(out);
    return buf;
}

void jobs_add_numbers_and_current_test()
{
    reset();
    Job* a = add(100, "sleep 1 &");
    Job* b = add(200, "sleep 2 &");
    eassert(a->number == 1 && b->number == 2);
    eassert(pcs.current == 2 && pcs.previous == 1);
    eassert(jobs_count(&pcs) == 2);
}

void jobs_remove_moves_current_test()
{
    reset();
    Job* a = add(100, "a");
    add(200, "b");
    Job* c = add(300, "c");
    jobs_remove(&pcs, c);
    eassert(pcs.current == 2 && pcs.previous == 1);
    jobs_remove(&pcs, a);
    eassert(pcs.current == 2 && pcs.previous == 0);
    eassert(jobs_count(&pcs) == 1);
    // a freed slot is reused, numbers continue from the highest one in use
    Job* d = add(400, "d");
    eassert(d->number == 3);
}

void jobs_clear_test()
{
    reset();
    add(100, "a");
    add(200, "b");
    jobs_clear(&pcs);
    eassert(jobs_count(&pcs) == 0);
    eassert(add(300, "c")->number == 1);
}

void jobs_full_table_test()
{
    reset();
    for (int i = 0; i < NCSH_MAX_PROCESSES; ++i) {
        eassert(add(1000 + i, "x"));
    }
    eassert(!add(5000, "too many"));
}

void jobs_find_spec_test()
{
    reset();
    Job* a = add(100, "sleep 10 &");
    Job* b = add(200, "vim notes &");
    eassert(jobs_find_spec(&pcs, "%1", "fg") == a);
    eassert(jobs_find_spec(&pcs, "%2", "fg") == b);
    eassert(jobs_find_spec(&pcs, "%%", "fg") == b);
    eassert(jobs_find_spec(&pcs, "%+", "fg") == b);
    eassert(jobs_find_spec(&pcs, "", "fg") == b);
    eassert(jobs_find_spec(&pcs, NULL, "fg") == b);
    eassert(jobs_find_spec(&pcs, "%-", "fg") == a);
    eassert(jobs_find_spec(&pcs, "%sleep", "fg") == a);
    eassert(jobs_find_spec(&pcs, "%?notes", "fg") == b);
    eassert(jobs_find_spec(&pcs, "200", "kill") == b);
    eassert(jobs_find_pid(&pcs, 100) == a);
    eassert(!jobs_find_pid(&pcs, 999));
}

void jobs_find_spec_errors_test()
{
    reset();
    eassert(!jobs_find_spec(&pcs, "%%", "fg")); // no current job
    add(100, "sleep 1 &");
    add(200, "sleep 2 &");
    eassert(!jobs_find_spec(&pcs, "%sleep", "fg")); // ambiguous
    eassert(!jobs_find_spec(&pcs, "%9", "fg"));
    eassert(!jobs_find_spec(&pcs, "%nosuch", "fg"));
    eassert(!jobs_find_spec(&pcs, "12abc", "kill"));
}

void jobs_update_states_test()
{
    reset();
    pid_t pids[] = {100, 101};
    Job* job = jobs_add(&pcs, 100, pids, 2, "a | b", JOB_RUNNING);

    eassert(jobs_update(&pcs, 101, STOPPED(SIGTSTP)) == job);
    eassert(job->state == JOB_STOPPED);
    eassert(jobs_update(&pcs, 101, CONTINUED) == job);
    eassert(job->state == JOB_RUNNING);
    jobs_update(&pcs, 100, EXITED(0));
    eassert(job->state == JOB_RUNNING); // b still runs
    jobs_update(&pcs, 101, EXITED(3));
    eassert(job->state == JOB_DONE);
    eassert(jobs_status(job) == 3); // the last process's status
    eassert(!jobs_update(&pcs, 999, EXITED(0)));
}

void jobs_status_signal_test()
{
    reset();
    Job* job = add(100, "sleep 30");
    jobs_update(&pcs, 100, SIGNALED(SIGTERM));
    eassert(job->state == JOB_DONE);
    eassert(jobs_status(job) == 128 + SIGTERM);
}

void jobs_print_test()
{
    reset();
    Job* a = add(100, "sleep 10"); // the text is the command, " &" is added for running jobs
    Job* b = add(200, "sleep 20");
    jobs_update(&pcs, 200, STOPPED(SIGTSTP));
    eassert(!strcmp(printed(a, false), "[1]-  Running                 sleep 10 &\n"));
    eassert(!strcmp(printed(b, false), "[2]+  Stopped                 sleep 20\n"));
    eassert(strstr(printed(b, true), "200"));
    jobs_update(&pcs, 100, EXITED(0));
    eassert(strstr(printed(a, false), "Done"));
    jobs_update(&pcs, 200, SIGNALED(SIGTERM));
    eassert(strstr(printed(b, false), "Terminated"));
}

void jobs_notify_forgets_done_jobs_test()
{
    reset();
    add(100, "a &");
    add(200, "b &");
    jobs_update(&pcs, 100, EXITED(0));
    fflush(stdout);
    int saved = dup(STDOUT_FILENO), null = open("/dev/null", O_WRONLY);
    dup2(null, STDOUT_FILENO); // the Done notice
    jobs_notify(&pcs, true);
    fflush(stdout);
    dup2(saved, STDOUT_FILENO);
    close(saved);
    close(null);
    eassert(jobs_count(&pcs) == 1);
    eassert(jobs_find_pid(&pcs, 200));
}

void signal_names_test()
{
    eassert(signal_number("INT") == SIGINT);
    eassert(signal_number("SIGTERM") == SIGTERM);
    eassert(signal_number("9") == 9);
    eassert(signal_number("int") == SIGINT || signal_number("int") == -1);
    eassert(signal_number("NOSUCH") == -1);
    eassert(signal_number("") == -1);
    eassert(!strcmp(signal_name(SIGHUP), "HUP"));
    eassert(!strcmp(signal_name(SIGUSR1), "USR1"));
}

void signal_list_test()
{
    char buf[4096];
    FILE* out = fmemopen(buf, sizeof(buf), "w");
    signal_list(out);
    fclose(out);
    eassert(strstr(buf, "SIGINT") || strstr(buf, "INT"));
    eassert(strstr(buf, "TERM"));
}

void jobs_tests()
{
    etest_start();

    etest_run(jobs_add_numbers_and_current_test);
    etest_run(jobs_remove_moves_current_test);
    etest_run(jobs_clear_test);
    etest_run(jobs_full_table_test);
    etest_run(jobs_find_spec_test);
    etest_run(jobs_find_spec_errors_test);
    etest_run(jobs_update_states_test);
    etest_run(jobs_status_signal_test);
    etest_run(jobs_print_test);
    etest_run(signal_names_test);
    etest_run(signal_list_test);
    etest_run(jobs_notify_forgets_done_jobs_test);

    etest_finish();
}

#ifndef TEST_ALL
int main()
{
    tty_init_caps();
    jobs_tests();
    tty_deinit_caps();
    return EXIT_SUCCESS;
}
#endif /* ifndef TEST_ALL */
