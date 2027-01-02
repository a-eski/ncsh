/* Copyright ncsh (C) by Alex Eski 2025 */
/* arena.h: a simple bump allocator for managing memory */
/* Credit to skeeto and his blogs for inspiration */

#ifndef _DEFAULT_SOURCE
#   define _DEFAULT_SOURCE // MAP_ANONYMOUS, MAP_NORESERVE, madvise
#endif

#include <assert.h>
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/cdefs.h>
#include <sys/mman.h>
#include <unistd.h>

#include "arena.h"

void arena_abort__()
{
    fprintf(stderr, "\nncsh: ran out of memory, aborting.\n");
    abort();
}

static void (*arena_abort_fn__)() = arena_abort__;

void arena_abort_fn_set(void (*abort_func)())
{
    arena_abort_fn__= abort_func;
}

size_t arena_reserve(Arena* restrict arena, size_t size)
{
    assert(arena);
    for (; size >= ARENA_RESERVE_MIN; size /= 2) {
        void* memory = mmap(NULL, size, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_NORESERVE, -1, 0);
        if (memory != MAP_FAILED) {
            *arena = (Arena){.start = memory, .end = (char*)memory + size};
            return size;
        }
    }
    return 0;
}

void arena_release(void* start, size_t size)
{
    munmap(start, size);
}

void arena_trim(const Arena* restrict arena, size_t keep)
{
    assert(arena);
    uintptr_t page = (uintptr_t)sysconf(_SC_PAGESIZE);
    uintptr_t available = (uintptr_t)arena->end - (uintptr_t)arena->start;
    if (available <= keep + page) {
        return;
    }
    keep += -(uintptr_t)(arena->start + keep) & (page - 1); // from the next page on
    madvise(arena->start + keep, available - keep, MADV_DONTNEED);
}

void* heap_malloc__(size_t count, size_t size)
{
    assert(count); assert(size);
    void* memory = calloc(count, size);
    if (!memory) {
        arena_abort_fn__();
    }
    return memory;
}

[[nodiscard]]
ATTR_MALLOC
ATTR_ALLOC_ALIGN(4)
void* arena_malloc__(Arena* restrict arena, uintptr_t count, uintptr_t size,
                            uintptr_t alignment)
{
    assert(arena); assert(count); assert(size); assert(alignment);

    uintptr_t padding = -(uintptr_t)arena->start & (alignment - 1);
    uintptr_t available = (uintptr_t)arena->end - (uintptr_t)arena->start - padding;
    assert(count <= available / size);
    if (available == 0 || count > available / size) {
        arena_abort_fn__();
    }
    void* val = arena->start + padding;
    arena->start += padding + count * size;
    return memset(val, 0, count * size);
}

[[nodiscard]]
ATTR_MALLOC
ATTR_ALLOC_ALIGN(4)
void* arena_realloc__(Arena* restrict arena, uintptr_t count, uintptr_t size,
                                                  uintptr_t alignment, void* old_ptr, uintptr_t old_count)
{
    assert(arena); assert(count); assert(size); assert(alignment); assert(old_ptr); assert(old_count);

    uintptr_t padding = -(uintptr_t)arena->start & (alignment - 1);
    uintptr_t available = (uintptr_t)arena->end - (uintptr_t)arena->start - padding;
    assert(count <= available / size);
    if (available == 0 || count > available / size) {
        arena_abort_fn__();
    }
    void* val = arena->start + padding;
    arena->start += padding + count * size;
    memset(val, 0, count * size);
    return memcpy(val, old_ptr, old_count * size);
}

void* arena_grow__(Arena* restrict arena, const void* restrict items, size_t* restrict capacity, size_t size,
                   size_t alignment)
{
    assert(arena); assert(capacity); assert(items || !*capacity);

    size_t old = *capacity;
    *capacity = old ? old * 2 : 8;
    void* grown = arena_malloc__(arena, *capacity, size, alignment);
    return old ? memcpy(grown, items, old * size) : grown;
}
