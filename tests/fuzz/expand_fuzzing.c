/* Fuzzes variable, home (~), glob, alias, and math expression variable expansion on parsed input.
 * Only expands, never runs the VM: the input would be executed as shell commands. */

#include <setjmp.h>
#include <signal.h>
#include <stddef.h>
#include <stdlib.h>
#include <string.h>

#include "../../src/alias.h"
#include "../../src/env.h"
#include "../../src/vars.h"
#include "../../src/interpreter/expand.h"
#include "../../src/interpreter/lex.h"
#include "../../src/interpreter/parse.h"
#include "../../src/interpreter/vm_types.h"
#include "../../src/ttyio/ttyio.h"
#include "../lib/arena_test_helper.h"
#include "../lib/shell_test_helper.h"

// globals the interpreter expects (normally defined in main.c)
jmp_buf env_jmp_buf;
sig_atomic_t vm_child_pid;
volatile int sigwinch_caught;

extern char** environ;

int LLVMFuzzerInitialize(int* argc, char*** argv)
{
    (void)argc;
    (void)argv;
    tty_init_caps();
    return 0;
}

int LLVMFuzzerTestOneInput(const uint8_t* Data, size_t Size)
{
    ARENA_TEST_SETUP;
    SCRATCH_ARENA_TEST_SETUP;

    Shell shell = {0};
    shell_init(&shell, &arena, environ);
    // some variables and an alias for the input to refer to
    vars_set_str(&shell, Str_Lit("VAR"), Str_Lit("value"));
    Num forty_two = estrtonum(Str_Lit("42")); // not inside Var_n: the macro would split Str_Lit's commas
    *vars_add_or_get(shell.vars, Str_Lit("NUM"), &shell.arena) = Var_n(forty_two);
    vars_set_str(&shell, Str_Lit("EMPTY"), Str_Lit(""));
    vars_set_str(&shell, Str_Lit("SPACES"), Str_Lit(" a  b "));
    shell.params_count = 2;
    shell.params = arena_malloc(&shell.arena, 2, Str);
    shell.params[0] = Str_Lit("p 1");
    shell.params[1] = Str_Lit("");
    alias_add(*estrdup(&Str_Lit("ll=ls -l"), &shell.arena), &shell.arena);

    Str line = {.value = arena_malloc(&scratch_arena, Size + 1, char), .length = Size + 1};
    memcpy(line.value, Data, Size);
    line.value[Size] = '\0';
    line.length = strlen(line.value) + 1;

    Lexemes lexemes = {0};
    lex(line, &lexemes, &scratch_arena);
    Parser_Output rv = parse(&lexemes, &scratch_arena);
    if (!rv.parser_errno && rv.output.stmts && rv.output.stmts->head && rv.output.stmts->head->commands) {
        Vm_Data vm = {.stmts = rv.output.stmts, .cur_stmt = rv.output.stmts->head, .sh = &shell, .s = &scratch_arena};
        vm.next_cmds = vm.cur_stmt->commands;
        vm.next_cmds->pos = 0;
        // expand every command group in the first statement
        for (Commands* cmds = vm.next_cmds; cmds; cmds = cmds->next) {
            vm.cmds = cmds;
            (void)expand(&vm, &scratch_arena); // expansion errors (${X:?}) are fine
        }
    }

    alias_reset(); // the alias table lives in this run's arena
    ARENA_TEST_TEARDOWN;
    SCRATCH_ARENA_TEST_TEARDOWN;
    return 0;
}
