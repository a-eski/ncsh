/* Copyright ncsh (C) by Alex Eski 2025 */
/* env.c: deal with environment variables and other things related to the environment. */

#define _POSIX_C_SOURCE 200809L

#include <assert.h>
#include <stdlib.h>

#include "debug.h"
#include "arena.h"
#include "env.h"
#include "eskilib/str.h"

Str* env_get(Env* env, Str key)
{
    assert(env);

    Str** val = hash_get(&env->table, key);
    return val ? *val : NULL;
}

Str* env_add_or_get(Env* env, Str key)
{
    assert(env);

    Str** val = hash_add_or_get(&env->table, key);
    if (!*val) {
        *val = heap_malloc(1, Str);
    }
    return *val;
}

static void env_flat_to_hmap(Env* env, char** envp, Arena* restrict arena)
{
    assert(env);
    assert(envp);
    assert(arena);

    while (*envp && **envp) {
        Str* strs = estrsplit(Str_Get(*envp), '=', arena);
        if (!strs || !strs[0].length || !strs[1].length) {
            ++envp;
            continue;
        }
        *env_add_or_get(env, strs[0]) = strs[1];
        ++envp;
    }
}

void env_new(Shell* restrict shell, char** envp, Arena* restrict arena)
{
    assert(envp);
    assert(arena);

    shell->env = arena_malloc(arena, 1, Env);
    shell->env->table = Hash_Of(Str*);
    env_flat_to_hmap(shell->env, envp, arena);
}

void env_free(Shell* restrict shell)
{
    assert(shell);

    if (!shell->env) {
        return;
    }
    Str** vals = shell->env->table.values;
    for (size_t i = 0; i < shell->env->table.count; ++i) {
        free(vals[i]);
    }
    hash_free(&shell->env->table);
    shell->env = NULL;
}

Str* env_home_get(Env* env)
{
    assert(env);

    Str home_key = Str_Lit(NCSH_HOME_VAL);
    return env_add_or_get(env, home_key);
}
