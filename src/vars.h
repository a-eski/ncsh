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

/* vars_unset
 * Remove the variable named key, from the environment too.
 * Returns: false when it's readonly (the error was printed).
 */
bool vars_unset(Shell* restrict shell, Str key);
