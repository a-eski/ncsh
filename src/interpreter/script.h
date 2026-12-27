/* Copyright ncsh (C) by Alex Eski 2025 */
/* script.h: split a script (a file, stdin, or a -c argument) into complete commands for the interpreter */

#pragma once

#include <stddef.h>

#include "../arena.h"
#include "../eskilib/str.h"

/* Script
 * A script being read command by command.
 * source is the whole script, pos is where the next command starts.
 */
typedef struct {
    Str source;
    size_t pos;
    size_t line;      // line number of the next line, starts at 1
    size_t cmd_line;  // line number the last command returned by script_next started on
    bool unterminated; // the script ended inside a quote or a construct like if without fi
} Script;

/* script_init
 * Start reading source (does not need to be null terminated, source.length is the number of characters).
 */
Script script_init(Str source);

/* script_next
 * Get the next complete command: one line, or several lines when a quote, a construct (if/fi, for/while/until ...
 * done, case/esac, { }), a trailing |, &&, || or a trailing backslash continues it on the next line.
 * Comments are removed and the lines are joined into one line the lexer and parser understand:
 * "if true; then\n echo a\nfi" becomes "if true; then echo a; fi".
 * Lines with only whitespace or a comment are skipped.
 * Returns: false at the end of the script. Otherwise cmd is the command (null terminated, length includes the null
 * terminator), allocated in scratch.
 */
[[nodiscard]]
bool script_next(Script* restrict script, Str* restrict cmd, Arena* restrict scratch);
