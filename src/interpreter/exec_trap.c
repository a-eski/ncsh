/* Copyright ncsh (C) by Alex Eski 2027 */
/* exec_trap.c: trap, and the signals that end the shell */

#define _POSIX_C_SOURCE 200809L
#ifndef _DEFAULT_SOURCE
#    define _DEFAULT_SOURCE // strcasecmp
#endif

#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <strings.h>

#include "../signals.h"
#include "../ttyio/ttyio.h"
#include "exec.h"
#include "exec_internal.h"
#include "jobs.h"

/* Traps
 * A signal with a trap sets its pending flag, the trap runs between commands (like bash, after the foreground job).
 */
#define TRAP_EXIT 0
static volatile sig_atomic_t trap_pending[65];

volatile sig_atomic_t trap_any;

volatile sig_atomic_t shell_interrupted;

/* Signals that end the shell
 * With a trap for EXIT, these signals have to run it first. The handler stops what's running the way Ctrl-C does
 * (shell_interrupted), the shell then runs the trap, and ends with the signal (exec_end_by_signal).
 */
volatile sig_atomic_t shell_terminating;

volatile sig_atomic_t sigint_during_job;
static const int terminating_signals[] = {SIGHUP,  SIGINT,  SIGQUIT, SIGPIPE, SIGALRM,   SIGTERM,
                                          SIGUSR1, SIGUSR2, SIGXCPU, SIGXFSZ, SIGVTALRM, SIGPROF};
constexpr size_t terminating_signals_count = sizeof(terminating_signals) / sizeof(terminating_signals[0]);

static void exec_terminate_handler(int sig)
{
    if (sig == SIGINT && vm_child_pid) {
        // Ctrl-C while a program runs: it's for the program, and the shell only if that ends by it
        sigint_during_job = 1;
        return;
    }
    shell_terminating = sig;
    shell_interrupted = 1;
}

static void exec_trap_handler(int sig)
{
    if (sig > 0 && sig < 65) {
        trap_pending[sig] = 1;
        trap_any = 1;
    }
}

void sigint_restart(bool restart)
{
    struct sigaction sa;
    if (sigaction(SIGINT, NULL, &sa) || !(sa.sa_flags & SA_SIGINFO)) {
        return;
    }
    sa.sa_flags = restart ? sa.sa_flags | SA_RESTART : sa.sa_flags & ~SA_RESTART;
    sigaction(SIGINT, &sa, NULL);
}

void exec_trap_run(Exec* restrict ex, int index, Arena scratch)
{
    Shell* sh = ex->sh;
    Str cmd = sh->traps[index];
    if (!cmd.value || cmd.length < 2 || sh->in_trap) {
        return;
    }
    int status = sh->status;
    sh->in_trap = true;
    Str copy = *estrdup(&cmd, &scratch); // the trap can change itself while it runs
    (void)exec_source_text(ex, copy, sh->lineno, scratch);
    sh->in_trap = false;
    if (!sh->exit_requested) {
        sh->status = status;
    }
}

void exec_traps_pending(Exec* restrict ex, Arena scratch)
{
    if (!trap_any || ex->sh->in_trap) {
        return;
    }
    trap_any = 0;
    for (int sig = 1; sig < 65; ++sig) {
        if (trap_pending[sig]) {
            trap_pending[sig] = 0;
            exec_trap_run(ex, sig, scratch);
        }
    }
}

void trap_forget(Shell* restrict sh, int index)
{
    if (sh->traps[index].length > 1) {
        free(sh->traps[index].value);
    }
    sh->traps[index] = Str_Empty;
}

void exec_traps_child(Shell* restrict sh)
{
    for (size_t i = 0; i < terminating_signals_count; ++i) {
        struct sigaction sa;
        if (!sigaction(terminating_signals[i], NULL, &sa) && sa.sa_handler == exec_terminate_handler) {
            signal(terminating_signals[i], SIG_DFL);
        }
    }
    for (int sig = 1; sig < 65; ++sig) {
        trap_pending[sig] = 0;
        if (sh->traps[sig].length > 1) {
            signal(sig, SIG_DFL);
            trap_forget(sh, sig);
        }
        else if (sh->traps[sig].value) {
            signal(sig, SIG_IGN);
        }
    }
    trap_any = 0;
    shell_terminating = 0;
    watch_forget();
    trap_forget(sh, TRAP_EXIT);
    trap_forget(sh, TRAP_ERR);
}

int trap_signal_pending()
{
    for (int sig = 1; trap_any && sig < 65; ++sig) {
        if (trap_pending[sig] && sig != SIGCHLD) {
            return sig;
        }
    }
    return 0;
}

/* trap_index
 * The trap a condition names: a signal (INT, SIGINT, 2), EXIT (or 0), or ERR. -1 when it isn't one.
 */
[[nodiscard]]
static int trap_index(Str name)
{
    const char* spec = name.value;
    if (!strcasecmp(spec, "EXIT") || estrcmp(name, Str_Lit("0"))) {
        return TRAP_EXIT;
    }
    if (!strcasecmp(spec, "ERR")) {
        return TRAP_ERR;
    }
    if (!strcasecmp(spec, "DEBUG") || !strcasecmp(spec, "RETURN")) {
        return -2; // accepted, never run
    }
    int sig = signal_number(spec);
    return sig > 0 && sig < 65 ? sig : -1;
}

static void trap_print(Shell* restrict sh, int index, Arena scratch)
{
    Str cmd = sh->traps[index];
    if (!cmd.value) {
        return;
    }
    const char* name = index == TRAP_EXIT ? "EXIT" : index == TRAP_ERR ? "ERR" : signal_name(index);
    tty_println("trap -- %s %s%s", estrquote(cmd, &scratch).value,
                index == TRAP_EXIT || index == TRAP_ERR ? "" : "SIG", name ? name : "?");
}

/* trap_set
 * Set the trap for index: NULL resets it, "" ignores the signal, anything else runs on the signal.
 */
static void trap_set(Exec* restrict ex, int index, const char* restrict cmd)
{
    Shell* sh = ex->sh;
    if (index > 0 && index < 64 && (sh->trap_locked & ((uint64_t)1 << index))) {
        return; // ignored when the script started: like bash, it can't be trapped or reset
    }
    trap_forget(sh, index);
    if (cmd && *cmd) {
        sh->traps[index] = estrown(Str_Get((char*)cmd));
    }
    else if (cmd) {
        sh->traps[index] = Str_Lit("");
    }
    if (index == TRAP_EXIT && cmd && *cmd) {
        struct sigaction sa = {.sa_handler = exec_terminate_handler}; // not SA_RESTART: what waits ends
        sigemptyset(&sa.sa_mask);
        for (size_t i = 0; i < terminating_signals_count; ++i) {
            struct sigaction current;
            if (!sigaction(terminating_signals[i], NULL, &current) && !(current.sa_flags & SA_SIGINFO) &&
                current.sa_handler == SIG_DFL) {
                sigaction(terminating_signals[i], &sa, NULL);
            }
        }
    }
    if (index == TRAP_EXIT || index == TRAP_ERR) {
        return;
    }

    struct sigaction sa = {0};
    sigemptyset(&sa.sa_mask);
    if (!cmd) { // back to how the shell handles it
        bool shell_handles = sh->interactive && (index == SIGINT || index == SIGQUIT || index == SIGTERM);
        bool shell_ignores = sh->interactive && (index == SIGTSTP || index == SIGTTIN || index == SIGTTOU);
        if (shell_handles) {
            sa.sa_sigaction = signal_handler;
            sa.sa_flags = SA_SIGINFO | SA_RESTART;
        }
        else {
            sa.sa_handler = shell_ignores ? SIG_IGN : SIG_DFL;
            for (size_t i = 0; i < terminating_signals_count; ++i) {
                if (terminating_signals[i] == index && sh->traps[TRAP_EXIT].length > 1) {
                    sa.sa_handler = exec_terminate_handler;
                }
            }
        }
    }
    else if (!*cmd) {
        sa.sa_handler = SIG_IGN;
    }
    else {
        sa.sa_handler = exec_trap_handler;
        sa.sa_flags = SA_RESTART;
    }
    sigaction(index, &sa, NULL);
}

int exec_builtin_trap(Exec* restrict ex, Str* restrict argv, size_t argc, Arena* restrict scratch)
{
    Shell* sh = ex->sh;
    size_t i = 1;
    if (i < argc && estrcmp(argv[i], Str_Lit("-l"))) {
        signal_list(stdout);
        return EXIT_SUCCESS;
    }
    bool print = false;
    if (i < argc && estrcmp(argv[i], Str_Lit("-p"))) {
        print = true;
        ++i;
    }
    if (i < argc && estrcmp(argv[i], Str_Lit("--"))) {
        ++i;
    }
    if (i >= argc || print) {
        if (i >= argc) {
            for (int k = 0; k < 66; ++k) {
                trap_print(sh, k, *scratch);
            }
        }
        for (; i < argc; ++i) {
            int index = trap_index(argv[i]);
            if (index >= 0) {
                trap_print(sh, index, *scratch);
            }
        }
        return EXIT_SUCCESS;
    }

    // trap SIG..., trap N...: reset them (the first argument is a condition, not a command)
    const char* cmd = argv[i].value;
    bool is_reset = estrcmp(argv[i], Str_Lit("-"));
    bool reset = is_reset;
    bool first_is_number = cmd[0] >= '0' && cmd[0] <= '9' && signal_number(cmd) >= 0;
    if (argc - i == 1 || first_is_number) {
        reset = true;
    }
    else {
        ++i;
    }
    if (reset && !is_reset && !first_is_number && argc - i != 1) {
        reset = false;
    }

    int status = EXIT_SUCCESS;
    for (; i < argc; ++i) {
        int index = trap_index(argv[i]);
        if (index == -2) {
            continue;
        }
        if (index < 0) {
            tty_fprintln(stderr, "ncsh: trap: %s: invalid signal specification", argv[i].value);
            status = EXIT_FAILURE;
            continue;
        }
        if (index == SIGKILL || index == SIGSTOP) {
            continue; // they can't be caught: accepted and ignored, like bash
        }
        trap_set(ex, index, reset ? NULL : cmd);
    }
    return status;
}

void exec_end_by_signal()
{
    int sig = shell_terminating;
    if (sig) {
        fflush(stdout);
        fflush(stderr);
        signal(sig, SIG_DFL);
        raise(sig);
    }
}

void exec_exit_trap(Shell* restrict shell, Arena scratch)
{
    if (!shell->traps[TRAP_EXIT].value) {
        return;
    }
    shell_interrupted = 0; // a signal that ends the shell set it
    // the shell's status stays, unless the trap runs exit N
    Exec ex = {.sh = shell};
    bool exiting = shell->exit_requested;
    shell->exit_requested = false;
    exec_trap_run(&ex, TRAP_EXIT, scratch);
    trap_forget(shell, TRAP_EXIT); // once
    shell->exit_requested = exiting || shell->exit_requested;
}
