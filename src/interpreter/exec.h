/* Copyright ncsh (C) by Alex Eski 2025 */
/* exec.h: runs the syntax tree from parse.c */

#pragma once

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

/* exec_unset_function
 * Remove the function named name (unset -f).
 */
void exec_unset_function(Shell* restrict shell, Str name);

/* exec_exit_trap
 * Run the EXIT trap, once, when the shell exits.
 */
void exec_exit_trap(Shell* restrict shell, Arena scratch);
