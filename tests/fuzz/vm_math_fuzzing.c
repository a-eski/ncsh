/* Fuzzes math: $(( )) arithmetic expressions (arith_eval) and numeric conditions like [ 1 -lt 2 ].
 * Nothing is executed. */

#include <setjmp.h>
#include <signal.h>
#include <stddef.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <fcntl.h>

#include "../../src/interpreter/arith.h"
#include "../../src/interpreter/lex.h"
#include "../../src/interpreter/parse.h"
#include "../../src/interpreter/vm_math.h"
#include "../../src/interpreter/vm_types.h"
#include "../../src/ttyio/ttyio.h"
#include "../lib/arena_test_helper.h"
#include "../lib/shell_test_helper.h"

jmp_buf env_jmp_buf;
sig_atomic_t vm_child_pid;
volatile int sigwinch_caught;


int LLVMFuzzerInitialize(int* argc, char*** argv)
{
    (void)argc;
    (void)argv;
    tty_init_caps();
    return 0;
}

static bool parse_line(const char* prefix, const uint8_t* data, size_t size, const char* suffix, Parser_Output* out,
                       Arena* restrict scratch)
{
    size_t prefix_len = strlen(prefix);
    size_t suffix_len = strlen(suffix);
    Str line = {.value = arena_malloc(scratch, prefix_len + size + suffix_len + 1, char)};
    memcpy(line.value, prefix, prefix_len);
    memcpy(line.value + prefix_len, data, size);
    memcpy(line.value + prefix_len + size, suffix, suffix_len);
    line.value[prefix_len + size + suffix_len] = '\0';
    line.length = strlen(line.value) + 1;

    Lexemes lexemes = {0};
    lex(line, &lexemes, scratch);
    *out = parse(&lexemes, scratch);
    return !out->parser_errno && out->output.stmts && out->output.stmts->head && out->output.stmts->head->commands;
}

int LLVMFuzzerTestOneInput(const uint8_t* Data, size_t Size)
{
    SCRATCH_ARENA_TEST_SETUP;

    // arithmetic expression, with variables to read and assign
    {
        static char memory[1 << 21]; // reused for every input: a fresh arena of 64MB each time is slow
        Arena a = {.start = memory, .end = memory + sizeof(memory)};
        Shell shell = {0};
        char* envp[] = {NULL};
        shell_init(&shell, &a, envp);
        vars_set_str(&shell, Str_Lit("x"), Str_Lit("3"));
        vars_set_str(&shell, Str_Lit("e"), Str_Lit("x * 2 + 1"));
        int64_t result;
        (void)arith_eval((const char*)Data, Size, &shell, &shell.scratch, &result);
    }

    Parser_Output rv;
    // condition: the input's first command group, vm_math_condition validates the operands and operator itself
    if (parse_line("", Data, Size, "", &rv, &scratch_arena)) {
        Vm_Data vm = {.stmts = rv.output.stmts, .cur_stmt = rv.output.stmts->head, .s = &scratch_arena};
        vm.cmds = vm.cur_stmt->commands;
        if (vm.cmds->count >= 3) {
            vm_math_condition(&vm);
        }
    }

    SCRATCH_ARENA_TEST_TEARDOWN;
    return 0;
}
