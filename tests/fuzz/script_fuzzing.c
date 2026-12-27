/* Fuzz noninteractive mode's front end without running anything: split a script into commands, then lex and
 * parse each command like interpreter_run does. */
#include <stddef.h>
#include <stdlib.h>
#include <string.h>

#include "../../src/interpreter/lex.h"
#include "../../src/interpreter/parse.h"
#include "../../src/interpreter/script.h"
#include "../lib/arena_test_helper.h"

int LLVMFuzzerTestOneInput(const uint8_t* Data, size_t Size)
{
    SCRATCH_ARENA_TEST_SETUP;

    // not null terminated: script_init takes the length
    char* source = arena_malloc(&scratch_arena, Size + 1, char);
    memcpy(source, Data, Size);

    Script script = script_init((Str){.value = source, .length = Size});
    while (true) {
        Arena cmd_scratch = scratch_arena; // reset for each command, like noninteractive_run
        Str cmd;
        if (!script_next(&script, &cmd, &cmd_scratch)) {
            break;
        }
        Lexemes lexemes = {0};
        lex(cmd, &lexemes, &cmd_scratch);
        if (!lexemes.too_long) {
            Parser_Output rv = parse(&lexemes, &cmd_scratch);
            (void)rv;
        }
    }

    SCRATCH_ARENA_TEST_TEARDOWN;
    return EXIT_SUCCESS;
}
