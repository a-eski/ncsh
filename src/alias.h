/* Copyright ncsh (C) by Alex Eski 2025 */

#pragma once

#include "arena.h"
#include "eskilib/str.h"

typedef struct {
    Str* alias;
    Str* actual_command;
} Alias;

/* alias_check
 * Return the actual command for input if it is an alias.
 */
Str alias_check(Str alias);

/* alias_name
 * Returns: the name of alias number i, NULL when there are fewer.
 */
[[nodiscard]]
const char* alias_name(size_t i);

/* alias_add
 * Add an alias from a line read from .ncshrc config file.
 * val is in form "cmd=command".
 */
void alias_add(Str alias, Arena* restrict arena);

/* alias_add_new
 * Add an alias and its command value.
 */
void alias_add_new(Str alias, Str command, Arena* restrict arena);

/* alias_remove
 * Remove the alias named alias. Returns: false when there's no such alias.
 */
bool alias_remove(Str alias);

/* alias_set
 * Define name as an alias for value, replacing an alias with the same name.
 */
void alias_set(Str name, Str value, Arena* restrict arena);

/* alias_print_one
 * Print alias name='value'. Returns: false when there's no such alias.
 */
bool alias_print_one(int fd, Str name);

/* alias_delete
 * Delete all aliases.
 */
void alias_delete();

/* alias_reset
 * Forget all aliases and the alias table itself, for when the arena holding them is freed (tests, fuzzers).
 * Unlike alias_delete, the next alias_add allocates a new table.
 */
void alias_reset();

/* alias_print
 * Print all the aliases, alias name='value' like bash.
 */
void alias_print(int fd);
