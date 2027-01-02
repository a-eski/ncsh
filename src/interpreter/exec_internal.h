/* Copyright ncsh (C) by Alex Eski 2027 */
/* exec_internal.h: what the files of the executor share (exec.c, exec_*.c and cond.c). Others use exec.h. */

#pragma once

#include <signal.h>
#include <stddef.h>
#include <stdint.h>
#include <termios.h>

#include "exec.h"
#include "scan.h"
#include "word.h"

#define TRAP_ERR 65 // the traps are numbered like the signals, TRAP_EXIT is 0

extern volatile sig_atomic_t trap_any; // a signal with a trap arrived, the trap hasn't run yet

/* shell_interrupted
 * Ctrl-C, or a signal that ends the shell: what runs stops. A builtin that it stopped returns EXIT_INTERRUPTED.
 */
extern volatile sig_atomic_t shell_interrupted;
#define EXIT_INTERRUPTED (128 + SIGINT)

extern volatile sig_atomic_t sigint_during_job; // Ctrl-C while a program ran: it was for the program

/* Func
 * One of the shell's functions, shell->funcs has them by name. It's a block on the heap with its name and a copy of its
 * body, freed when it's defined again or unset. Not while it runs: a function can do that to itself.
 */
typedef struct {
    Str name;
    Node* body;
    int running;
    bool removed;  // freed when running gets to 0
    bool exported; // export -f: in the environment of programs, for shells that they start
} Func;

/* Saved_Var
 * A variable's value before local or a NAME=value prefix changed it, restored afterwards. It owns the value: the
 * variable doesn't have it in the meantime. On the heap, local runs in a deeper call than the function it's for.
 */
typedef struct Saved_Var Saved_Var;

struct Saved_Var {
    Str name;
    Var value; // V_EMPTY when it wasn't set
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
    bool aborted;     // an expansion error in interactive mode: the rest of the line doesn't run
    Saved_Var* locals; // local variables of the functions running, innermost first
} Exec;

[[nodiscard]]
static inline bool exec_stopping(Exec* restrict ex)
{
    return shell_interrupted || ex->breaks || ex->continues || ex->returning || ex->aborted || ex->sh->exit_requested;
}

/* sigint_restart
 * Whether SIGINT restarts a blocking read or waitpid (the default). It's off while a builtin that blocks runs, so that
 * Ctrl-C ends it. Only for the shell's own handler (signals.h), a trap for INT keeps its settings.
 */
void sigint_restart(bool restart);

/* exec_trap_run
 * Run a trap's command. $? is the same afterwards, like bash.
 */
void exec_trap_run(Exec* restrict ex, int index, Arena scratch);

/* exec_traps_pending
 * Run the traps of signals that arrived.
 */
void exec_traps_pending(Exec* restrict ex, Arena scratch);

/* trap_forget
 * Remove the trap for index from the table. "" isn't allocated.
 */
void trap_forget(Shell* restrict sh, int index);

/* var_save
 * Move a variable's value to list: the variable is unset until it's assigned, vars_restore_to moves the value back.
 */
void var_save(Exec* restrict ex, Str name, Saved_Var** restrict list);

/* Assign
 * NAME=value, NAME+=value, NAME[sub]=value, NAME=(words), NAME+=(words), before expansion.
 */
typedef struct {
    Str name;
    Str sub;      // the subscript's text, when has_sub
    bool has_sub;
    bool append;  // +=
    bool compound; // the value is ( ... )
    Str value;
} Assign;

/* assign_parse
 * Split an assignment word (scan_is_assignment checked its form).
 */
void assign_parse(Str raw, Assign* restrict a, Arena* restrict scratch);

/* Assign_Item
 * An element of NAME=(...), expanded.
 */
typedef struct {
    enum {
        ITEM_NEXT,  // word: the index after the previous element
        ITEM_INDEX, // [sub]=word: idx, negative counts back from the end of the array
        ITEM_KEY    // of an associative array
    } type;
    bool append; // [sub]+=word
    Str sub;     // the subscript's text
    int64_t idx;
    Str key;
    Str value;
} Assign_Item;

/* Expanded_Assign
 * An assignment whose names, subscripts and values are expanded: storing it evaluates nothing.
 */
typedef struct {
    Str name;
    enum {
        ASSIGN_SCALAR,  // NAME=value
        ASSIGN_ELEMENT, // NAME[sub]=value
        ASSIGN_LIST     // NAME=(...)
    } type;
    bool append; // +=
    bool assoc;  // NAME is an associative array
    bool fresh;  // a new local variable: += starts from nothing, not from the environment's value
    Assign_Item element;
    Assign_Item* items; // the list
    size_t count;
    size_t capacity;
    Str value; // of a scalar
    Str shown; // what set -x prints
} Expanded_Assign;

/* assign_expand
 * The first half of an assignment: everything that can run code or change other variables ($( ), $((x=1)), ${x:=y}).
 * The variable itself isn't changed, and out has nothing that points to a variable's value.
 * assoc: the variable is an associative array, or will be one when it's stored.
 * Returns: false when expansion failed (printed).
 */
[[nodiscard]]
bool assign_expand(Shell* restrict sh, Str raw, bool assoc, Expanded_Assign* restrict out,
                   Arena* restrict scratch);

/* assign_store
 * The second half of an assignment: change the variable. Nothing is expanded here.
 * Returns: false when the variable is readonly or a subscript is bad (printed).
 */
[[nodiscard]]
bool assign_store(Shell* restrict sh, Expanded_Assign* restrict e, Arena* restrict scratch);

// the environment variable of an exported function f is BASH_FUNC_f%%, like bash's
#define FUNC_ENV_PREFIX "BASH_FUNC_"

void func_unexport(Func* restrict func);

/* func_export
 * export -f: bash only takes a value that starts with () {.
 */
void func_export(Func* restrict func, Arena scratch);

[[nodiscard]]
Func* func_find(Shell* restrict sh, Str name);

/* Foreground jobs
 * With job control (the interactive shell, not in a child), a foreground job gets its own process group and the
 * terminal. SIGINT and SIGQUIT are blocked while forking and waiting. Ctrl-C then goes to the job, when it dies from it
 * the rest of the line doesn't run (exec_wait_job).
 */
typedef struct {
    bool active;
    sigset_t old_mask;
    bool has_modes; // the shell's terminal modes, restored after the job (it may leave the terminal raw)
    struct termios modes;
} Fg;

[[nodiscard]]
static inline bool exec_job_control(Exec* restrict ex)
{
    return ex->sh->interactive && !ex->sh->no_job_control && !ex->forked;
}

void fg_begin(Exec* restrict ex, Fg* restrict fg);

void fg_end(Exec* restrict ex, Fg* restrict fg);

/* watch_forget
 * In a forked child: the process that watches is the parent's.
 */
void watch_forget();

/* Job_Source
 * What a foreground job runs, for its text when it's stopped (computed only then).
 */
typedef struct {
    Node* node;
    Str* argv;
    size_t argc;
} Job_Source;

/* exec_wait_job
 * Wait for the processes of a foreground job (resumed: a job from the table, continued by fg).
 * With job control, a job that's stopped (Ctrl-Z) goes in the job table and the shell gets the terminal back.
 * Returns: the status of the last process (with set -o pipefail of the last that failed), 128 + the signal when
 * the job was stopped.
 */
[[nodiscard]]
int exec_wait_job(Exec* restrict ex, Fg* restrict fg, pid_t* restrict pids, size_t count,
                  Job_Source* restrict src, Job* restrict resumed, Arena scratch);

/* trap_signal_pending
 * A signal with a trap that hasn't run yet. Not SIGCHLD: every job that ends would end wait.
 */
[[nodiscard]]
int trap_signal_pending();

/* exec_builtin_wait
 * wait [-fn] [-p VAR] [%JOB | PID]...: wait for background jobs, all of them without arguments. The status is the last
 * one's. -n: only for the next one to end. -p: store its process id in VAR.
 */
[[nodiscard]]
int exec_builtin_wait(Exec* restrict ex, Str* restrict argv, size_t argc, Arena*);

/* exec_builtin_jobs
 * jobs [-lp] [%JOB...]: the jobs, then the ones that finished are forgotten.
 */
[[nodiscard]]
int exec_builtin_jobs(Exec* restrict ex, Str* restrict argv, size_t argc, Arena*);

/* exec_builtin_fg
 * fg [%JOB]: continue the job in the foreground, with the terminal.
 */
[[nodiscard]]
int exec_builtin_fg(Exec* restrict ex, Str* restrict argv, size_t argc, Arena* restrict scratch);

/* exec_builtin_bg
 * bg [%JOB...]: continue stopped jobs in the background.
 */
[[nodiscard]]
int exec_builtin_bg(Exec* restrict ex, Str* restrict argv, size_t argc, Arena*);

/* exec_builtin_disown
 * disown [-a] [%JOB...]: forget jobs, they keep running.
 */
[[nodiscard]]
int exec_builtin_disown(Exec* restrict ex, Str* restrict argv, size_t argc, Arena*);

/* exec_builtin_trap
 * trap [-lp] [[COMMAND] CONDITION...]: run COMMAND when a signal arrives, at EXIT, or after a command fails (ERR).
 * trap - SIG resets, trap '' SIG ignores the signal, trap and trap -p list them.
 */
[[nodiscard]]
int exec_builtin_trap(Exec* restrict ex, Str* restrict argv, size_t argc, Arena* restrict scratch);

/* exec_builtin_kill
 * kill [-s SIG | -n NUM | -SIG] PID|%JOB..., kill -l [NUM]: send a signal (TERM by default).
 */
[[nodiscard]]
int exec_builtin_kill(Exec* restrict ex, Str* restrict argv, size_t argc, Arena*);

[[nodiscard]]
bool exec_is_declaration(Str name);

/* exec_builtin_mapfile
 * mapfile [-d DELIM] [-n COUNT] [-O ORIGIN] [-s COUNT] [-t] [-u FD] [ARRAY], readarray: the lines of the input into
 * ARRAY (MAPFILE by default). -t removes the delimiter, -s skips lines, -n reads at most COUNT, -O starts at ORIGIN
 * (and keeps the array's other elements).
 */
[[nodiscard]]
int exec_builtin_mapfile(Exec* restrict ex, Str* restrict argv, size_t argc, Arena* restrict scratch);

/* exec_builtin_read
 * read [-ers] [-a ARRAY] [-d DELIM] [-n COUNT] [-N COUNT] [-p PROMPT] [-t SECONDS] [-u FD] [NAME...]: read a line, or
 * up to DELIM or COUNT characters, and split it on IFS into the names (the last one gets the rest), REPLY without
 * names. A backslash escapes the next character unless -r. 1 when the input ends first, more than 128 after SECONDS
 * (the names are still set), like bash. Reads a byte at a time, so the rest of the input is left for the commands after
 * it.
 */
[[nodiscard]]
int exec_builtin_read(Exec* restrict ex, Str* restrict argv, size_t argc, Arena* restrict scratch);

int exec_builtin_local(Exec* restrict ex, Str* restrict argv, size_t argc, Arena* restrict scratch);

int exec_builtin_declare(Exec* restrict ex, Str* restrict argv, size_t argc, Arena* restrict scratch);

int exec_builtin_readonly(Exec* restrict ex, Str* restrict argv, size_t argc, Arena* restrict scratch);

int exec_builtin_export(Exec* restrict ex, Str* restrict argv, size_t argc, Arena* restrict scratch);

/* xtrace
 * set -x: print what's about to run to stderr, after PS4 (+ by default).
 */
void xtrace(Exec* restrict ex, const char* restrict prefix, Str* restrict names, Str* restrict values,
            size_t assigns, Str* restrict words, size_t count, const char* restrict suffix, Arena scratch);

[[nodiscard]]
int exec_cond(Exec* restrict ex, Node* restrict n, Arena scratch);

/* exec_source_text
 * eval and .: parse and run text in this shell.
 */
int exec_source_text(Exec* restrict ex, Str source, size_t line_base, Arena scratch);
