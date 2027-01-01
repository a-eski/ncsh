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

constexpr size_t vars_initial_capacity = 128;

extern char** environ;

void vars_new(Shell* restrict shell)
{
    assert(shell);

    shell->vars = heap_malloc(1, Vars);
    shell->vars->slots = heap_malloc(vars_initial_capacity, Var_Entry*);
    shell->vars->capacity = vars_initial_capacity;
}

/* str_own
 * A copy of s on the heap, null terminated.
 */
[[nodiscard]]
static Str str_own(Str s)
{
    size_t len = s.length ? s.length - 1 : 0;
    char* copy = heap_malloc(len + 1, char);
    if (len) {
        memcpy(copy, s.value, len);
    }
    return (Str){.value = copy, .length = len + 1};
}

static void array_free(Array* restrict a)
{
    for (size_t i = 0; i < a->count; ++i) {
        free(a->vals[i].value);
    }
    free(a->idx);
    free(a->vals);
    free(a);
}

static void assoc_free(Assoc* restrict m)
{
    for (size_t i = 0; i < m->count; ++i) {
        free(m->keys[i].value);
        free(m->vals[i].value);
    }
    free(m->keys);
    free(m->vals);
    free(m->slots);
    free(m);
}

void var_clear(Var* restrict var)
{
    assert(var);
    switch (var->type) {
    case V_STR: free(var->val.s.value); break;
    case V_ARRAY: array_free(var->val.a); break;
    case V_ASSOC: assoc_free(var->val.m); break;
    case V_EMPTY: break;
    }
    *var = (Var){0};
}

Var var_take(Var* restrict var)
{
    assert(var);
    Var value = *var;
    *var = (Var){0};
    return value;
}

void var_put(Var* restrict var, Var value)
{
    var_clear(var);
    *var = value;
}

/* var_replace
 * Free the variable's value and move value into it. The attributes stay.
 */
static void var_replace(Var* restrict var, Var value)
{
    value.attrs = var->attrs;
    value.attrs.hidden = false;
    var_put(var, value);
}

/* var_is_unused
 * No value, and nothing else to remember.
 */
[[nodiscard]]
static bool var_is_unused(const Var* restrict var)
{
    return var->type == V_EMPTY && !var->readonly && !var->attrs.exported && !var->attrs.hidden &&
           !var->attrs.nameref && !var->attrs.integer && !var->attrs.lower && !var->attrs.upper;
}

static void var_entry_free(Var_Entry* entry)
{
    var_clear(&entry->var);
    free(entry->name.value);
    free(entry);
}

void vars_free(Shell* restrict shell)
{
    assert(shell);
    free(shell->params_owned);
    shell->params_owned = NULL;
    Vars* vars = shell->vars;
    if (!vars) {
        return;
    }
    for (size_t i = 0; i < vars->capacity; ++i) {
        if (vars->slots[i]) {
            var_entry_free(vars->slots[i]);
        }
    }
    free(vars->slots);
    free(vars);
    shell->vars = NULL;
}

#define VARS_FNV_OFFSET 14695981039346656037ULL
#define VARS_FNV_PRIME 1099511628211ULL

/* vars_hash
 * FNV-1a.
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
 * Returns: index of key's slot, or of the empty slot where it would go. There always is one: the table is never full.
 */
[[nodiscard]]
static size_t vars_find(Vars* restrict vars, Str key, uint64_t hash)
{
    size_t mask = vars->capacity - 1;
    size_t i = (size_t)hash & mask;
    while (vars->slots[i] && (vars->slots[i]->hash != hash || !vars_key_eq(vars->slots[i]->name, key))) {
        i = (i + 1) & mask;
    }
    return i;
}

/* vars_rebuild
 * Make room: drop the entries of variables that were unset, and double the capacity when that isn't enough.
 */
static void vars_rebuild(Vars* restrict vars)
{
    size_t live = 0;
    for (size_t i = 0; i < vars->capacity; ++i) {
        Var_Entry* entry = vars->slots[i];
        live += entry && !var_is_unused(&entry->var);
    }

    Vars old = *vars;
    vars->capacity = live >= old.capacity / 2 ? old.capacity * 2 : old.capacity;
    vars->slots = heap_malloc(vars->capacity, Var_Entry*);
    vars->count = live;
    for (size_t i = 0; i < old.capacity; ++i) {
        Var_Entry* entry = old.slots[i];
        if (!entry) {
            continue;
        }
        if (var_is_unused(&entry->var)) {
            var_entry_free(entry);
            continue;
        }
        size_t k = (size_t)entry->hash & (vars->capacity - 1);
        while (vars->slots[k]) {
            k = (k + 1) & (vars->capacity - 1);
        }
        vars->slots[k] = entry;
    }
    free(old.slots);
}

Var* vars_slot(Vars* restrict vars, Str key)
{
    assert(vars);
    if (!key.value || key.length < 2) {
        return NULL;
    }
    Var_Entry* entry = vars->slots[vars_find(vars, key, vars_hash(key))];
    return entry ? &entry->var : NULL;
}

#define VARS_MAX_REFS 8 // declare -n a=b; declare -n b=a never ends otherwise

Str vars_resolve(Vars* restrict vars, Str key)
{
    for (int i = 0; i < VARS_MAX_REFS; ++i) {
        Var* var = vars_slot(vars, key);
        if (!var || !var->attrs.nameref || var->type != V_STR || var->val.s.length < 2) {
            break;
        }
        key = var->val.s;
    }
    return key;
}

const char* vars_env_get(Vars* restrict vars, Str key)
{
    key = vars_resolve(vars, key);
    Var* var = vars_slot(vars, key);
    if (key.length < 2 || (var && var->attrs.hidden)) {
        return NULL;
    }
    size_t len = key.length - 1;
    for (char** env = environ; env && *env; ++env) { // not getenv: key isn't null terminated
        if (!strncmp(*env, key.value, len) && (*env)[len] == '=') {
            return *env + len + 1;
        }
    }
    return NULL;
}

Var* vars_get(Vars* restrict vars, Str key)
{
    Var* var = vars_slot(vars, key);
    if (var && var->attrs.nameref) {
        var = vars_slot(vars, vars_resolve(vars, key));
    }
    return var && var->type != V_EMPTY ? var : NULL;
}

Var* vars_add_or_get(Vars* restrict vars, Str key)
{
    assert(vars);
    if (!key.value || key.length < 2) {
        return NULL;
    }

    uint64_t hash = vars_hash(key);
    size_t i = vars_find(vars, key, hash);
    if (!vars->slots[i]) {
        if ((vars->count + 1) * 4 > vars->capacity * 3) {
            vars_rebuild(vars);
            i = vars_find(vars, key, hash);
        }
        Var_Entry* entry = heap_malloc(1, Var_Entry);
        *entry = (Var_Entry){.name = str_own(key), .hash = hash};
        vars->slots[i] = entry;
        ++vars->count;
    }
    return &vars->slots[i]->var;
}

/* vars_to_change
 * The variable named key, added when it isn't there. key becomes the name it refers to. NULL when it's readonly (the
 * error is printed).
 */
[[nodiscard]]
static Var* vars_to_change(Shell* restrict shell, Str* restrict name)
{
    assert(shell);
    *name = vars_resolve(shell->vars, *name);
    Str key = *name;
    Var* var = vars_add_or_get(shell->vars, key);
    if (var && var->readonly) {
        fprintf(stderr, "ncsh: %.*s: readonly variable\n", (int)(key.length - 1), key.value);
        return NULL;
    }
    return var;
}

/* vars_env_update
 * Keep exported variables exported: commands get the environment, not the shell's variables.
 */
static void vars_env_update(Shell* restrict shell, Str key, const Var* restrict var)
{
    const char* value = var->val.s.value;
    char name[256];
    size_t key_len = key.length - 1;
    if (key_len < sizeof(name)) {
        memcpy(name, key.value, key_len);
        name[key_len] = 0;
        if (var->attrs.exported || shell->opt.allexport || getenv(name)) { // set -a exports every assignment
            setenv(name, value, 1);
        }
    }
}

void vars_export(Shell* restrict shell, Str key, bool exported)
{
    key = str_own(vars_resolve(shell->vars, key)); // the name can be the value of a reference
    const char* env = vars_env_get(shell->vars, key);
    Var* var = vars_add_or_get(shell->vars, key);
    if (var) {
        if (!exported && var->type == V_EMPTY && env) { // it was only in the environment
            bool readonly = var->readonly;
            Str copy = str_own((Str){.value = (char*)env, .length = strlen(env) + 1});
            var_replace(var, (Var){.type = V_STR, .capacity = copy.length, .val.s = copy});
            var->readonly = readonly;
        }
        var->attrs.exported = exported;
        if (!exported) {
            unsetenv(key.value);
        }
        else if (var->type == V_STR) {
            setenv(key.value, var->val.s.value, 1);
        }
    }
    free(key.value);
}

bool vars_ref_set(Shell* restrict shell, Str key, Str target)
{
    Var* var = vars_add_or_get(shell->vars, key);
    if (!var) {
        return false;
    }
    if (var->readonly) {
        fprintf(stderr, "ncsh: %.*s: readonly variable\n", (int)(key.length - 1), key.value);
        return false;
    }
    Str copy = str_own(target);
    var_replace(var, (Var){.type = V_STR, .capacity = copy.length, .val.s = copy});
    var->attrs.nameref = true;
    return true;
}

bool vars_set_str(Shell* restrict shell, Str key, Str value)
{
    Var* var = vars_to_change(shell, &key);
    if (!var) {
        return false;
    }
    if (var->type == V_ARRAY) { // NAME=value on an array sets its element 0, like bash
        array_set(var->val.a, 0, value);
        return true;
    }
    if (var->type == V_ASSOC) { // and on an associative array the element "0"
        assoc_set(var->val.m, Str_Lit("0"), value);
        return true;
    }

    Str copy = str_own(value); // before the old value is freed: value can be part of it
    var_replace(var, (Var){.type = V_STR, .capacity = copy.length, .val.s = copy});
    if (!var->attrs.nameref) { // the first value of declare -n NAME is the name it refers to
        vars_env_update(shell, key, var);
    }
    if (key.length == sizeof("OPTIND") && !memcmp(key.value, "OPTIND", key.length - 1)) {
        shell->getopts_pos = 0; // getopts starts again, at that argument
    }
    return true;
}

/* str_concat
 * a and b joined, on the heap.
 */
[[nodiscard]]
static Str str_concat(Str a, Str b)
{
    size_t a_len = a.length ? a.length - 1 : 0;
    size_t b_len = b.length ? b.length - 1 : 0;
    char* s = heap_malloc(a_len + b_len + 1, char);
    if (a_len) {
        memcpy(s, a.value, a_len);
    }
    if (b_len) {
        memcpy(s + a_len, b.value, b_len);
    }
    return (Str){.value = s, .length = a_len + b_len + 1};
}

bool vars_append_str(Shell* restrict shell, Str key, Str value, bool from_env)
{
    Var* var = vars_to_change(shell, &key);
    if (!var) {
        return false;
    }
    if (var->type == V_ARRAY || var->type == V_ASSOC) {
        Str* old = var->type == V_ARRAY ? array_get(var->val.a, 0) : assoc_get(var->val.m, Str_Lit("0"));
        Str joined = str_concat(old ? *old : (Str){0}, value);
        (void)vars_set_str(shell, key, joined);
        free(joined.value);
        return true;
    }
    if (var->type == V_EMPTY) {
        const char* env = from_env ? vars_env_get(shell->vars, key) : NULL;
        Str joined = str_concat(env ? (Str){.value = (char*)env, .length = strlen(env) + 1} : (Str){0}, value);
        var_replace(var, (Var){.type = V_STR, .capacity = joined.length, .val.s = joined});
    }
    else {
        Str* s = &var->val.s;
        size_t len = value.length ? value.length - 1 : 0;
        if (s->length + len > var->capacity) {
            size_t capacity = var->capacity * 2 > s->length + len ? var->capacity * 2 : s->length + len;
            char* grown = heap_malloc(capacity, char);
            memcpy(grown, s->value, s->length);
            free(s->value);
            s->value = grown;
            var->capacity = capacity;
        }
        if (len) {
            memcpy(s->value + s->length - 1, value.value, len);
        }
        s->length += len;
        s->value[s->length - 1] = 0;
    }
    vars_env_update(shell, key, var);
    return true;
}

bool vars_unset(Shell* restrict shell, Str key)
{
    assert(shell);
    key = vars_resolve(shell->vars, key);
    Var* var = vars_slot(shell->vars, key);
    if (var && var->readonly) {
        fprintf(stderr, "ncsh: unset: %.*s: cannot unset: readonly variable\n", (int)(key.length - 1), key.value);
        return false;
    }
    unsetenv(key.value); // first: the key can be var's own
    if (var) {
        bool hidden = var->attrs.hidden;
        var_clear(var);
        var->attrs.hidden = hidden;
    }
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

void array_set(Array* restrict a, int64_t idx, Str value)
{
    Str v = str_own(value);

    bool found;
    size_t i = array_find(a, idx, &found);
    if (found) {
        free(a->vals[i].value);
        a->vals[i] = v;
        return;
    }
    if (a->count == a->cap) {
        size_t capacity = a->cap ? a->cap * 2 : 8;
        int64_t* idxs = heap_malloc(capacity, int64_t);
        Str* vals = heap_malloc(capacity, Str);
        if (a->count) {
            memcpy(idxs, a->idx, a->count * sizeof(int64_t));
            memcpy(vals, a->vals, a->count * sizeof(Str));
        }
        free(a->idx);
        free(a->vals);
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
    free(a->vals[i].value);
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
    Var* var = vars_to_change(shell, &key);
    if (!var) {
        return NULL;
    }
    if (var->type == V_ARRAY && !clear) {
        return var->val.a;
    }

    Array* a = heap_malloc(1, Array);
    if (!clear && var->type == V_STR) { // a scalar becomes element 0
        array_set(a, 0, var->val.s);
    }
    var_replace(var, (Var){.type = V_ARRAY, .val.a = a});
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

static void assoc_reindex(Assoc* restrict m)
{
    size_t nslots = 16;
    while (nslots < m->count * 2 + 2) {
        nslots *= 2;
    }
    if (nslots != m->nslots) {
        free(m->slots);
        m->slots = heap_malloc(nslots, uint32_t);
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

void assoc_set(Assoc* restrict m, Str key, Str value)
{
    Str v = str_own(value);
    size_t i = assoc_find(m, key);
    if (i < m->count) {
        free(m->vals[i].value);
        m->vals[i] = v;
        return;
    }
    if (m->count == m->cap) {
        size_t capacity = m->cap ? m->cap * 2 : 8;
        Str* keys = heap_malloc(capacity, Str);
        Str* vals = heap_malloc(capacity, Str);
        if (m->count) {
            memcpy(keys, m->keys, m->count * sizeof(Str));
            memcpy(vals, m->vals, m->count * sizeof(Str));
        }
        free(m->keys);
        free(m->vals);
        m->keys = keys;
        m->vals = vals;
        m->cap = capacity;
    }
    m->keys[m->count] = str_own(key);
    m->vals[m->count] = v;
    ++m->count;
    if (m->count * 2 + 2 > m->nslots) {
        assoc_reindex(m);
    }
    else {
        size_t s = assoc_hash(key) & (m->nslots - 1);
        while (m->slots[s]) {
            s = (s + 1) & (m->nslots - 1);
        }
        m->slots[s] = (uint32_t)m->count;
    }
}

void assoc_unset(Assoc* restrict m, Str key)
{
    size_t i = assoc_find(m, key);
    if (i >= m->count) {
        return;
    }
    free(m->keys[i].value);
    free(m->vals[i].value);
    memmove(m->keys + i, m->keys + i + 1, (m->count - i - 1) * sizeof(Str));
    memmove(m->vals + i, m->vals + i + 1, (m->count - i - 1) * sizeof(Str));
    --m->count;
    assoc_reindex(m); // positions after i moved
}

Assoc* vars_assoc_get(Vars* restrict vars, Str key)
{
    Var* var = vars_get(vars, key);
    return var && var->type == V_ASSOC ? var->val.m : NULL;
}

Assoc* vars_assoc(Shell* restrict shell, Str key, bool clear)
{
    Var* var = vars_to_change(shell, &key);
    if (!var) {
        return NULL;
    }
    if (var->type == V_ASSOC && !clear) {
        return var->val.m;
    }
    if (var->type == V_ARRAY) {
        fprintf(stderr, "ncsh: %.*s: cannot convert indexed to associative array\n", (int)(key.length - 1), key.value);
        return NULL;
    }
    Assoc* m = heap_malloc(1, Assoc);
    if (!clear && var->type == V_STR) { // a scalar becomes the element "0"
        assoc_set(m, Str_Lit("0"), var->val.s);
    }
    var_replace(var, (Var){.type = V_ASSOC, .val.m = m});
    return m;
}
