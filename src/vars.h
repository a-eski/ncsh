/* Copyright ncsh (C) by Alex Eski 2025 */
/* vars.h: stores variable values in a hash table */

#pragma once

#include "eskilib/str.h"
#include "types.h"

/* Ownership
 * A value (the text, Array or Assoc) is on the heap and belongs to exactly one place: a variable, an array element, or
 * a Var taken out with var_take. It's freed when it's replaced. Setting copies, so callers can pass temporary memory.
 *
 * What the functions here return is borrowed: valid until that variable changes. Expanding a word or evaluating
 * arithmetic can change any variable (${x:=y}, $((x=1))), so use a value before doing that, or copy it to scratch
 * first.
 */

void vars_new(Shell* restrict shell);

/* vars_free
 * Free every variable and the positional parameters, when the shell exits.
 */
void vars_free(Shell* restrict shell);

/* vars_at
 * Returns: variable number i, up to vars->table.count. Its name is vars->table.keys[i]. It can be V_EMPTY.
 */
[[nodiscard]]
Var* vars_at(const Vars* restrict vars, size_t i);

/* var_clear
 * Free the value: the variable becomes V_EMPTY, and isn't readonly and has no attributes.
 */
void var_clear(Var* restrict var);

/* var_take
 * Move the value out of the variable, which becomes V_EMPTY. The caller owns the value: give it to var_put or
 * var_clear.
 */
[[nodiscard]]
Var var_take(Var* restrict var);

/* var_put
 * Free the variable's value and move value into it.
 */
void var_put(Var* restrict var, Var value);

/* Name references (declare -n REF=NAME)
 * The functions that take a name use the variable it refers to. Only vars_slot and vars_add_or_get return the reference
 * itself.
 */

/* vars_resolve
 * Returns: the name key refers to, key itself when it isn't a reference. Borrowed from the reference.
 */
[[nodiscard]]
Str vars_resolve(Vars* restrict vars, Str key);

/* vars_ref_set
 * Make key a reference to the variable named target.
 * Returns: false when it's readonly (the error was printed).
 */
[[nodiscard]]
bool vars_ref_set(Shell* restrict shell, Str key, Str target);

/* vars_env_get
 * Returns: the value key has in the environment, NULL when it isn't there, or hidden by a local variable without a
 * value. For when vars_get returns NULL: variables the shell started with are only in the environment until they're
 * assigned. Valid until the environment changes.
 */
[[nodiscard]]
const char* vars_env_get(Vars* restrict vars, Str key);

/* vars_export
 * export NAME, and export -n NAME when exported is false: the variable keeps its value.
 */
void vars_export(Shell* restrict shell, Str key, bool exported);

/* vars_get
 * Returns: the variable named key, or NULL when it isn't set. Never adds key to the table.
 */
[[nodiscard]]
Var* vars_get(Vars* restrict vars, Str key);

/* vars_str
 * The value of a variable the shell itself uses, like IFS or PS3: the shell's variable, or the environment's.
 * Returns: {0} when it isn't set, or is an array. Borrowed, valid until the variable or the environment changes.
 */
[[nodiscard]]
Str vars_str(Vars* restrict vars, Str key);

/* vars_slot
 * Returns: the variable named key, also when it has no value (unset, or readonly without one). NULL when it isn't in
 * the table.
 */
[[nodiscard]]
Var* vars_slot(Vars* restrict vars, Str key);

/* vars_add_or_get
 * Returns: the variable named key, adding it when it isn't in the table yet (the value is V_EMPTY then). NULL only when
 * key is empty. The key is copied, so it can point to temporary memory.
 */
[[nodiscard]]
Var* vars_add_or_get(Vars* restrict vars, Str key);

/* vars_set_str
 * Set the variable named key to a copy of value: element 0 when it's an array. What declare -i, -l and -u do to a value
 * isn't done here, see word_attributes.
 * Variables that are in the environment (like PATH) are updated there too, so commands see the new value.
 * Returns: false when it's readonly (the error was printed).
 */
[[nodiscard]]
bool vars_set_str(Shell* restrict shell, Str key, Str value);

/* vars_set_num
 * vars_set_str with an integer.
 */
[[nodiscard]]
bool vars_set_num(Shell* restrict shell, Str key, long long value);

/* vars_append_str
 * NAME+=value: append to the string, or to element 0 of an array. The string has room to grow, so appending in a loop
 * doesn't copy it each time. value must not be the variable's own.
 * from_env: when the variable isn't set, start from the environment's value.
 * Returns: false when it's readonly (the error was printed).
 */
bool vars_append_str(Shell* restrict shell, Str key, Str value, bool from_env);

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
 * Set the element at idx to a copy of value.
 */
void array_set(Array* restrict a, int64_t idx, Str value);

void array_unset(Array* restrict a, int64_t idx);

/* vars_array_get
 * Returns: the array named key, NULL when it isn't an array.
 */
[[nodiscard]]
Array* vars_array_get(Vars* restrict vars, Str key);

/* vars_array
 * The array named key, to change: a scalar becomes an array with its value at 0, an unset variable an empty array.
 * clear: a new empty array replaces whatever was there (NAME=(...)).
 * Returns: NULL when the variable is readonly (the error was printed).
 */
[[nodiscard]]
Array* vars_array(Shell* restrict shell, Str key, bool clear);

/* Associative arrays (bash's declare -A) */

[[nodiscard]]
Str* assoc_get(Assoc* restrict m, Str key);

void assoc_set(Assoc* restrict m, Str key, Str value);

void assoc_unset(Assoc* restrict m, Str key);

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
