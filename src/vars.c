/* Copyright ncsh (C) by Alex Eski 2025 */
/* vars.c: stores variable values in a hash table */

#define _POSIX_C_SOURCE 200809L

#include <stdint.h>
#include <stdio.h>
#include <assert.h>
#include <stdlib.h>
#include <string.h>

#include "arena.h"
#include "vars.h"
#include "eskilib/str.h"

void vars_new(Shell* restrict shell)
{
    assert(shell);

    shell->vars = arena_malloc(&shell->arena, 1, Vars);
}

#define VARS_FNV_OFFSET 14695981039346656037ULL
#define VARS_FNV_PRIME 1099511628211ULL

/* vars_hash
 * FNV-1a. Was a loop starting at the FNV offset instead of 0, so it never ran and every key hashed the same.
 */
[[nodiscard]]
static uint64_t vars_hash(Str key)
{
    uint64_t hash = VARS_FNV_OFFSET;
    size_t len = key.length ? key.length - 1 : 0; // length includes the null terminator
    for (size_t i = 0; i < len; ++i) {
        hash ^= (uint8_t)key.value[i];
        hash *= VARS_FNV_PRIME;
    }
    return hash;
}

/* Keys are compared by length (which includes the null terminator), they don't need to be null terminated:
 * lookups pass names from the middle of a word.
 */
[[nodiscard]]
static bool vars_key_eq(Str a, Str b)
{
    return a.length == b.length && !memcmp(a.value, b.value, a.length - 1);
}

/* vars_find
 * Returns: index of key's slot, or of the empty slot where it would go. var_size when the table is full and key isn't in it.
 */
[[nodiscard]]
static size_t vars_find(Vars* restrict vars, Str key)
{
    constexpr size_t mask = var_size - 1;
    size_t i = (size_t)vars_hash(key) & mask;
    for (size_t probes = 0; probes < var_size; ++probes, i = (i + 1) & mask) {
        if (!vars->keys[i].value || vars_key_eq(vars->keys[i], key)) {
            return i;
        }
    }
    return var_size;
}

Var* vars_get(Vars* restrict vars, Str key)
{
    assert(vars);
    if (!key.value || key.length < 2) {
        return NULL;
    }

    size_t i = vars_find(vars, key);
    if (i == var_size || !vars->keys[i].value || vars->vals[i].type == V_EMPTY) {
        return NULL;
    }
    return vars->vals + i;
}

Var* vars_add_or_get(Vars* restrict vars, Str key, Arena* restrict arena)
{
    assert(vars); assert(arena);
    if (!key.value || key.length < 2) {
        return NULL;
    }

    size_t i = vars_find(vars, key);
    if (i == var_size) {
        return NULL;
    }
    if (!vars->keys[i].value) {
        size_t len = key.length - 1;
        char* copy = arena_malloc(arena, len + 1, char);
        memcpy(copy, key.value, len);
        vars->keys[i] = (Str){.value = copy, .length = len + 1};
        vars->vals[i] = (Var){0};
    }
    return vars->vals + i;
}

bool vars_set_str(Shell* restrict shell, Str key, Str value)
{
    assert(shell);
    Var* var = vars_add_or_get(shell->vars, key, &shell->arena);
    if (!var) {
        return false;
    }
    if (var->readonly) {
        fprintf(stderr, "ncsh: %.*s: readonly variable\n", (int)(key.length - 1), key.value);
        return false;
    }

    size_t len = value.length ? value.length - 1 : 0;
    char* copy = arena_malloc(&shell->arena, len + 1, char);
    if (len) {
        memcpy(copy, value.value, len);
    }
    *var = Var_s(((Str){.value = copy, .length = len + 1}));
    var->readonly = false;

    // keep exported variables exported: commands get the environment, not the shell's variables
    size_t key_len = key.length - 1;
    char name[256];
    if (key_len < sizeof(name)) {
        memcpy(name, key.value, key_len);
        name[key_len] = 0;
        if (getenv(name) || shell->opt.allexport) { // set -a exports every assignment
            setenv(name, copy, 1);
        }
    }
    return true;
}

bool vars_unset(Shell* restrict shell, Str key)
{
    assert(shell);
    Var* var = vars_get(shell->vars, key);
    if (var && var->readonly) {
        fprintf(stderr, "ncsh: unset: %.*s: cannot unset: readonly variable\n", (int)(key.length - 1), key.value);
        return false;
    }
    if (var) {
        *var = (Var){0};
    }
    unsetenv(key.value);
    return true;
}
