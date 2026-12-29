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

    // reading from a file descriptor (a script on stdin): lines are read when they're needed, so commands in the
    // script that read stdin (read, cat) get the lines after the command running, like other shells
    int fd;           // -1 when source is the whole script
    size_t capacity;  // of source.value, malloc'd
    bool eof;
} Script;

/* script_init
 * Start reading source (does not need to be null terminated, source.length is the number of characters).
 */
Script script_init(Str source);

/* script_init_fd
 * Read the script from fd as it runs. Free it with script_free.
 */
Script script_init_fd(int fd);

/* script_free
 * Free what script_init_fd allocated.
 */
void script_free(Script* restrict script);

/* script_next
 * Get the next complete command: one line, or as many lines as it takes for the parser to see a complete command
 * (a quote, if ... fi, a trailing | or &&, a here-document's body ...). The lines keep their newlines.
 * Lines with only whitespace or a comment are skipped.
 * Returns: false at the end of the script. Otherwise cmd is the command (null terminated, length includes the null
 * terminator), allocated in scratch.
 */
[[nodiscard]]
bool script_next(Script* restrict script, Str* restrict cmd, Arena* restrict scratch);
