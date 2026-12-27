#define _DEFAULT_SOURCE // mkstemp

/* Fuzzes loading a history file into the autocompletion trie and looking up hints, what ncsh and ncsh-bash do on
 * startup and while typing. */

#include <assert.h>
#include <stddef.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "../../src/defines.h"
#include "../../src/io/ac.h"
#include "../../src/io/bestline.h"
#include "../lib/arena_test_helper.h"

static char history_file[] = "/tmp/ncsh_history_fuzz_XXXXXX";
static Autocompletion_Node* tree;
static Arena* tree_arena;

static void on_history_loaded(const char* in, int n)
{
    ac_add((char*)in, (size_t)n, tree, tree_arena);
}

static void cleanup(void)
{
    remove(history_file);
}

int LLVMFuzzerInitialize(int* argc, char*** argv)
{
    (void)argc;
    (void)argv;
    int fd = mkstemp(history_file);
    if (fd < 0) {
        abort();
    }
    close(fd);
    atexit(cleanup);
    bestlineSetOnHistoryLoadedCallback(on_history_loaded);
    return 0;
}

int LLVMFuzzerTestOneInput(const uint8_t* Data, size_t Size)
{
    ARENA_TEST_SETUP;
    SCRATCH_ARENA_TEST_SETUP;

    FILE* file = fopen(history_file, "wb");
    if (!file) {
        abort();
    }
    fwrite(Data, 1, Size, file);
    fclose(file);

    tree_arena = &arena;
    tree = ac_alloc(&arena);
    bestlineHistoryLoad(history_file);

    // look up hints for prefixes of every loaded entry, like typing them
    char* match = arena_malloc(&arena, NCSH_MAX_INPUT, char);
    char** history = bestlineHistory();
    for (unsigned i = 0; i < bestlineHistoryCount(); ++i) {
        size_t len = strlen(history[i]);
        if (len >= NCSH_MAX_INPUT) {
            continue;
        }
        char prefix[NCSH_MAX_INPUT];
        size_t prefix_len = len / 2 + 1;
        memcpy(prefix, history[i], prefix_len);
        prefix[prefix_len] = '\0';
        ac_first(prefix, match, tree, scratch_arena);
    }
    bestlineHistoryFree();

    ARENA_TEST_TEARDOWN;
    SCRATCH_ARENA_TEST_TEARDOWN;
    return 0;
}
