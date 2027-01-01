/* parse_tests.c: tests for the parser (parse.c): the syntax tree for each construct, syntax errors, and input that
 * needs more lines. */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "../etest.h"
#include "../../src/interpreter/lex.h"
#include "../../src/interpreter/parse.h"
#include "../lib/arena_test_helper.h"

static Parser_Output parse_str(const char* input, Arena* scratch)
{
    Lexemes lexemes = {0};
    lex(Str_Get((char*)input), &lexemes, scratch);
    return parse(&lexemes, scratch);
}

// a simple command with these words
static bool is_cmd(Node* n, size_t count, const char** words)
{
    if (!n || n->type != N_CMD || n->cmd.count != count) {
        printf("expected a command with %zu words\n", count);
        return false;
    }
    for (size_t i = 0; i < count; ++i) {
        if (strcmp(n->cmd.words[i].value, words[i])) {
            printf("word %zu: expected '%s', got '%s'\n", i, words[i], n->cmd.words[i].value);
            return false;
        }
    }
    return true;
}

#define CMD(n, ...) is_cmd(n, sizeof((const char*[]){__VA_ARGS__}) / sizeof(const char*), (const char*[]){__VA_ARGS__})

#define PARSE_SETUP(input)                                                                                             \
    SCRATCH_ARENA_TEST_SETUP;                                                                                          \
    Parser_Output out = parse_str(input, &scratch_arena);                                                              \
    if (out.parser_errno) {                                                                                            \
        printf("%s\n", out.msg ? out.msg : "(no message)");                                                           \
    }                                                                                                                  \
    eassert(!out.parser_errno);                                                                                        \
    Node* root = out.root;                                                                                             \
    eassert(root)

#define PARSE_TEARDOWN SCRATCH_ARENA_TEST_TEARDOWN

void parse_simple_test()
{
    PARSE_SETUP("ls -a --color");
    eassert(CMD(root, "ls", "-a", "--color"));
    eassert(!root->redirs);
    PARSE_TEARDOWN;
}

void parse_assignments_test()
{
    PARSE_SETUP("A=1 B=\"x y\" cmd C=3");
    eassert(root->type == N_CMD);
    eassert(root->cmd.assigns_count == 2);
    eassert(!strcmp(root->cmd.assigns[0].value, "A=1"));
    eassert(!strcmp(root->cmd.assigns[1].value, "B=\"x y\""));
    eassert(CMD(root, "cmd", "C=3")); // after the command name it's an argument
    PARSE_TEARDOWN;
}

void parse_array_assignments_test()
{
    PARSE_SETUP("a=(x y) b[i+1]=v c+=w d+=(z) cmd e[1]=f");
    eassert(root->cmd.assigns_count == 4);
    eassert(!strcmp(root->cmd.assigns[0].value, "a=(x y)"));
    eassert(!strcmp(root->cmd.assigns[1].value, "b[i+1]=v"));
    eassert(!strcmp(root->cmd.assigns[3].value, "d+=(z)"));
    eassert(CMD(root, "cmd", "e[1]=f"));
    PARSE_TEARDOWN;
}

void parse_assignment_only_test()
{
    PARSE_SETUP("X=1");
    eassert(root->type == N_CMD);
    eassert(root->cmd.assigns_count == 1);
    eassert(root->cmd.count == 0);
    PARSE_TEARDOWN;
}

void parse_list_test()
{
    PARSE_SETUP("a; b\nc &");
    eassert(root->type == N_LIST);
    eassert(root->list.count == 3);
    eassert(CMD(root->list.items[0], "a"));
    eassert(CMD(root->list.items[1], "b"));
    eassert(root->list.items[2]->type == N_BG);
    eassert(CMD(root->list.items[2]->one.child, "c"));
    PARSE_TEARDOWN;
}

void parse_and_or_test()
{
    // left associative: (a && b) || c
    PARSE_SETUP("a && b ||\n c");
    eassert(root->type == N_OR);
    eassert(root->bin.left->type == N_AND);
    eassert(CMD(root->bin.left->bin.left, "a"));
    eassert(CMD(root->bin.left->bin.right, "b"));
    eassert(CMD(root->bin.right, "c"));
    PARSE_TEARDOWN;
}

void parse_pipeline_test()
{
    PARSE_SETUP("! ls | sort |\n wc -l");
    eassert(root->type == N_NOT);
    Node* pipe = root->one.child;
    eassert(pipe->type == N_PIPE);
    eassert(pipe->list.count == 3);
    eassert(CMD(pipe->list.items[0], "ls"));
    eassert(CMD(pipe->list.items[2], "wc", "-l"));
    PARSE_TEARDOWN;
}

void parse_redirections_test()
{
    PARSE_SETUP("cmd <in >out 2>>err 2>&1 &>both 3<&- arg");
    eassert(CMD(root, "cmd", "arg"));
    Redir* r = root->redirs;
    eassert(r && r->type == R_IN && r->fd == 0 && !strcmp(r->target.value, "in"));
    r = r->next;
    eassert(r && r->type == R_OUT && r->fd == 1 && !strcmp(r->target.value, "out"));
    r = r->next;
    eassert(r && r->type == R_APPEND && r->fd == 2 && !strcmp(r->target.value, "err"));
    r = r->next;
    eassert(r && r->type == R_DUP_OUT && r->fd == 2 && !strcmp(r->target.value, "1"));
    r = r->next;
    eassert(r && r->type == R_OUT_ERR);
    r = r->next;
    eassert(r && r->type == R_DUP_IN && r->fd == 3 && !strcmp(r->target.value, "-"));
    eassert(!r->next);
    PARSE_TEARDOWN;
}

void parse_heredoc_test()
{
    PARSE_SETUP("cat <<EOF | tr a b\nbody $x\nEOF\necho after");
    eassert(root->type == N_LIST);
    Node* pipe = root->list.items[0];
    eassert(pipe->type == N_PIPE);
    Redir* r = pipe->list.items[0]->redirs;
    eassert(r && r->type == R_HEREDOC && r->fd == 0 && !r->quoted);
    eassert(!strcmp(r->target.value, "body $x\n"));
    eassert(CMD(root->list.items[1], "echo", "after"));
    PARSE_TEARDOWN;
}

void parse_if_test()
{
    PARSE_SETUP("if a; b\nthen c; d; elif e; then f; else g; h; fi");
    eassert(root->type == N_IF);
    eassert(root->if_.cond->type == N_LIST);
    eassert(root->if_.then->type == N_LIST && root->if_.then->list.count == 2);
    Node* elif = root->if_.els;
    eassert(elif && elif->type == N_IF);
    eassert(CMD(elif->if_.cond, "e"));
    eassert(CMD(elif->if_.then, "f"));
    eassert(elif->if_.els->type == N_LIST && elif->if_.els->list.count == 2);
    PARSE_TEARDOWN;
}

void parse_reserved_words_test()
{
    // reserved words only where a command starts
    PARSE_SETUP("echo if then fi done");
    eassert(CMD(root, "echo", "if", "then", "fi", "done"));
    PARSE_TEARDOWN;
}

void parse_while_until_test()
{
    PARSE_SETUP("while a; do b; c; done; until d; do e; done");
    eassert(root->type == N_LIST);
    Node* w = root->list.items[0];
    eassert(w->type == N_WHILE);
    eassert(CMD(w->loop.cond, "a"));
    eassert(w->loop.body->type == N_LIST && w->loop.body->list.count == 2);
    eassert(root->list.items[1]->type == N_UNTIL);
    PARSE_TEARDOWN;
}

void parse_for_test()
{
    PARSE_SETUP("for x in a \"b c\" $d\ndo echo $x; done");
    eassert(root->type == N_FOR);
    eassert(!strcmp(root->for_.name.value, "x"));
    eassert(root->for_.has_in && root->for_.count == 3);
    eassert(!strcmp(root->for_.words[1].value, "\"b c\""));
    eassert(CMD(root->for_.body, "echo", "$x"));
    PARSE_TEARDOWN;
}

void parse_for_params_test()
{
    PARSE_SETUP("for x; do echo $x; done");
    eassert(root->type == N_FOR);
    eassert(!root->for_.has_in);
    PARSE_TEARDOWN;
}

void parse_for_arith_test()
{
    PARSE_SETUP("for ((i = 0; ; i++)) do echo $i; done");
    eassert(root->type == N_FOR_ARITH);
    eassert(!strcmp(root->for_arith.init.value, "i = 0"));
    eassert(!strcmp(root->for_arith.cond.value, "1")); // an empty condition is true
    eassert(!strcmp(root->for_arith.step.value, " i++"));
    PARSE_TEARDOWN;
}

void parse_case_test()
{
    PARSE_SETUP("case $x in\n  a|b) one;;\n  (c) two; three;;&\n  *) ;;\nesac");
    eassert(root->type == N_CASE);
    eassert(!strcmp(root->case_.word.value, "$x"));
    eassert(root->case_.count == 3);
    eassert(root->case_.items[0].count == 2);
    eassert(!strcmp(root->case_.items[0].patterns[1].value, "b"));
    eassert(CMD(root->case_.items[0].body, "one"));
    eassert(root->case_.items[1].body->type == N_LIST);
    eassert(root->case_.items[1].end == CASE_CONTINUE);
    eassert(!root->case_.items[2].body);
    PARSE_TEARDOWN;
}

void parse_case_last_item_without_dsemi_test()
{
    PARSE_SETUP("case x in x) echo x\nesac");
    eassert(root->type == N_CASE);
    eassert(root->case_.count == 1);
    PARSE_TEARDOWN;
}

void parse_group_subshell_test()
{
    PARSE_SETUP("{ a; b; } > out; (c; d)");
    eassert(root->type == N_LIST);
    Node* g = root->list.items[0];
    eassert(g->type == N_GROUP);
    eassert(g->redirs && g->redirs->type == R_OUT);
    eassert(root->list.items[1]->type == N_SUBSHELL);
    PARSE_TEARDOWN;
}

void parse_function_test()
{
    PARSE_SETUP("f() { echo $1; }; function g { :; }; function h() (x)");
    eassert(root->type == N_LIST);
    Node* f = root->list.items[0];
    eassert(f->type == N_FUNC && !strcmp(f->func.name.value, "f"));
    eassert(f->func.body->type == N_GROUP);
    eassert(root->list.items[1]->type == N_FUNC);
    eassert(root->list.items[2]->func.body->type == N_SUBSHELL);
    PARSE_TEARDOWN;
}

void parse_arith_cond_test()
{
    PARSE_SETUP("((x += 2)) && [[ $a == b* && ( -n $c ) ]]");
    eassert(root->type == N_AND);
    eassert(root->bin.left->type == N_ARITH);
    eassert(!strcmp(root->bin.left->arith.expr.value, "x += 2"));
    Node* c = root->bin.right;
    eassert(c->type == N_COND);
    eassert(c->cond.count == 8);
    eassert(!strcmp(c->cond.words[3].value, "&&"));
    eassert(!strcmp(c->cond.words[4].value, "("));
    PARSE_TEARDOWN;
}

void parse_nested_test()
{
    PARSE_SETUP("for i in 1 2; do if [ $i = 1 ]; then while true; do break; done; fi; done");
    eassert(root->type == N_FOR);
    Node* i = root->for_.body;
    eassert(i->type == N_IF);
    eassert(i->if_.then->type == N_WHILE);
    PARSE_TEARDOWN;
}

void parse_empty_test()
{
    SCRATCH_ARENA_TEST_SETUP;
    eassert(parse_str("", &scratch_arena).parser_errno == PE_NOTHING);
    eassert(parse_str("  # comment", &scratch_arena).parser_errno == PE_NOTHING);
    eassert(parse_str("\n\n", &scratch_arena).parser_errno == PE_NOTHING);
    SCRATCH_ARENA_TEST_TEARDOWN;
}

void parse_syntax_errors_test()
{
    SCRATCH_ARENA_TEST_SETUP;
    const char* errors[] = {"fi", "if true; then fi", "| ls", "ls ||| wc", "done", "a && && b", "echo >",
                            "for 1x in a; do :; done", "case x in esac) ;; esac b", "{ }", "( )", "a;;"};
    for (size_t i = 0; i < sizeof(errors) / sizeof(errors[0]); ++i) {
        Parser_Output out = parse_str(errors[i], &scratch_arena);
        if (out.parser_errno != PE_SYNTAX) {
            printf("'%s': expected a syntax error, got %d\n", errors[i], out.parser_errno);
        }
        eassert(out.parser_errno == PE_SYNTAX);
        eassert(out.msg);
    }
    SCRATCH_ARENA_TEST_TEARDOWN;
}

void parse_incomplete_test()
{
    SCRATCH_ARENA_TEST_SETUP;
    const char* incomplete[] = {"if true; then", "while true; do echo", "ls |", "a &&", "echo 'open", "f() {",
                                "case x in", "for i in a b", "echo $(ls", "{ echo", "(echo", "[[ x"};
    for (size_t i = 0; i < sizeof(incomplete) / sizeof(incomplete[0]); ++i) {
        Parser_Output out = parse_str(incomplete[i], &scratch_arena);
        if (out.parser_errno != PE_INCOMPLETE) {
            printf("'%s': expected incomplete, got %d\n", incomplete[i], out.parser_errno);
        }
        eassert(out.parser_errno == PE_INCOMPLETE);
    }
    SCRATCH_ARENA_TEST_TEARDOWN;
}

void parse_deep_nesting_test()
{
    SCRATCH_ARENA_TEST_SETUP;
    // an error, not a stack overflow
    char input[4096];
    size_t n = 0;
    for (size_t i = 0; i < 1000; ++i) {
        input[n++] = '(';
    }
    input[n] = 0;
    Parser_Output out = parse_str(input, &scratch_arena);
    eassert(out.parser_errno);
    SCRATCH_ARENA_TEST_TEARDOWN;
}

void parse_ast_copy_test()
{
    PARSE_SETUP("f() { for i in a b; do case $i in a) echo \"$i\" > out;; esac; done; }");
    char* memory = malloc(1 << 20);
    Arena copy_arena = {.start = memory, .end = memory + (1 << 20)};
    Node* copy = ast_copy(root, &copy_arena);
    // the copy doesn't point into the scratch arena
    memset(scratch_memory, 0, scratch_arena_capacity);
    eassert(copy->type == N_FUNC);
    eassert(!strcmp(copy->func.name.value, "f"));
    Node* loop = copy->func.body->one.child;
    eassert(loop->type == N_FOR && loop->for_.count == 2);
    Node* c = loop->for_.body;
    eassert(c->type == N_CASE);
    eassert(!strcmp(c->case_.items[0].body->redirs->target.value, "out"));
    eassert(!strcmp(c->case_.items[0].body->cmd.words[1].value, "\"$i\""));
    free(memory);
    PARSE_TEARDOWN;
}

// the tree printed back as text: jobs show it, type prints functions with it
void parse_ast_text_test()
{
    SCRATCH_ARENA_TEST_SETUP;
    const char* cases[][2] = {
        {"ls -l | wc -l > out", "ls -l | wc -l > out"},
        {"a && b || ! c", "a && b || ! c"},
        {"if a; then b; elif c; then d; else e; fi", "if a; then b; elif c; then d; else e; fi"},
        {"for i in 1 2; do echo $i; done", "for i in 1 2; do echo $i; done"},
        {"while true\ndo\n  x\ndone 2>&1", "while true; do x; done 2>&1"},
        {"case $x in a|b) one;; *) two;& esac", "case $x in a | b) one;; *) two;& esac"},
        {"f() { local y=1; }", "f () { local y=1; }"},
        {"(cd /; ls) & { a; b; }", "( cd /; ls ) & { a; b; }"},
        {"X=1 cmd <<<'s' 3>&-", "X=1 cmd <<< 's' 3>&-"},
        {"((i++)); [[ -n $x ]]", "((i++)); [[ -n $x ]]"},
        {"a |& b", "a 2>&1 | b"},
        {"select x in 1 2; do echo $x; done", "select x in 1 2; do echo $x; done"},
        {"exec {fd}>out", "exec {fd}> out"},
        {"time -p (a)", "time -p ( a )"},
        {"{ (a); }", "{ ( a ); }"},
    };
    for (size_t i = 0; i < sizeof(cases) / sizeof(cases[0]); ++i) {
        Parser_Output out = parse_str(cases[i][0], &scratch_arena);
        eassert(!out.parser_errno);
        char* text = ast_text(out.root, &scratch_arena);
        if (strcmp(text, cases[i][1])) {
            printf("'%s' printed as '%s', expected '%s'\n", cases[i][0], text, cases[i][1]);
        }
        eassert(!strcmp(text, cases[i][1]));
    }
    SCRATCH_ARENA_TEST_TEARDOWN;
}

void parser_tests()
{
    etest_start();

    etest_run(parse_simple_test);
    etest_run(parse_assignments_test);
    etest_run(parse_assignment_only_test);
    etest_run(parse_array_assignments_test);
    etest_run(parse_list_test);
    etest_run(parse_and_or_test);
    etest_run(parse_pipeline_test);
    etest_run(parse_redirections_test);
    etest_run(parse_heredoc_test);
    etest_run(parse_if_test);
    etest_run(parse_reserved_words_test);
    etest_run(parse_while_until_test);
    etest_run(parse_for_test);
    etest_run(parse_for_params_test);
    etest_run(parse_for_arith_test);
    etest_run(parse_case_test);
    etest_run(parse_case_last_item_without_dsemi_test);
    etest_run(parse_group_subshell_test);
    etest_run(parse_function_test);
    etest_run(parse_arith_cond_test);
    etest_run(parse_nested_test);
    etest_run(parse_empty_test);
    etest_run(parse_syntax_errors_test);
    etest_run(parse_incomplete_test);
    etest_run(parse_deep_nesting_test);
    etest_run(parse_ast_copy_test);
    etest_run(parse_ast_text_test);

    etest_finish();
}

#ifndef TEST_ALL
int main(void)
{
    parser_tests();
    return EXIT_SUCCESS;
}
#endif /* ifndef TEST_ALL */
