/* Copyright ncsh (C) by Alex Eski 2027 */
/* more.h: bash's builtins for a login shell that don't need the executor: umask, ulimit, times, getopts, let, hash,
 * pushd, popd and dirs */

#pragma once

#include "../arena.h"
#include "../eskilib/str.h"
#include "../types.h"

/* more_name
 * Returns: the name of builtin number i of this file, {0} when there are fewer.
 */
[[nodiscard]]
Str more_name(size_t i);

/* more_is
 * Whether name is one of these builtins.
 */
[[nodiscard]]
bool more_is(Str name);

/* more_run
 * Run argv when argv[0] is one of them, setting status. Returns: false when it isn't.
 */
bool more_run(Str* restrict argv, size_t argc, Shell* restrict shell, Arena* restrict scratch, int* restrict status);

/* more_free
 * Free the paths of programs and the stack of directories.
 */
void more_free(Shell* restrict shell);

/* find_in_path
 * Returns: the program name in $PATH (allocated in scratch), name itself when it has a / and can be run, or NULL.
 */
[[nodiscard]]
char* find_in_path(const char* restrict name, Arena* restrict scratch);

/* find_in_path_list
 * The next program name in *list, directories like in $PATH. *list is moved after its directory, NULL after the last.
 */
[[nodiscard]]
char* find_in_path_list(const char* restrict name, const char** restrict list, Arena* restrict scratch);

/* program_lookup
 * The path of the program name, from those the hash builtin shows. One that isn't there is looked up in $PATH and
 * added. Counts as a hit: it's about to run.
 * Returns: NULL when it isn't found, or name has a /. Valid until the table changes.
 */
[[nodiscard]]
const char* program_lookup(Shell* restrict shell, Str name, Arena* restrict scratch);

/* program_path
 * Returns: the path the hash builtin has for name, NULL when it has none.
 */
[[nodiscard]]
const char* program_path(Shell* restrict shell, Str name);

/* dirs_get, dirs_find
 * Directory number i of the stack of pushd, 0 is the current one. dirs_find takes what's after the ~ in ~1, ~+1 and ~-1
 * (from the end). Returns: dirs_find NULL when there are fewer.
 */
[[nodiscard]]
Str dirs_get(Shell* restrict shell, long i, Arena* restrict scratch);

[[nodiscard]]
const char* dirs_find(Shell* restrict shell, const char* restrict spec, Arena* restrict scratch);
