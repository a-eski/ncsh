#include <stddef.h>
#include <stdlib.h>
#include <string.h>

#include "../../src/defines.h"
#include "../../src/io/ac.h"
#include "../lib/arena_test_helper.h"

int LLVMFuzzerTestOneInput(const uint8_t* Data, size_t Size)
{
    ARENA_TEST_SETUP;

    Autocompletion_Node* autocompletions = ac_alloc(&arena);
    // each line is a command, then the starts of the last one are looked up
    Str text = estrndup((const char*)Data, Size, &arena);
    Str last = Str_Lit("");
    for (char* line = strtok(text.value, "\n"); line; line = strtok(NULL, "\n")) {
        last = Str_Get(line);
        ac_add(last, autocompletions, &arena);
    }

    char match[NCSH_MAX_INPUT];
    Autocompletion matches[NCSH_MAX_AUTOCOMPLETION_MATCHES];
    for (size_t n = last.length > 64 ? 64 : last.length - 1; n > 0; --n) {
        Arena scratch = arena;
        Str start = estrndup(last.value, n, &scratch);
        size_t count = ac_get(start.value, matches, autocompletions, &scratch);
        if (ac_first(start.value, match, autocompletions) && !count) {
            abort(); // one of them finds what the other one doesn't
        }
    }

    ARENA_TEST_TEARDOWN;
    return 0;
}
