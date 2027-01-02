// Copyright (c) z by Alex Eski 2024

/* Fuzzes z add and z rm with an in-memory database. */

#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "../../src/z/z.h"
#include "../../src/ttyio/ttyio.h"
#include "../lib/arena_test_helper.h"

int LLVMFuzzerInitialize(int* argc, char*** argv)
{
    (void)argc;
    (void)argv;
    tty_init_caps();
    // z prints a message for every database change, keep the fuzzer's output readable (libFuzzer uses stderr)
    if (!freopen("/dev/null", "w", stdout)) {
        return 1;
    }
    int devnull = open("/dev/null", O_WRONLY);
    if (devnull >= 0) {
        dup2(devnull, STDOUT_FILENO); // ttyio writes to the file descriptor directly
        close(devnull);
    }
    return 0;
}

int LLVMFuzzerTestOneInput(const uint8_t* Data, size_t Size)
{
    ARENA_TEST_SETUP;

    z_Database db = {0};
    Str path = {.value = arena_malloc(&arena, Size + 1, char), .length = Size + 1};
    memcpy(path.value, Data, Size);
    path.value[Size] = '\0';
    path.length = strlen(path.value) + 1;

    z_add(&path, &db, &arena);
    z_add(&path, &db, &arena); // existing entry
    z_remove(&path, &db, &arena);
    z_remove(&path, &db, &arena); // missing entry

    ARENA_TEST_TEARDOWN;
    return 0;
}
