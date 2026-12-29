/* Copyright ncsh (C) by Alex Eski 2025 */
/* vars.h: stores variable values in a hash table */

#pragma once

#include "eskilib/str.h"
#include "types.h"

#define Var_n(num) (Var){.type = V_NUM, .val.n = (num)} // parameter not named n: it would also replace the field name

#define Var_s(str) (Var){.type = V_STR, .val.s = str}

void vars_new(Shell* restrict shell);

/* vars_get
 * Returns: the variable named key, or NULL when it isn't set. Never adds key to the table.
 */
[[nodiscard]]
Var* vars_get(Vars* restrict vars, Str key);

/* vars_add_or_get
 * Returns: the slot for the variable named key, adding it when it isn't in the table yet (the value is V_EMPTY then).
 * The key is copied into arena when it's added, so it can point to temporary memory.
 * Returns NULL when the table is full.
 */
[[nodiscard]]
Var* vars_add_or_get(Vars* restrict vars, Str key, Arena* restrict arena);

/* vars_set_str
 * Set the variable named key to a copy of value (both copied into the shell arena).
 * Variables that are in the environment (like PATH) are updated there too, so commands see the new value.
 * Returns: false when the table is full.
 */
bool vars_set_str(Shell* restrict shell, Str key, Str value);

/* Arrays (bash's indexed arrays) */

/* array_get
 * Returns: the element at idx, or NULL when it isn't set.
 */
[[nodiscard]]
Str* array_get(Array* restrict a, int64_t idx);

/* array_max
 * Returns: the largest index, -1 when the array is empty.
 */
[[nodiscard]]
int64_t array_max(Array* restrict a);

/* array_set
 * Set the element at idx to a copy of value (in arena).
 */
void array_set(Array* restrict a, int64_t idx, Str value, Arena* restrict arena);

void array_unset(Array* restrict a, int64_t idx);

/* vars_array_get
 * Returns: the array named key, NULL when it isn't an array.
 */
[[nodiscard]]
Array* vars_array_get(Vars* restrict vars, Str key);

/* vars_array
 * The array named key, to change: a scalar becomes an array with its value at 0, an unset variable an empty array.
 * clear: a new empty array replaces whatever was there (NAME=(...)).
 * Returns: NULL when the variable is readonly (the error was printed) or the table is full.
 */
[[nodiscard]]
Array* vars_array(Shell* restrict shell, Str key, bool clear);

/* Associative arrays (bash's declare -A) */

[[nodiscard]]
Str* assoc_get(Assoc* restrict m, Str key);

void assoc_set(Assoc* restrict m, Str key, Str value, Arena* restrict arena);

void assoc_unset(Assoc* restrict m, Str key, Arena* restrict arena);

/* vars_assoc_get
 * Returns: the associative array named key, NULL when it isn't one.
 */
[[nodiscard]]
Assoc* vars_assoc_get(Vars* restrict vars, Str key);

/* vars_assoc
 * The associative array named key, to change (declare -A): an unset variable becomes an empty one, a scalar one with
 * its value at "0". clear: a new empty one replaces it (NAME=(...)).
 * Returns: NULL when the variable is readonly or an indexed array (the error was printed).
 */
[[nodiscard]]
Assoc* vars_assoc(Shell* restrict shell, Str key, bool clear);

/* vars_unset
 * Remove the variable named key, from the environment too.
 * Returns: false when it's readonly (the error was printed).
 */
bool vars_unset(Shell* restrict shell, Str key);
