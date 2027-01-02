#include <stdlib.h>
#include <string.h>

#include "etest.h"
#include "lib/arena_test_helper.h"
#include "../src/arena.h"

void arena_malloc_test()
{
    ARENA_TEST_SETUP;

    const char* test_value = "this is a string";
    size_t test_value_len = strlen(test_value);
    char* value = arena_malloc(&arena, test_value_len, char);
    memcpy(value, test_value, test_value_len);
    eassert(!memcmp(value, test_value, test_value_len));

    ARENA_TEST_TEARDOWN;
}

void arena_malloc_multiple_test()
{
    ARENA_TEST_SETUP;

    const char* test_value = "this is a string";
    size_t test_value_len = strlen(test_value);
    char* value = arena_malloc(&arena, test_value_len, char);
    memcpy(value, test_value, test_value_len);
    eassert(!memcmp(value, test_value, test_value_len));

    const char* test_value_two = "this is another string";
    size_t test_value_two_len = strlen(test_value_two);
    char* value_two = arena_malloc(&arena, test_value_two_len, char);
    memcpy(value_two, test_value_two, test_value_two_len);
    eassert(!memcmp(value_two, test_value_two, test_value_two_len));

    ARENA_TEST_TEARDOWN;
}

void arena_realloc_test()
{
    ARENA_TEST_SETUP;

    const char* test_value = "this is a string";
    size_t test_value_len = strlen(test_value);
    char* value = arena_malloc(&arena, test_value_len, char);
    memcpy(value, test_value, test_value_len);
    eassert(!memcmp(value, test_value, test_value_len));

    const char* test_value_two = "this is a string with more characters";
    size_t test_value_two_len = strlen(test_value_two);
    char* realloced_value = arena_realloc(&arena, test_value_two_len, char, value, test_value_len);
    eassert(realloced_value);
    eassert(!memcmp(realloced_value, test_value, test_value_len));
    eassert(!realloced_value[test_value_len]);

    ARENA_TEST_TEARDOWN;
}

void arena_grow_test()
{
    ARENA_TEST_SETUP;

    int* items = NULL;
    size_t count = 0, capacity = 0;
    for (int i = 0; i < 1000; ++i) {
        arena_grow(&arena, items, count, capacity);
        eassert(count < capacity && !items[count]); // zeros after the items
        items[count++] = i + 1;
    }
    eassert(capacity == 1024);
    for (int i = 0; i < 1000; ++i) {
        eassert(items[i] == i + 1);
    }
    int* before = items;
    arena_grow(&arena, items, count, capacity); // there's room: nothing changes
    eassert(items == before && capacity == 1024);

    ARENA_TEST_TEARDOWN;
}

struct Test {
    size_t test;
};

void arena_realloc_non_char_test()
{
    ARENA_TEST_SETUP;

    const size_t initial_size = 5;
    struct Test* test_values = arena_malloc(&arena, initial_size, struct Test);
    test_values[0] = (struct Test){.test = 100};
    test_values[1] = (struct Test){.test = 200};
    test_values[2] = (struct Test){.test = 300};

    const size_t new_size = 10;
    struct Test* realloced_value = arena_realloc(&arena, new_size, struct Test, test_values, initial_size);
    eassert(realloced_value);
    eassert(realloced_value[0].test == 100);
    eassert(realloced_value[1].test == 200);
    eassert(realloced_value[2].test == 300);
    for (size_t i = 3; i < 10; ++i) {
        eassert(!realloced_value[i].test);
    }
    eassert(!memcmp(realloced_value, test_values, initial_size));

    ARENA_TEST_TEARDOWN;
}

void arena_reserve_test()
{
    Arena arena = {0};
    size_t size = arena_reserve(&arena, (size_t)1 << 32); // 4 GB of addresses: memory only for what's used
    eassert(size == (size_t)1 << 32);
    eassert((size_t)(arena.end - arena.start) == size);
    char* first = arena_malloc(&arena, 100, char);
    first[99] = 'x';
    arena.end[-1] = 'y'; // the last byte is part of it
    arena_release(first, size);
}

void arena_reserve_too_large_test()
{
    Arena arena = {0};
    size_t size = arena_reserve(&arena, (size_t)1 << 60); // more than there are addresses: smaller, not a failure
    eassert(size && size < (size_t)1 << 60);
    eassert(size >= ARENA_RESERVE_MIN);
    eassert((size_t)(arena.end - arena.start) == size);
    arena_release(arena.start, size);
}

void arena_trim_test()
{
    constexpr size_t keep = 1 << 20;
    Arena arena = {0};
    size_t size = arena_reserve(&arena, (size_t)1 << 28);
    eassert(size);
    memset(arena.start, 'x', keep * 2);
    arena_trim(&arena, keep);
    eassert(arena.start[0] == 'x' && arena.start[keep - 1] == 'x'); // the first part stays
    eassert(!arena.start[keep] && !arena.start[keep * 2 - 1]); // the rest went back to the system, it reads as zeros
    arena_release(arena.start, size);
}

void arena_tests()
{
    etest_start();

    etest_run(arena_malloc_test);
    etest_run(arena_malloc_multiple_test);
    etest_run(arena_realloc_test);
    etest_run(arena_grow_test);
    etest_run(arena_realloc_non_char_test);
    etest_run(arena_reserve_test);
    etest_run(arena_reserve_too_large_test);
    etest_run(arena_trim_test);

    etest_finish();
}

#ifndef TEST_ALL
int main()
{
    arena_tests();

    return EXIT_SUCCESS;
}
#endif /* ifndef TEST_ALL */
