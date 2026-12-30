/* Copyright ncsh (C) by Alex Eski 2025 */
/* env.c: deal with environment variables and other things related to the environment. */

#define _POSIX_C_SOURCE 200809L

#include <stdint.h>
#include <assert.h>

#include "debug.h"
#include "arena.h"
#include "env.h"
#include "eskilib/str.h"

#define ENV_FNV_OFFSET 14695981039346656037ULL
#define ENV_FNV_PRIME 1099511628211ULL

/* env_hash
 * FNV-1a
 */
[[nodiscard]]
static uint64_t env_hash(Str key)
{
    uint64_t hash = ENV_FNV_OFFSET;
    for (size_t i = 0; i + 1 < key.length; ++i) { // length includes the null terminator
        hash ^= (uint8_t)key.value[i];
        hash *= ENV_FNV_PRIME;
    }
    return hash;
}

/* env_find
 * Returns: the index of key's slot, or of the empty slot where it would go. env always has empty slots, see env_new.
 */
[[nodiscard]]
static size_t env_find(Env* env, Str key)
{
    size_t mask = env->capacity - 1;
    size_t i = (size_t)env_hash(key) & mask;
    while (env->keys[i].value && !estrcmp(env->keys[i], key)) {
        i = (i + 1) & mask;
    }
    return i;
}

Str* env_get(Env* env, Str key)
{
    assert(env);

    size_t i = env_find(env, key);
    return env->keys[i].value ? env->vals + i : NULL;
}

Str* env_add_or_get(Env* env, Str key)
{
    assert(env);

    size_t i = env_find(env, key);
    if (!env->keys[i].value) {
        env->keys[i] = key;
    }
    return env->vals + i;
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

    size_t count = 0;
    while (envp[count]) {
        ++count;
    }
    // at most half full, with room for the names env_add_or_get adds at startup
    size_t capacity = 64;
    while (capacity < count * 2) {
        capacity *= 2;
    }

    shell->env = arena_malloc(arena, 1, Env);
    shell->env->keys = arena_malloc(arena, capacity, Str);
    shell->env->vals = arena_malloc(arena, capacity, Str);
    shell->env->capacity = capacity;
    env_flat_to_hmap(shell->env, envp, arena);
}

Str* env_home_get(Env* env)
{
    assert(env);

    Str home_key = Str_Lit(NCSH_HOME_VAL);
    return env_add_or_get(env, home_key);
}
