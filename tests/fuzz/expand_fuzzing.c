/* Fuzzes word expansion on parsed input: every word of the syntax tree (commands, assignments, redirection targets,
 * here-documents, case patterns, for lists, [[ ]] operands, arithmetic) is expanded.
 * Nothing is executed: the input would run as shell commands, and fuzz builds turn command substitution off. */

#include <signal.h>
#include <stddef.h>
#include <stdlib.h>
#include <string.h>

#include "../../src/alias.h"
#include "../../src/env.h"
#include "../../src/vars.h"
#include "../../src/interpreter/lex.h"
#include "../../src/interpreter/parse.h"
#include "../../src/interpreter/shopt.h"
#include "../../src/interpreter/word.h"
#include "../../src/ttyio/ttyio.h"
#include "../lib/arena_test_helper.h"
#include "../lib/shell_test_helper.h"

// globals the interpreter expects (normally defined in main.c)
sig_atomic_t vm_child_pid;
volatile int sigwinch_caught;

extern char** environ;

static void expand_node(Node* n, Shell* shell, Arena scratch, int depth);

static void expand_words(Str* words, size_t count, Shell* shell, Arena scratch)
{
    for (size_t i = 0; i < count; ++i) {
        Arena word_scratch = scratch;
        Fields fields = {0};
        (void)word_expand(words[i], WF_NONE, shell, &word_scratch, &fields); // errors (${X:?}) are fine
    }
}

static void expand_node(Node* n, Shell* shell, Arena scratch, int depth)
{
    if (!n || depth > 100) {
        return;
    }
    for (Redir* r = n->redirs; r; r = r->next) {
        Arena s = scratch;
        if (r->type == R_HEREDOC) {
            if (!r->quoted) {
                (void)word_expand_heredoc(r->target, shell, &s);
            }
        }
        else {
            (void)word_expand_str(r->target, WF_NONE, shell, &s);
        }
    }
    switch (n->type) {
    case N_CMD:
        for (size_t i = 0; i < n->cmd.assigns_count; ++i) {
            Arena s = scratch;
            Str value = n->cmd.assigns[i];
            char* eq = memchr(value.value, '=', value.length - 1);
            if (eq) {
                Str raw = {.value = eq + 1, .length = value.length - (size_t)(eq - value.value) - 1};
                (void)word_expand_str(raw, WF_ASSIGNMENT, shell, &s);
            }
        }
        expand_words(n->cmd.words, n->cmd.count, shell, scratch);
        break;
    case N_PIPE:
    case N_LIST:
        for (size_t i = 0; i < n->list.count; ++i) {
            expand_node(n->list.items[i], shell, scratch, depth + 1);
        }
        break;
    case N_AND:
    case N_OR:
        expand_node(n->bin.left, shell, scratch, depth + 1);
        expand_node(n->bin.right, shell, scratch, depth + 1);
        break;
    case N_NOT:
    case N_BG:
    case N_GROUP:
    case N_SUBSHELL:
        expand_node(n->one.child, shell, scratch, depth + 1);
        break;
    case N_IF:
        expand_node(n->if_.cond, shell, scratch, depth + 1);
        expand_node(n->if_.then, shell, scratch, depth + 1);
        expand_node(n->if_.els, shell, scratch, depth + 1);
        break;
    case N_WHILE:
    case N_UNTIL:
        expand_node(n->loop.cond, shell, scratch, depth + 1);
        expand_node(n->loop.body, shell, scratch, depth + 1);
        break;
    case N_TIME:
        expand_node(n->time.child, shell, scratch, depth + 1);
        break;
    case N_FOR:
    case N_SELECT:
        expand_words(n->for_.words, n->for_.count, shell, scratch);
        expand_node(n->for_.body, shell, scratch, depth + 1);
        break;
    case N_FOR_ARITH: {
        int64_t v;
        Arena s = scratch;
        (void)word_arith(n->for_arith.init, shell, &s, &v);
        s = scratch;
        (void)word_arith(n->for_arith.cond, shell, &s, &v);
        s = scratch;
        (void)word_arith(n->for_arith.step, shell, &s, &v);
        expand_node(n->for_arith.body, shell, scratch, depth + 1);
        break;
    }
    case N_ARITH: {
        int64_t v;
        Arena s = scratch;
        (void)word_arith(n->arith.expr, shell, &s, &v);
        break;
    }
    case N_CASE: {
        Arena s = scratch;
        (void)word_expand_str(n->case_.word, WF_NONE, shell, &s);
        for (size_t i = 0; i < n->case_.count; ++i) {
            for (size_t p = 0; p < n->case_.items[i].count; ++p) {
                s = scratch;
                (void)word_expand_pattern(n->case_.items[i].patterns[p], shell, &s);
            }
            expand_node(n->case_.items[i].body, shell, scratch, depth + 1);
        }
        break;
    }
    case N_COND:
        for (size_t i = 0; i < n->cond.count; ++i) {
            Arena s = scratch;
            (void)word_expand_pattern(n->cond.words[i], shell, &s);
        }
        break;
    case N_FUNC:
        expand_node(n->func.body, shell, scratch, depth + 1);
        break;
    }
}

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
    shopt_init(&shell, false);
    shell.shopt[SHOPT_EXTGLOB] = lex_extglob = true;
    // some variables and an alias for the input to refer to
    (void)vars_set_str(&shell, Str_Lit("VAR"), Str_Lit("value"));
    (void)vars_set_str(&shell, Str_Lit("NUM"), Str_Lit("42"));
    (void)vars_set_str(&shell, Str_Lit("SELF"), Str_Lit("SELF=5")); // $((SELF)) changes the text it evaluates
    (void)vars_set_str(&shell, Str_Lit("EMPTY"), Str_Lit(""));
    (void)vars_set_str(&shell, Str_Lit("SPACES"), Str_Lit(" a  b "));
    Array* arr = vars_array(&shell, Str_Lit("ARR"), true); // ${ARR[@]}, ${!ARR[@]}, ${ARR[3]} ...
    array_set(arr, 0, Str_Lit("zero"));
    array_set(arr, 3, Str_Lit("t h"));
    Assoc* map = vars_assoc(&shell, Str_Lit("MAP"), true); // ${MAP[key]}, ${!MAP[@]} ...
    assoc_set(map, Str_Lit("key"), Str_Lit("value"));
    assoc_set(map, Str_Lit("a b"), Str_Lit(""));
    shell.params_count = 2;
    shell.params = arena_malloc(&shell.arena, 2, Str);
    shell.params[0] = Str_Lit("p 1");
    shell.params[1] = Str_Lit("");
    alias_add(*estrdup(&Str_Lit("ll=ls -l"), &shell.arena));

    Str line = {.value = arena_malloc(&scratch_arena, Size + 1, char), .length = Size + 1};
    memcpy(line.value, Data, Size);
    line.value[Size] = '\0';
    line.length = strlen(line.value) + 1;

    Lexemes lexemes = {0};
    lex(line, &lexemes, &scratch_arena);
    Parser_Output rv = parse(&lexemes, &scratch_arena);
    if (!rv.parser_errno && rv.root) {
        expand_node(rv.root, &shell, scratch_arena, 0);
    }

    vars_free(&shell);
    env_free(&shell);
    alias_delete(); // the alias table lives in this run's arena
    ARENA_TEST_TEARDOWN;
    SCRATCH_ARENA_TEST_TEARDOWN;
    return 0;
}
