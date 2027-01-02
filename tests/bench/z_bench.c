/* Copyright ncsh (C) by Alex Eski 2027 */
/* z_bench.c: how long z takes with a full database. Prints the time of one call for each part of z. */

#define _POSIX_C_SOURCE 200809L // clock_gettime

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "../../src/ttyio/ttyio.h"
#include "../../src/z/z.h"
#include "../lib/arena_test_helper.h"

#define Z_BENCH_ENTRIES 198

z_Directory* z_match_find(Str* restrict target, char* restrict cwd, size_t cwd_length, z_Database* restrict db,
                          Arena* restrict scratch);

static Str config_location = Str_Init("./"); // the database is in the current directory

[[nodiscard]]
static double now_ns()
{
    struct timespec now;
    clock_gettime(CLOCK_MONOTONIC, &now);
    return (double)now.tv_sec * 1e9 + (double)now.tv_nsec;
}

/* paths like the ones people have: a few roots, project names, and some deep directories */
static void z_bench_fill(z_Database* restrict db, Arena* restrict arena)
{
    static const char* const roots[] = {"/home/someone/repos", "/home/someone/.config", "/usr/local/share",
                                        "/mnt/c/Users/someone/source/repos/PersonalRepos"};
    static const char* const names[] = {"ncsh", "ttytest2", "website", "dotfiles", "kernel", "notes", "Services"};
    static const char* const subs[] = {"", "/src", "/tests/acceptance", "/src/interpreter/generated", "/docs"};

    time_t now = time(NULL);
    db->dirs = arena_malloc(arena, Z_BENCH_ENTRIES, z_Directory);
    for (size_t i = 0; i < Z_BENCH_ENTRIES; ++i) {
        char path[256];
        snprintf(path, sizeof(path), "%s/%s%zu%s", roots[i % 4], names[i % 7], i / 20, subs[i % 5]);
        db->dirs[db->count++] = (z_Directory){
            .rank = (double)(i % 13) + 1, .last_accessed = now - (time_t)(i * 3600), .path = *estrnew(path, arena)};
    }
}

static void z_bench_find(z_Database* restrict db, char* restrict target, Arena scratch)
{
    constexpr int runs = 20000;
    Str cwd = Str_Lit("/home/someone/repos/ncsh0");
    size_t found = 0;
    double start = now_ns();
    for (int i = 0; i < runs; ++i) {
        Arena run_scratch = scratch;
        Str copy = *estrnew(target, &run_scratch);
        found += z_match_find(&copy, cwd.value, cwd.length, db, &run_scratch) != NULL;
    }
    printf("find %-24s %10.0f ns%s\n", target, (now_ns() - start) / runs, found ? "" : " (no match)");
}

static void z_bench_file(z_Database* restrict db, Arena arena)
{
    constexpr int runs = 2000;
    double start = now_ns();
    for (int i = 0; i < runs; ++i) {
        db->dirty = true;
        z_exit(db, arena);
    }
    printf("%-29s %10.0f ns\n", "exit", (now_ns() - start) / runs);

    start = now_ns();
    for (int i = 0; i < runs; ++i) {
        z_exit(db, arena);
    }
    printf("%-29s %10.0f ns\n", "exit, nothing changed", (now_ns() - start) / runs);

    start = now_ns();
    for (int i = 0; i < runs; ++i) {
        Arena run_arena = arena;
        z_Database read = {0};
        if (z_init(&config_location, &read, &run_arena) != Z_SUCCESS || read.count != Z_BENCH_ENTRIES) {
            puts("z_bench: could not read the database");
            exit(EXIT_FAILURE);
        }
    }
    printf("%-29s %10.0f ns\n", "init", (now_ns() - start) / runs);
}

int main()
{
    ARENA_TEST_SETUP;
    SCRATCH_ARENA_TEST_SETUP;
    tty_init_caps();

    z_Database db = {.database_file = Z_DATABASE_FILE};
    z_bench_fill(&db, &arena);

    z_bench_find(&db, "ncsh", scratch_arena);
    z_bench_find(&db, "s", scratch_arena);
    z_bench_find(&db, "reposncshinterp", scratch_arena);
    z_bench_find(&db, "Services", scratch_arena);
    z_bench_find(&db, "'config notes", scratch_arena);
    z_bench_find(&db, "zzz", scratch_arena);
    z_bench_file(&db, arena);

    remove(Z_DATABASE_FILE);
    tty_deinit_caps();
    SCRATCH_ARENA_TEST_TEARDOWN;
    ARENA_TEST_TEARDOWN;
    return EXIT_SUCCESS;
}
