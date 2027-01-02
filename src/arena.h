/* Copyright ncsh (C) by Alex Eski 2025 */
/* arena.h: a simple bump allocator for managing memory */
/* Credit to skeeto and his blogs for inspiration */

#pragma once

#include <stddef.h>
#include <stdint.h>
#include <sys/cdefs.h> // for __attribute_malloc__

#if defined(__GNUC__) || defined(__clang__) || defined(__attribute__malloc__)
#   define ATTR_MALLOC __attribute_malloc__
#elif defined(__malloc_like)
#   define ATTR_MALLOC __malloc_like
#else
#   define ATTR_MALLOC
#endif

#if defined(__GNUC__) || defined(__clang__) || defined(__attribute__alloc_align__)
#   define ATTR_ALLOC_ALIGN(pos) __attribute_alloc_align__((pos))
#elif defined(__alloc_align)
#   define ATTR_ALLOC_ALIGN(pos) __alloc_align((pos))
#else
#   define ATTR_ALLOC_ALIGN(pos)
#endif

typedef struct {
    char* start;
    char* end;
} Arena;

/* arena_abort_fn_set
 * Set the function to be called if the arena is full and the requested memory can't be allocated in the arena.
 * abort_func should call exit, abort, or longjmp.
 */
void arena_abort_fn_set(void (*abort_func)());

/* arena_reserve
 * Point arena at size bytes of zeroed address space. They take memory only once they're used, so size can be far
 * larger than what's needed. When there isn't that much (ulimit -v), half is tried, down to ARENA_RESERVE_MIN.
 * Returns: the size reserved, for arena_release. 0 when it failed.
 */
#define ARENA_RESERVE_MIN ((size_t)1 << 24)

[[nodiscard]]
size_t arena_reserve(Arena* restrict arena, size_t size);

/* arena_release
 * Free what arena_reserve reserved. start is where the arena started, not where it is now.
 */
void arena_release(void* start, size_t size);

/* arena_trim
 * Give the memory of an arena after the next keep bytes back to the system. What was there reads as zeros.
 */
void arena_trim(const Arena* restrict arena, size_t keep);

/* heap_malloc
 * Zeroed memory that's freed with free: for what's replaced while the shell runs (see vars.h), an arena can't give that
 * back. Like an arena, it ends the shell when there's no memory left.
 */
#define heap_malloc(count, type) (type*)heap_malloc__(count, sizeof(type))

[[nodiscard]]
void* heap_malloc__(size_t count, size_t size);

/* arena_malloc
 * Call to allocate in the arena.
 * Convience wrapper for arena_malloc__
 */
#define arena_malloc(arena, count, type) (type*)arena_malloc__(arena, count, sizeof(type), _Alignof(type))

void* arena_malloc__(Arena* restrict arena, uintptr_t count, uintptr_t size,
                            uintptr_t alignment)
    ATTR_MALLOC
    ATTR_ALLOC_ALIGN(4);

/* arena_grow
 * Before items[count] is set: when capacity isn't more than count, items becomes a copy with twice the capacity.
 * An array starts as NULL with capacity 0. What's after its items is zeros.
 */
#define arena_grow(arena, items, count, capacity)                                                                      \
    ((count) < (capacity) ? (void)0                                                                                    \
                          : (void)((items) = (typeof(items))arena_grow__(arena, items, &(capacity), sizeof(*(items)),  \
                                                                         _Alignof(typeof(*(items))))))

[[nodiscard]]
void* arena_grow__(Arena* restrict arena, const void* restrict items, size_t* restrict capacity, size_t size,
                   size_t alignment);

/* arena_realloc
 * Call to reallocate in the arena.
 * Convience wrapper for arena_realloc__
 */
#define arena_realloc(arena, count, type, ptr, old_count)                                                              \
    (type*)arena_realloc__(arena, count, sizeof(type), _Alignof(type), ptr, old_count);

void* arena_realloc__(Arena* restrict arena, uintptr_t count, uintptr_t size, uintptr_t alignment, void* old_ptr,
                             uintptr_t old_count)
    ATTR_MALLOC
    ATTR_ALLOC_ALIGN(4);
