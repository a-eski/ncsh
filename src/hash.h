/* Copyright ncsh (C) by Alex Eski 2027 */
/* hash.h: the shell's hash function and hash table. Variables, associative arrays, the environment and the paths of
 * programs are all kept in one of these.
 */

#pragma once

#include <stddef.h>
#include <stdint.h>

#include "eskilib/str.h"

typedef struct {
    uint32_t hash;
    uint32_t position; // of the key, + 1. 0 when the slot is empty
} Hash_Slot;

/* Hash
 * A table with string keys and values of one type. keys and values are in the order the keys were added, go through
 * them with an index up to count. Make one with Hash_Of.
 *
 * The keys are copies that belong to the table. What a value points to belongs to the caller: free it before
 * hash_remove or hash_free.
 */
typedef struct {
    Str* keys;
    void* values; // an array of the type given to Hash_Of
    size_t value_size;
    size_t count;
    size_t capacity;
    Hash_Slot* slots; // open addressing, a power of 2 and twice the capacity: there are always empty ones
    size_t slots_count;
} Hash;

/* Hash_Of
 * An empty table for values of type. It allocates when the first key is added.
 */
#define Hash_Of(type) ((Hash)Hash_Init(type))

/* Hash_Init
 * Hash_Of for a static table: a compound literal isn't a constant.
 */
#define Hash_Init(type) {.value_size = sizeof(type)}

/* hash_str
 * Returns: the hash of key, FNV-1a. The null terminator isn't part of it.
 */
[[nodiscard]]
uint32_t hash_str(Str key);

/* hash_get
 * Returns: the value of key, NULL when it isn't in the table. Borrowed: valid until a key is added or removed.
 */
[[nodiscard]]
void* hash_get(const Hash* restrict table, Str key);

/* hash_add_or_get
 * Returns: the value of key. A key that isn't in the table is added, its value is all zeros. Borrowed like hash_get's.
 */
[[nodiscard]]
void* hash_add_or_get(Hash* restrict table, Str key);

/* hash_remove
 * The keys after it move up, the order stays. Returns: false when key isn't in the table.
 */
bool hash_remove(Hash* restrict table, Str key);

/* hash_filter
 * Remove all the keys keep returns false for. keep gets a pointer to each value once, and frees what it drops.
 */
void hash_filter(Hash* restrict table, bool (*keep)(void* value));

/* hash_free
 * Remove all keys and free the table's memory. It can be used again.
 */
void hash_free(Hash* restrict table);
