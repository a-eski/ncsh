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
#include "ttyio/ttyio.h"
#include "eskilib/str.h"

constexpr size_t vars_sweep_min = 64;

void vars_new(Shell* restrict shell)
{
    assert(shell);

    shell->vars = heap_malloc(1, Vars);
    shell->vars->table = Hash_Of(Var*);
    shell->vars->sweep_at = vars_sweep_min;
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
    Str* vals = m->table.values;
    for (size_t i = 0; i < m->table.count; ++i) {
        free(vals[i].value);
    }
    hash_free(&m->table);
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

void vars_free(Shell* restrict shell)
{
    assert(shell);
    free(shell->params_owned);
    shell->params_owned = NULL;
    Vars* vars = shell->vars;
    if (!vars) {
        return;
    }
    for (size_t i = 0; i < vars->table.count; ++i) {
        Var* var = vars_at(vars, i);
        var_clear(var);
        free(var);
    }
    hash_free(&vars->table);
    free(vars);
    shell->vars = NULL;
}

/* vars_keep
 * For hash_filter: drops the variables that were unset.
 */
[[nodiscard]]
static bool vars_keep(void* value)
{
    Var* var = *(Var**)value;
    if (var_is_unused(var)) {
        free(var);
        return false;
    }
    return true;
}

Var* vars_at(const Vars* restrict vars, size_t i)
{
    assert(vars); assert(i < vars->table.count);
    return ((Var**)vars->table.values)[i];
}

Var* vars_slot(Vars* restrict vars, Str key)
{
    assert(vars);
    if (!key.value || key.length < 2) {
        return NULL;
    }
    assert(!key.value[key.length - 1]); // the environment functions need it
    Var** var = hash_get(&vars->table, key);
    return var ? *var : NULL;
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
    return getenv(key.value);
}

Var* vars_get(Vars* restrict vars, Str key)
{
    Var* var = vars_slot(vars, key);
    if (var && var->attrs.nameref) {
        var = vars_slot(vars, vars_resolve(vars, key));
    }
    return var && var->type != V_EMPTY ? var : NULL;
}

Str vars_str(Vars* restrict vars, Str key)
{
    Var* var = vars_get(vars, key);
    if (var) {
        return var->type == V_STR ? var->val.s : Str_Empty;
    }
    const char* env = vars_env_get(vars, key);
    return env ? Str_Get((char*)env) : Str_Empty;
}

Var* vars_add_or_get(Vars* restrict vars, Str key)
{
    assert(vars);
    if (!key.value || key.length < 2) {
        return NULL;
    }
    assert(!key.value[key.length - 1]);

    Var* known = vars_slot(vars, key);
    if (known) {
        return known;
    }
    if (vars->table.count >= vars->sweep_at) {
        hash_filter(&vars->table, vars_keep);
        // not before as many were added as it goes through
        vars->sweep_at = vars->table.count * 2 > vars_sweep_min ? vars->table.count * 2 : vars_sweep_min;
    }
    Var** var = hash_add_or_get(&vars->table, key);
    *var = heap_malloc(1, Var);
    return *var;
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
        tty_fprintln(stderr, "ncsh: %.*s: readonly variable", (int)(key.length - 1), key.value);
        return NULL;
    }
    return var;
}

/* vars_env_update
 * Keep exported variables exported: commands get the environment, not the shell's variables.
 */
static void vars_env_update(Shell* restrict shell, Str key, const Var* restrict var)
{
    if (var->attrs.exported || shell->opt.allexport || getenv(key.value)) { // set -a exports every assignment
        setenv(key.value, var->val.s.value, 1);
    }
}

void vars_export(Shell* restrict shell, Str key, bool exported)
{
    key = estrown(vars_resolve(shell->vars, key)); // the name can be the value of a reference
    const char* env = vars_env_get(shell->vars, key);
    Var* var = vars_add_or_get(shell->vars, key);
    if (var) {
        if (!exported && var->type == V_EMPTY && env) { // it was only in the environment
            bool readonly = var->readonly;
            Str copy = estrown(Str_Get((char*)env));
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
        tty_fprintln(stderr, "ncsh: %.*s: readonly variable", (int)(key.length - 1), key.value);
        return false;
    }
    Str copy = estrown(target);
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

    Str copy = estrown(value); // before the old value is freed: value can be part of it
    var_replace(var, (Var){.type = V_STR, .capacity = copy.length, .val.s = copy});
    if (!var->attrs.nameref) { // the first value of declare -n NAME is the name it refers to
        vars_env_update(shell, key, var);
    }
    if (estrcmp(key, Str_Lit("OPTIND"))) {
        shell->getopts_pos = 0; // getopts starts again, at that argument
    }
    return true;
}

bool vars_set_num(Shell* restrict shell, Str key, long long value)
{
    char text[32];
    Arena memory = {.start = text, .end = text + sizeof(text)}; // there's a copy in the variable
    return vars_set_str(shell, key, estrnum(value, &memory));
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
        Str joined = str_concat(old ? *old : Str_Empty, value);
        (void)vars_set_str(shell, key, joined);
        free(joined.value);
        return true;
    }
    if (var->type == V_EMPTY) {
        const char* env = from_env ? vars_env_get(shell->vars, key) : NULL;
        Str joined = str_concat(env ? Str_Get((char*)env) : Str_Empty, value);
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
        tty_fprintln(stderr, "ncsh: unset: %.*s: cannot unset: readonly variable", (int)(key.length - 1), key.value);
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
    Str v = estrown(value);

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

Str* assoc_get(Assoc* restrict m, Str key)
{
    return m ? hash_get(&m->table, key) : NULL;
}

void assoc_set(Assoc* restrict m, Str key, Str value)
{
    Str copy = estrown(value); // before freeing: it can be the old one
    Str* val = hash_add_or_get(&m->table, key);
    free(val->value);
    *val = copy;
}

void assoc_unset(Assoc* restrict m, Str key)
{
    Str* val = hash_get(&m->table, key);
    if (val) {
        free(val->value);
        (void)hash_remove(&m->table, key);
    }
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
        tty_fprintln(stderr, "ncsh: %.*s: cannot convert indexed to associative array", (int)(key.length - 1),
                     key.value);
        return NULL;
    }
    Assoc* m = heap_malloc(1, Assoc);
    m->table = Hash_Of(Str);
    if (!clear && var->type == V_STR) { // a scalar becomes the element "0"
        assoc_set(m, Str_Lit("0"), var->val.s);
    }
    var_replace(var, (Var){.type = V_ASSOC, .val.m = m});
    return m;
}
