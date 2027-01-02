/* Copyright ncsh (C) by Alex Eski 2025 */
/* interpreter.h: interpreter interface for ncsh */

#pragma once

#include "../types.h"
#include "script.h"

/* interpreter_run
 * Lex, parse, perform semantic analysis, and execute.
 * Pass in copy of scratch arena so it is valid for scope of interpreter, then resets when scope ends.
 * The scratch arena needs to be valid for scope of interpreter_run, since values are stored in the scratch arena.
 * Do not change scratch arena to Arena*.
 * The exit status of the command is stored in shell->status.
 * Returns: EXIT_SUCCESS to keep going, EXIT_SUCCESS_END when the exit builtin ran, EXIT_SYNTAX_ERROR when the input
 * couldn't be parsed, EXIT_FAILURE on an unrecoverable failure. In interactive mode, EXIT_INCOMPLETE when the input
 * needs more lines (if without fi, an open quote): nothing ran.
 */
int interpreter_run(Shell* restrict shell, Arena scratch);

/* interpreter_run_next
 * Run the next command of script, whose first line is line number base.
 * rv is what interpreter_run returned.
 * Returns: false when nothing ran: at the end, or when the rest of it isn't a complete command (script->unterminated).
 */
[[nodiscard]]
bool interpreter_run_next(Shell* restrict shell, Script* restrict script, size_t base, int* restrict rv, Arena scratch);

/* interpreter_run_source
 * Run source (several lines, like a script or the inside of $( )) command by command.
 * Returns: like interpreter_run, EXIT_SUCCESS after the last command.
 */
int interpreter_run_source(Shell* restrict shell, Str source, Arena scratch);

/* interpreter_command_substitution
 * $(cmd): run cmd in a forked copy of the shell and capture its output.
 * Returns: the output without trailing newlines (allocated in scratch). status is cmd's exit status.
 */
Str interpreter_command_substitution(Shell* restrict shell, Str cmd, Arena* restrict scratch, int* restrict status);

#include "lex.h"

/* interpreter_expand_aliases
 * Replace the aliases in lexemes, like bash does before parsing (interactive shells).
 */
void interpreter_expand_aliases(Lexemes* restrict lexemes, Arena* restrict scratch);

/* interpreter_process_substitution
 * <(cmd) (output false) and >(cmd): run cmd in a child connected to a pipe. The shell's end stays open until the
 * command that uses it finishes (interpreter_process_substitutions_end).
 * Returns: the path of the shell's end, /dev/fd/N (allocated in scratch).
 */
Str interpreter_process_substitution(Shell* restrict shell, Str cmd, bool output, Arena* restrict scratch);

/* interpreter_process_substitutions_end
 * Close the process substitutions opened since mark (shell->procsub_count before the command).
 */
void interpreter_process_substitutions_end(Shell* restrict shell, size_t mark);
