/* Copyright ncsh (C) by Alex Eski 2025 */

#pragma once

#include "eskilib/str.h"

/* alias_check
 * Return the actual command for input if it is an alias.
 */
Str alias_check(Str alias);

/* alias_name
 * Returns: the name of alias number i, NULL when there are fewer.
 */
[[nodiscard]]
const char* alias_name(size_t i);

/* alias_remove
 * Remove the alias named alias. Returns: false when there's no such alias.
 */
bool alias_remove(Str alias);

/* alias_set
 * Define name as an alias for value, replacing an alias with the same name.
 */
void alias_set(Str name, Str value);

/* alias_print_one
 * Print alias name='value'. Returns: false when there's no such alias.
 */
bool alias_print_one(Str name, Arena scratch);

/* alias_delete
 * Delete all aliases.
 */
void alias_delete();

/* alias_print
 * Print all the aliases, alias name='value' like bash.
 */
void alias_print(Arena scratch);
