/* Copyright ncsh (C) by Alex Eski 2026 */
/* complete.h: tab completion, for ncsh and ncsh-bash: commands, variables and paths */

#pragma once

#include <stddef.h>

#include "../arena.h"
#include "../eskilib/str.h"
#include "bestline.h"

typedef struct {
    Str value;   // first: candidates are sorted with estrorder
    bool is_dir; // or anything else that isn't followed by a space
    bool as_is;  // inserted without escaping
} Candidate;

/* Candidates
 * {0} is an empty one. They're in the arena passed to complete_candidate_add.
 */
typedef struct {
    size_t count;
    size_t capacity;
    Candidate* items;
} Candidates;

/* the command around the cursor, split like bash does for completion functions (COMP_WORDS) */
typedef struct {
    size_t start;      // where it starts in the line, without what's before it: assignments, if, !, ...
    size_t text_start; // where the text that a completion replaces starts, it ends at the cursor
    char quote;        // the quote that text is in, 0 without
    size_t count;      // at least 1: the last word is the one at the cursor, it can be empty
    Str* words;
} Command_Line;

/* Completion_Source
 * What only the shell knows. commands and variables add the names that start with start.
 */
typedef struct {
    // commands other than the programs in PATH: builtins, functions, aliases
    void (*commands)(Str start, Candidates* restrict c, Arena* restrict a);
    void (*variables)(Str start, Candidates* restrict c, Arena* restrict a);
    // completions for the command's arguments, NULL without any. line is up to the cursor.
    // Returns: false when paths are to be completed instead
    bool (*arguments)(Str line, const Command_Line* restrict command, Candidates* restrict c, Arena* restrict a);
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
Command_Line complete_split_command(Str line, const char* breaks, Arena* restrict scratch);

/* complete_candidate_add
 * The text of the candidate isn't copied.
 */
void complete_candidate_add(Candidates* restrict c, Candidate candidate, Arena* restrict a);

/* complete_programs
 * Add the programs in PATH that start with start. What's in the directories is remembered.
 */
void complete_programs(Str start, Candidates* restrict c, Arena* restrict a);
