/* Copyright ncsh (C) by Alex Eski 2027 */
/* hash.c: the shell's hash function and hash table */

#include <assert.h>
#include <stdlib.h>
#include <string.h>

#include "arena.h"
#include "hash.h"

constexpr size_t hash_initial_capacity = 8;

#define HASH_FNV_OFFSET 14695981039346656037ULL
#define HASH_FNV_PRIME 1099511628211ULL

[[nodiscard]]
static size_t hash_key_len(Str key)
{
    return key.length ? key.length - 1 : 0; // length includes the null terminator
}

uint32_t hash_str(Str key)
{
    uint64_t hash = HASH_FNV_OFFSET;
    size_t len = hash_key_len(key);
    for (size_t i = 0; i < len; ++i) {
        hash ^= (uint8_t)key.value[i];
        hash *= HASH_FNV_PRIME;
    }
    return (uint32_t)(hash ^ hash >> 32);
}

[[nodiscard]]
static char* hash_value(const Hash* restrict table, size_t i)
{
    return (char*)table->values + i * table->value_size;
}

[[nodiscard]]
static bool hash_key_eq(Str a, Str b)
{
    size_t len = hash_key_len(a);
    return len == hash_key_len(b) && (!len || !memcmp(a.value, b.value, len));
}

/* hash_slot_find
 * Returns: the index of key's slot, or of the empty slot where it would go. The table must have slots.
 */
[[nodiscard]]
static size_t hash_slot_find(const Hash* restrict table, Str key, uint32_t hash)
{
    size_t mask = table->slots_count - 1;
    size_t i = hash & mask;
    while (table->slots[i].position &&
           (table->slots[i].hash != hash || !hash_key_eq(table->keys[table->slots[i].position - 1], key))) {
        i = (i + 1) & mask;
    }
    return i;
}

static void hash_slot_add(Hash* restrict table, Hash_Slot slot)
{
    size_t mask = table->slots_count - 1;
    size_t i = slot.hash & mask;
    while (table->slots[i].position) {
        i = (i + 1) & mask;
    }
    table->slots[i] = slot;
}

/* hash_slot_remove
 * Empty slot i. The ones after it that are only there because it was taken move back, or they wouldn't be found.
 */
static void hash_slot_remove(Hash* restrict table, size_t i)
{
    size_t mask = table->slots_count - 1;
    for (size_t k = (i + 1) & mask; table->slots[k].position; k = (k + 1) & mask) {
        size_t wanted = table->slots[k].hash & mask;
        if (((k - wanted) & mask) >= ((k - i) & mask)) {
            table->slots[i] = table->slots[k];
            i = k;
        }
    }
    table->slots[i] = (Hash_Slot){0};
}

static void hash_grow(Hash* restrict table)
{
    Hash old = *table;
    table->capacity = old.capacity ? old.capacity * 2 : hash_initial_capacity;
    table->slots_count = table->capacity * 2;
    assert(table->capacity < UINT32_MAX); // a position has to fit in a slot
    table->keys = heap_malloc(table->capacity, Str);
    table->values = heap_malloc__(table->capacity, table->value_size);
    table->slots = heap_malloc(table->slots_count, Hash_Slot);
    if (old.count) {
        memcpy(table->keys, old.keys, old.count * sizeof(Str));
        memcpy(table->values, old.values, old.count * old.value_size);
    }
    for (size_t i = 0; i < old.slots_count; ++i) {
        if (old.slots[i].position) {
            hash_slot_add(table, old.slots[i]);
        }
    }
    free(old.keys);
    free(old.values);
    free(old.slots);
}

void* hash_get(const Hash* restrict table, Str key)
{
    assert(table);
    if (!table->count) {
        return NULL;
    }
    uint32_t position = table->slots[hash_slot_find(table, key, hash_str(key))].position;
    return position ? hash_value(table, position - 1) : NULL;
}

void* hash_add_or_get(Hash* restrict table, Str key)
{
    assert(table); assert(table->value_size); // made with Hash_Of
    uint32_t hash = hash_str(key);
    if (table->count) {
        uint32_t position = table->slots[hash_slot_find(table, key, hash)].position;
        if (position) {
            return hash_value(table, position - 1);
        }
    }
    if (table->count == table->capacity) {
        hash_grow(table);
    }
    size_t i = table->count++;
    table->keys[i] = estrown(key);
    memset(hash_value(table, i), 0, table->value_size);
    hash_slot_add(table, (Hash_Slot){.hash = hash, .position = (uint32_t)i + 1});
    return hash_value(table, i);
}

bool hash_remove(Hash* restrict table, Str key)
{
    assert(table);
    if (!table->count) {
        return false;
    }
    size_t slot = hash_slot_find(table, key, hash_str(key));
    uint32_t position = table->slots[slot].position;
    if (!position) {
        return false;
    }
    hash_slot_remove(table, slot);

    size_t i = position - 1;
    size_t after = --table->count - i;
    free(table->keys[i].value); // key can be this one: it isn't used after this
    if (after) {
        memmove(table->keys + i, table->keys + i + 1, after * sizeof(Str));
        memmove(hash_value(table, i), hash_value(table, i + 1), after * table->value_size);
        for (size_t k = 0; k < table->slots_count; ++k) {
            table->slots[k].position -= table->slots[k].position > position;
        }
    }
    return true;
}

void hash_filter(Hash* restrict table, bool (*keep)(void* value))
{
    assert(table); assert(keep);
    if (!table->count) {
        return;
    }
    size_t kept = 0;
    memset(table->slots, 0, table->slots_count * sizeof(Hash_Slot));
    for (size_t i = 0; i < table->count; ++i) {
        if (!keep(hash_value(table, i))) {
            free(table->keys[i].value);
            continue;
        }
        if (kept != i) {
            table->keys[kept] = table->keys[i];
            memcpy(hash_value(table, kept), hash_value(table, i), table->value_size);
        }
        ++kept;
        hash_slot_add(table, (Hash_Slot){.hash = hash_str(table->keys[kept - 1]), .position = (uint32_t)kept});
    }
    table->count = kept;
}

void hash_free(Hash* restrict table)
{
    assert(table);
    for (size_t i = 0; i < table->count; ++i) {
        free(table->keys[i].value);
    }
    free(table->keys);
    free(table->values);
    free(table->slots);
    *table = (Hash){.value_size = table->value_size};
}
