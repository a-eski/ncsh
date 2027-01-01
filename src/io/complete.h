/* Copyright ncsh (C) by Alex Eski 2026 */
/* complete.h: tab completion, for ncsh and ncsh-bash: commands, variables and paths */

#pragma once

#include <stddef.h>

#include "../arena.h"
#include "bestline.h"

#define COMPLETE_MAX 4096

typedef struct {
    char* value;
    bool is_dir; // or anything else that isn't followed by a space
    bool as_is;  // inserted without escaping
} Candidate;

typedef struct {
    size_t count;
    Candidate items[COMPLETE_MAX];
} Candidates;

/* the command around the cursor, split like bash does for completion functions (COMP_WORDS) */
typedef struct {
    size_t start;      // where it starts in the line, without what's before it: assignments, if, !, ...
    size_t text_start; // where the text that a completion replaces starts, it ends at the cursor
    char quote;        // the quote that text is in, 0 without
    size_t count;      // at least 1: the last word is the one at the cursor, it can be empty
    char** words;
} Command_Line;

/* Completion_Source
 * What only the shell knows. commands and variables add the names that start with the len characters at start.
 */
typedef struct {
    // commands other than the programs in PATH: builtins, functions, aliases
    void (*commands)(const char* start, size_t len, Candidates* restrict c, Arena* restrict a);
    void (*variables)(const char* start, size_t len, Candidates* restrict c, Arena* restrict a);
    // completions for the command's arguments, NULL without any. Returns: false when paths are to be completed instead
    bool (*arguments)(const char* line, size_t len, const Command_Line* restrict command, Candidates* restrict c,
                      Arena* restrict a);
    const char* const* dir_commands; // commands that only take directories, ends with NULL. NULL without any
    const char* word_breaks;         // characters that are words by themselves (COMP_WORDBREAKS), NULL for bash's
} Completion_Source;

/* complete_line
 * Complete what's before pos in buf: a command, a variable, an argument or a path.
 */
void complete_line(const char* buf, size_t pos, const Completion_Source* restrict source,
                   bestlineCompletions* restrict lc, Arena scratch);

/* complete_split_command
 * line is up to the cursor. breaks: like word_breaks above.
 */
[[nodiscard]]
Command_Line complete_split_command(const char* line, size_t len, const char* breaks, Arena* restrict scratch);

/* complete_candidate_add
 * Add a copy of the len characters at value. Does nothing when there are COMPLETE_MAX already.
 */
void complete_candidate_add(Candidates* restrict c, const char* value, size_t len, bool is_dir, Arena* restrict a);

[[nodiscard]]
char* complete_strndup(const char* s, size_t n, Arena* restrict a);
