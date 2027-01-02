/* Copyright ncsh (C) by Alex Eski 2027 */
/* complete_bench.c: how long autocompletions and tab completion take, for a history of 1024 commands and the PATH it's
 * run with. Prints the time of one call. */

#define _DEFAULT_SOURCE // mkdtemp, clock_gettime

#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#include "../../src/defines.h"
#include "../../src/io/ac.h"
#include "../../src/io/bestline.h"
#include "../../src/io/complete.h"

#define BENCH_COMMANDS 1024
#define BENCH_FILES 1000

static Arena arena;
static Arena scratch;

[[nodiscard]]
static double now_ns()
{
    struct timespec now;
    clock_gettime(CLOCK_MONOTONIC, &now);
    return (double)now.tv_sec * 1e9 + (double)now.tv_nsec;
}

/* commands like the ones people have: a few programs with different arguments */
static void bench_history(Str* restrict history)
{
    static const char* const starts[] = {"git commit -m \"fix", "git checkout feature/", "nvim src/interpreter/",
                                         "make test_", "cd ~/repos/", "ls -la ", "docker compose up ", "grep -rn "};
    for (size_t i = 0; i < BENCH_COMMANDS; ++i) {
        char text[128];
        snprintf(text, sizeof(text), "%s%zu file%zu", starts[i % 8], i * 7919 % 400, i % 90);
        history[i] = *estrnew(text, &arena);
    }
}

static void bench_ac()
{
    Str* history = arena_malloc(&arena, BENCH_COMMANDS, Str);
    bench_history(history);

    constexpr int loads = 50;
    Autocompletion_Node* tree = NULL;
    double start = now_ns();
    for (int i = 0; i < loads; ++i) {
        Arena tree_arena = arena;
        arena_trim(&tree_arena, 0); // like in a new shell: the memory isn't there yet
        tree = ac_alloc(&tree_arena);
        ac_add_multiple(history, BENCH_COMMANDS, tree, &tree_arena);
    }
    printf("%-32s %10.0f ns\n", "load history", (now_ns() - start) / loads);

    static const char* const searches[] = {"g", "git ", "make test_12", "docker compose up 7", "zzz"};
    constexpr int runs = 20000;
    char match[NCSH_MAX_INPUT];
    for (size_t s = 0; s < sizeof(searches) / sizeof(searches[0]); ++s) {
        size_t found = 0;
        start = now_ns();
        for (int i = 0; i < runs; ++i) {
            found += ac_first(searches[s], match, tree);
        }
        printf("hint for %-23s %10.0f ns%s\n", searches[s], (now_ns() - start) / runs, found ? "" : " (no match)");
    }
}

static void names_none(Str start, Candidates* restrict c, Arena* restrict a)
{
    (void)start; (void)c; (void)a;
}

static void bench_complete(const char* line, int runs)
{
    static const Completion_Source source = {.commands = names_none, .variables = names_none};
    size_t count = 0;
    double start = now_ns();
    for (int i = 0; i < runs; ++i) {
        bestlineCompletions lc = {0};
        complete_line(line, strlen(line), &source, &lc, scratch);
        count = lc.len;
        bestlineFreeCompletions(&lc);
    }
    printf("tab after %-22s %10.0f ns (%zu)\n", line, (now_ns() - start) / runs, count);
}

int main()
{
    char dir[] = "/tmp/ncsh_complete_bench_XXXXXX";
    if (!arena_reserve(&arena, (size_t)1 << 28) || !arena_reserve(&scratch, (size_t)1 << 30) || !mkdtemp(dir) ||
        chdir(dir)) {
        perror("could not set up the benchmarks");
        return EXIT_FAILURE;
    }
    char name[32];
    for (int i = 0; i < BENCH_FILES; ++i) {
        snprintf(name, sizeof(name), "file_%04d", i);
        close(open(name, O_WRONLY | O_CREAT, 0644));
    }

    bench_ac();
    bench_complete("gi", 1); // reads each directory in PATH
    bench_complete("gi", 20);
    bench_complete("g", 20);
    bench_complete("cat file_0001", 200);
    bench_complete("cat file_", 200);
    setenv("PATH", "/usr/local/sbin:/usr/local/bin:/usr/sbin:/usr/bin:/sbin:/bin", 1);
    bench_complete("git", 200); // only local directories
    bench_complete("g", 200);

    for (int i = 0; i < BENCH_FILES; ++i) {
        snprintf(name, sizeof(name), "file_%04d", i);
        remove(name);
    }
    return rmdir(dir) ? EXIT_FAILURE : EXIT_SUCCESS;
}
