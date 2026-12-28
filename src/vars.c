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
    if (var->type == V_ARRAY) { // NAME=value on an array sets its element 0, like bash
        array_set(var->val.a, 0, (Str){.value = copy, .length = len + 1}, &shell->arena);
        return true;
    }
    if (var->type == V_ASSOC) { // and on an associative array the element "0"
        assoc_set(var->val.m, Str_Lit("0"), (Str){.value = copy, .length = len + 1}, &shell->arena);
        return true;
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

/* Arrays */

[[nodiscard]]
static size_t array_find(Array* restrict a, int64_t idx, bool* restrict found)
{
    // binary search: the position of idx, or where it would be inserted
    size_t lo = 0, hi = a->count;
    while (lo < hi) {
        size_t mid = lo + (hi - lo) / 2;
        if (a->idx[mid] < idx) {
            lo = mid + 1;
        }
        else {
            hi = mid;
        }
    }
    *found = lo < a->count && a->idx[lo] == idx;
    return lo;
}

Str* array_get(Array* restrict a, int64_t idx)
{
    if (!a) {
        return NULL;
    }
    bool found;
    size_t i = array_find(a, idx, &found);
    return found ? &a->vals[i] : NULL;
}

int64_t array_max(Array* restrict a)
{
    return a && a->count ? a->idx[a->count - 1] : -1;
}

void array_set(Array* restrict a, int64_t idx, Str value, Arena* restrict arena)
{
    size_t len = value.length ? value.length - 1 : 0;
    char* copy = arena_malloc(arena, len + 1, char);
    if (len) {
        memcpy(copy, value.value, len);
    }
    copy[len] = 0;
    Str v = {.value = copy, .length = len + 1};

    bool found;
    size_t i = array_find(a, idx, &found);
    if (found) {
        a->vals[i] = v;
        return;
    }
    if (a->count == a->cap) {
        size_t capacity = a->cap ? a->cap * 2 : 8;
        int64_t* idxs = arena_malloc(arena, capacity, int64_t);
        Str* vals = arena_malloc(arena, capacity, Str);
        if (a->count) {
            memcpy(idxs, a->idx, a->count * sizeof(int64_t));
            memcpy(vals, a->vals, a->count * sizeof(Str));
        }
        a->idx = idxs;
        a->vals = vals;
        a->cap = capacity;
    }
    memmove(a->idx + i + 1, a->idx + i, (a->count - i) * sizeof(int64_t));
    memmove(a->vals + i + 1, a->vals + i, (a->count - i) * sizeof(Str));
    a->idx[i] = idx;
    a->vals[i] = v;
    ++a->count;
}

void array_unset(Array* restrict a, int64_t idx)
{
    bool found;
    size_t i = array_find(a, idx, &found);
    if (!found) {
        return;
    }
    memmove(a->idx + i, a->idx + i + 1, (a->count - i - 1) * sizeof(int64_t));
    memmove(a->vals + i, a->vals + i + 1, (a->count - i - 1) * sizeof(Str));
    --a->count;
}

Array* vars_array_get(Vars* restrict vars, Str key)
{
    Var* var = vars_get(vars, key);
    return var && var->type == V_ARRAY ? var->val.a : NULL;
}

Array* vars_array(Shell* restrict shell, Str key, bool clear)
{
    assert(shell);
    Var* var = vars_add_or_get(shell->vars, key, &shell->arena);
    if (!var) {
        return NULL;
    }
    if (var->readonly) {
        fprintf(stderr, "ncsh: %.*s: readonly variable\n", (int)(key.length - 1), key.value);
        return NULL;
    }
    if (var->type == V_ARRAY && !clear) {
        return var->val.a;
    }

    Array* a = arena_malloc(&shell->arena, 1, Array);
    if (!clear && (var->type == V_STR || var->type == V_NUM)) { // a scalar becomes element 0
        Str old = var->type == V_STR ? var->val.s : *numtostr(var->val.n, &shell->arena);
        array_set(a, 0, old, &shell->arena);
    }
    var->type = V_ARRAY;
    var->val.a = a;
    return a;
}

/* Associative arrays */

[[nodiscard]]
static uint32_t assoc_hash(Str key)
{
    uint32_t h = 2166136261u; // FNV-1a
    for (size_t i = 0; i + 1 < key.length; ++i) {
        h ^= (unsigned char)key.value[i];
        h *= 16777619u;
    }
    return h;
}

static void assoc_reindex(Assoc* restrict m, Arena* restrict arena)
{
    size_t nslots = 16;
    while (nslots < m->count * 2 + 2) {
        nslots *= 2;
    }
    if (nslots != m->nslots) {
        m->slots = arena_malloc(arena, nslots, uint32_t);
        m->nslots = nslots;
    }
    else {
        memset(m->slots, 0, nslots * sizeof(uint32_t));
    }
    for (size_t i = 0; i < m->count; ++i) {
        size_t s = assoc_hash(m->keys[i]) & (m->nslots - 1);
        while (m->slots[s]) {
            s = (s + 1) & (m->nslots - 1);
        }
        m->slots[s] = (uint32_t)i + 1;
    }
}

/* assoc_find
 * Returns: the position of key, or count when it isn't there.
 */
[[nodiscard]]
static size_t assoc_find(Assoc* restrict m, Str key)
{
    if (!m->nslots) {
        return m->count;
    }
    size_t s = assoc_hash(key) & (m->nslots - 1);
    while (m->slots[s]) {
        size_t i = m->slots[s] - 1;
        if (estrcmp(m->keys[i], key)) {
            return i;
        }
        s = (s + 1) & (m->nslots - 1);
    }
    return m->count;
}

Str* assoc_get(Assoc* restrict m, Str key)
{
    if (!m) {
        return NULL;
    }
    size_t i = assoc_find(m, key);
    return i < m->count ? &m->vals[i] : NULL;
}

void assoc_set(Assoc* restrict m, Str key, Str value, Arena* restrict arena)
{
    Str v = *estrdup(&value, arena);
    size_t i = assoc_find(m, key);
    if (i < m->count) {
        m->vals[i] = v;
        return;
    }
    if (m->count == m->cap) {
        size_t capacity = m->cap ? m->cap * 2 : 8;
        Str* keys = arena_malloc(arena, capacity, Str);
        Str* vals = arena_malloc(arena, capacity, Str);
        if (m->count) {
            memcpy(keys, m->keys, m->count * sizeof(Str));
            memcpy(vals, m->vals, m->count * sizeof(Str));
        }
        m->keys = keys;
        m->vals = vals;
        m->cap = capacity;
    }
    m->keys[m->count] = *estrdup(&key, arena);
    m->vals[m->count] = v;
    ++m->count;
    if (m->count * 2 + 2 > m->nslots) {
        assoc_reindex(m, arena);
    }
    else {
        size_t s = assoc_hash(key) & (m->nslots - 1);
        while (m->slots[s]) {
            s = (s + 1) & (m->nslots - 1);
        }
        m->slots[s] = (uint32_t)m->count;
    }
}

void assoc_unset(Assoc* restrict m, Str key, Arena* restrict arena)
{
    size_t i = assoc_find(m, key);
    if (i >= m->count) {
        return;
    }
    memmove(m->keys + i, m->keys + i + 1, (m->count - i - 1) * sizeof(Str));
    memmove(m->vals + i, m->vals + i + 1, (m->count - i - 1) * sizeof(Str));
    --m->count;
    assoc_reindex(m, arena); // positions after i moved
}

Assoc* vars_assoc_get(Vars* restrict vars, Str key)
{
    Var* var = vars_get(vars, key);
    return var && var->type == V_ASSOC ? var->val.m : NULL;
}

Assoc* vars_assoc(Shell* restrict shell, Str key, bool clear)
{
    assert(shell);
    Var* var = vars_add_or_get(shell->vars, key, &shell->arena);
    if (!var) {
        return NULL;
    }
    if (var->readonly) {
        fprintf(stderr, "ncsh: %.*s: readonly variable\n", (int)(key.length - 1), key.value);
        return NULL;
    }
    if (var->type == V_ASSOC && !clear) {
        return var->val.m;
    }
    if (var->type == V_ARRAY) {
        fprintf(stderr, "ncsh: %.*s: cannot convert indexed to associative array\n", (int)(key.length - 1), key.value);
        return NULL;
    }
    Assoc* m = arena_malloc(&shell->arena, 1, Assoc);
    if (!clear && (var->type == V_STR || var->type == V_NUM)) { // a scalar becomes the element "0"
        Str old = var->type == V_STR ? var->val.s : *numtostr(var->val.n, &shell->arena);
        assoc_set(m, Str_Lit("0"), old, &shell->arena);
    }
    var->type = V_ASSOC;
    var->val.m = m;
    return m;
}
