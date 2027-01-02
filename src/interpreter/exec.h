/* Copyright ncsh (C) by Alex Eski 2025 */
/* exec.h: runs the syntax tree from parse.c */

#pragma once

#include <signal.h>

#include "../types.h"
#include "parse.h"

/* exec_run
 * Run the commands in root. Expansions and anything that only lasts while a command runs are allocated in scratch.
 * shell->status is the exit status of the last command.
 * Returns: EXIT_SUCCESS, EXIT_SUCCESS_END when the shell should exit (exit, or an error that stops a script),
 * or EXIT_FAILURE on an unrecoverable failure.
 */
[[nodiscard]]
int exec_run(Node* restrict root, Shell* restrict shell, Arena scratch);

/* exec_is_function
 * Whether name is a function defined in the shell.
 */
[[nodiscard]]
bool exec_is_function(Shell* restrict shell, Str name);

/* exec_name
 * Returns: the name of command number i of those in exec.c: keywords, builtins, functions. NULL when there are fewer.
 */
[[nodiscard]]
const char* exec_name(Shell* restrict shell, size_t i);

/* exec_assign_to
 * Set the variable that a builtin's argument names: NAME, or NAME[sub] for an element of an array.
 * Returns: 0, 1 when it can't be set (printed), 2 when target isn't a name (not printed).
 */
[[nodiscard]]
int exec_assign_to(Shell* restrict shell, Str target, Str value, Arena* restrict scratch);

/* exec_unset_function
 * Remove the function named name (unset -f).
 */
void exec_unset_function(Shell* restrict shell, Str name);

/* exec_functions_import
 * Define the functions that a shell exported to the environment (export -f), when the shell starts.
 */
void exec_functions_import(Shell* restrict shell, Arena scratch);

/* exec_script_frame
 * A script file runs: $FUNCNAME in its functions ends with main.
 */
void exec_script_frame(Shell* restrict shell);

/* exec_free
 * Free the functions, traps and jobs.
 */
void exec_free(Shell* restrict shell);

/* exec_exit_trap
 * Run the EXIT trap, once, when the shell exits.
 */
void exec_exit_trap(Shell* restrict shell, Arena scratch);

/* shell_terminating, exec_end_by_signal
 * The signal that ends the shell, 0 when there's none. With a trap for EXIT the shell handles the signals that would
 * end it: it stops what runs, and when the trap ran and everything is saved, exec_end_by_signal ends it with the
 * signal.
 */
extern volatile sig_atomic_t shell_terminating;

void exec_end_by_signal();

/* exec_traps_child
 * In a forked child: traps aren't inherited, signals that were ignored stay ignored (like other shells).
 */
void exec_traps_child(Shell* restrict shell);

/* exec_fork_shell
 * fork for a part of the shell that goes on as a shell, with exec_traps_child (and signal_reset when reset is set). A
 * signal that arrives before that is for the child's own handling, not lost in the parent's handler.
 * Returns: like fork.
 */
[[nodiscard]]
pid_t exec_fork_shell(Shell* restrict shell, bool reset);
