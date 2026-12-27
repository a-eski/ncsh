/* Fuzzes the lexer and parser together.
 * Doesn't run the VM: the input would be executed as shell commands on the machine running the fuzzer. */

#include <stddef.h>
#include <stdlib.h>
#include <string.h>

#include "../../src/interpreter/lex.h"
#include "../../src/interpreter/parse.h"
#include "../lib/arena_test_helper.h"

int LLVMFuzzerTestOneInput(const uint8_t* Data, size_t Size)
{
    SCRATCH_ARENA_TEST_SETUP;

    Str line = {.value = arena_malloc(&scratch_arena, Size + 1, char), .length = Size + 1};
    memcpy(line.value, Data, Size);
    line.value[Size] = '\0';
    line.length = strlen(line.value) + 1;

    Lexemes lexemes = {0};
    lex(line, &lexemes, &scratch_arena);
    (void)parse(&lexemes, &scratch_arena);

    SCRATCH_ARENA_TEST_TEARDOWN;
    return EXIT_SUCCESS;
}
