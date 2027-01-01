/* Copyright ncsh (C) by Alex Eski 2026 */
/* history.h: the history file, one command per line. All open ncsh and ncsh-bash sessions share it, so a session never
 * writes what it has in memory over it: commands are appended as they're run, and what removes lines works on the
 * lines that are in the file at that time. A lock on the file (flock) keeps these apart. */

#pragma once

#include <stddef.h>

/* When the file gets larger than HISTORY_FILE_MAX_BYTES, the last HISTORY_FILE_KEEP commands are kept: as many as
 * the line editor loads (BESTLINE_MAX_HISTORY). They're less than half of the maximum size, so that a file with very
 * long commands isn't rewritten each time. */
#define HISTORY_FILE_MAX_BYTES (512 * 1024)
#define HISTORY_FILE_KEEP 1024

/* history_file_append
 * Add a command to the end of the file, unless it's the same as the last one there. Commands of more than one line
 * aren't saved. The file is created when there isn't one.
 * Returns: false when it couldn't be saved.
 */
bool history_file_append(const char* restrict file, const char* restrict command);

/* history_file_clean
 * Remove duplicates (the first one stays), and the command rm when it isn't NULL.
 * found: set to whether rm was in the file, can be NULL.
 * Returns: false when the file couldn't be changed, it's as it was then.
 */
[[nodiscard]]
bool history_file_clean(const char* restrict file, const char* restrict rm, bool* restrict found);
