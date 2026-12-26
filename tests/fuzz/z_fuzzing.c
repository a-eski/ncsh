// Copyright (c) z by Alex Eski 2024

/* Fuzzes z_resolve (what z and ncsh-bash z use to pick a directory) with an in-memory database.
 * Uses z_resolve rather than z so the fuzzer doesn't change directory or write database files. */

#include <linux/limits.h>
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
    SCRATCH_ARENA_TEST_SETUP;

    char cwd[PATH_MAX];
    if (!getcwd(cwd, PATH_MAX)) {
        ARENA_TEST_TEARDOWN;
        SCRATCH_ARENA_TEST_TEARDOWN;
        return 0;
    }

    z_Database db = {0};
    Str entries[] = {Str_Lit("/tmp"), Str_Lit("/usr/local/bin"), Str_Lit("/nonexistent/fuzz/dir")};
    for (size_t i = 0; i < sizeof(entries) / sizeof(entries[0]); ++i) {
        z_add(&entries[i], &db, &arena);
    }

    // targets are null terminated with the null included in the length, like the shell passes them
    Str target = {.value = arena_malloc(&arena, Size + 1, char), .length = Size + 1};
    memcpy(target.value, Data, Size);
    target.value[Size] = '\0';
    target.length = strlen(target.value) + 1;

    Str output = {0};
    if (target.length > 1) {
        z_resolve(&target, cwd, &db, &arena, scratch_arena, &output);
    }

    ARENA_TEST_TEARDOWN;
    SCRATCH_ARENA_TEST_TEARDOWN;
    return 0;
}
