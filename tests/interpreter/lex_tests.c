#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "../etest.h"
#include "../../src/defines.h"
#include "../../src/interpreter/lex.h"
#include "../lib/arena_test_helper.h"
#include "../lib/test_defines.h"

[[maybe_unused]]
typedef struct {
    enum Token tok;
    const char* str;
} Lex_Expect;

// lexes line, checks the lexemes are expected (token and string), prints the first difference
static bool lex_check(const char* line, const Lex_Expect* expected, size_t n, Arena* scratch)
{
    Lexemes lexemes = {0};
    lex(Str_Get((char*)line), &lexemes, scratch);
    bool ok = lexemes.count == n;
    for (size_t i = 0; ok && i < n; ++i) {
        ok = lexemes.ops[i] == expected[i].tok && !strcmp(lexemes.strs[i].value, expected[i].str) &&
             lexemes.strs[i].length == strlen(expected[i].str) + 1;
    }
    if (!ok) {
        printf("lex '%s': expected %zu lexemes, got %zu\n", line, n, lexemes.count);
        for (size_t i = 0; i < lexemes.count; ++i) {
            printf("  %zu: %d '%s'%s\n", i, lexemes.ops[i], lexemes.strs[i].value,
                   i < n && (lexemes.ops[i] != expected[i].tok || strcmp(lexemes.strs[i].value, expected[i].str))
                       ? "  <- different"
                       : "");
        }
    }
    return ok;
}

#define lex_expect(line, ...)                                                                                          \
    SCRATCH_ARENA_TEST_SETUP;                                                                                          \
    const Lex_Expect expected[] = {__VA_ARGS__};                                                                       \
    eassert(lex_check(line, expected, sizeof(expected) / sizeof(expected[0]), &scratch_arena));                        \
    SCRATCH_ARENA_TEST_TEARDOWN;

void lex_print(Lexemes* lexemes)
{
    printf("count %zu\n", lexemes->count);

    for (size_t i = 0; i < lexemes->count; ++i)
        printf("%s, %zu\n", lexemes->strs[i].value, i);
}


// found by fuzz_vm_math: more than LEXER_TOKENS_LIMIT tokens wrote past the end of the lexeme arrays.
// the arrays are now sized from the input, so long lines (and multi-line constructs in scripts) lex completely.
void lex_many_tokens_test()
{
    SCRATCH_ARENA_TEST_SETUP;

    char line[NCSH_MAX_INPUT];
    size_t len = 0;
    for (size_t i = 0; i < LEXER_TOKENS_LIMIT * 2; ++i) {
        line[len++] = 'a';
        line[len++] = ' ';
    }
    line[len] = '\0';

    Lexemes lexemes = {0};
    lex(Str(line, len + 1), &lexemes, &scratch_arena);
    eassert(!lexemes.too_long);
    eassert(lexemes.count == LEXER_TOKENS_LIMIT * 2);
    for (size_t i = 0; i < lexemes.count; ++i) {
        eassert(lexemes.strs[i].length == 2);
    }

    SCRATCH_ARENA_TEST_TEARDOWN;
}

// operators only: each character is its own lexeme, the most lexemes per character
void lex_many_operators_test()
{
    SCRATCH_ARENA_TEST_SETUP;

    // ;; is one operator: 1000 semicolons are 500 lexemes
    char line[NCSH_MAX_INPUT];
    size_t len = 0;
    for (size_t i = 0; i < 1000; ++i) {
        line[len++] = ';';
    }
    line[len] = '\0';

    Lexemes lexemes = {0};
    lex(Str(line, len + 1), &lexemes, &scratch_arena);
    eassert(!lexemes.too_long);
    eassert(lexemes.count == 500);
    eassert(lexemes.ops[0] == T_DSEMI);

    SCRATCH_ARENA_TEST_TEARDOWN;
}

void lex_too_long_test()
{
    SCRATCH_ARENA_TEST_SETUP;

    size_t len = LEX_MAX_INPUT + 10;
    char* line = arena_malloc(&scratch_arena, len + 1, char);
    memset(line, 'a', len);
    line[len] = '\0';

    Lexemes lexemes = {0};
    lex(Str(line, len + 1), &lexemes, &scratch_arena);
    eassert(lexemes.too_long);
    eassert(lexemes.count == 0);

    SCRATCH_ARENA_TEST_TEARDOWN;
}

// a comment runs to the end of the line: operators in it aren't tokens (echo a # x | y used to make a pipe)
void lex_comment_operators_test()
{
    SCRATCH_ARENA_TEST_SETUP;

    Lexemes lexemes = {0};
    lex(Str_Lit("echo a # x | y; z"), &lexemes, &scratch_arena);
    eassert(lexemes.count == 2);
    eassert(!strcmp(lexemes.strs[0].value, "echo"));
    eassert(!strcmp(lexemes.strs[1].value, "a"));

    SCRATCH_ARENA_TEST_TEARDOWN;
}

// # only starts a comment at the start of a word
void lex_comment_mid_word_test()
{
    SCRATCH_ARENA_TEST_SETUP;

    Lexemes lexemes = {0};
    lex(Str_Lit("echo a#b"), &lexemes, &scratch_arena);
    eassert(lexemes.count == 2);
    eassert(!strcmp(lexemes.strs[1].value, "a#b"));

    SCRATCH_ARENA_TEST_TEARDOWN;
}

// # inside quotes isn't a comment
void lex_comment_in_quotes_test()
{
    // # inside quotes isn't a comment, quotes stay in the word
    lex_expect("echo \"a # b\" 'c # d'", {T_CONST, "echo"}, {T_WORD, "\"a # b\""}, {T_WORD, "'c # d'"});
}

// a comment ends at a newline
void lex_comment_ends_at_newline_test()
{
    lex_expect("echo a # comment\necho b", {T_CONST, "echo"}, {T_CONST, "a"}, {T_NEWLINE, "\n"}, {T_CONST, "echo"},
               {T_CONST, "b"});
}

void lex_ls_test()
{
    SCRATCH_ARENA_TEST_SETUP;

    Lexemes lexemes = {0};
    lex(LS, &lexemes, &scratch_arena);

    eassert(lexemes.count == 1);

    eassert(lexemes.strs[0].value);
    eassert(!memcmp(lexemes.strs[0].value, LS.value, LS.length));
    eassert(lexemes.ops[0] == T_CONST);
    eassert(lexemes.strs[0].length == LS.length);

    eassert(!lexemes.strs[1].value);

    SCRATCH_ARENA_TEST_TEARDOWN;
}

void lex_ls_dash_l_test()
{
    SCRATCH_ARENA_TEST_SETUP;

    auto line = Str_Lit("ls -l");

    Lexemes lexemes = {0};
    lex(line, &lexemes, &scratch_arena);

    eassert(lexemes.count == 2);

    eassert(!memcmp(lexemes.strs[0].value, LS.value, LS.length - 1));
    eassert(lexemes.ops[0] == T_CONST);
    eassert(lexemes.strs[0].length == LS.length);

    eassert(!memcmp(lexemes.strs[1].value, "-l", 3));
    eassert(lexemes.ops[1] == T_CONST);
    eassert(lexemes.strs[1].length == 3);

    eassert(!lexemes.strs[2].value);

    SCRATCH_ARENA_TEST_TEARDOWN;
}

void lex_double_dash_test()
{
    SCRATCH_ARENA_TEST_SETUP;

    auto line = Str_Lit("git commit --amend -m message");

    Lexemes lexemes = {0};
    lex(line, &lexemes, &scratch_arena);

    eassert(lexemes.count == 5);
    size_t p = 0;

    auto git = Str_Lit("git");
    eassert(!memcmp(lexemes.strs[p].value, git.value, git.length - 1));
    eassert(lexemes.ops[p] == T_CONST);
    eassert(lexemes.strs[p++].length == git.length);

    auto commit = Str_Lit("commit");
    eassert(!memcmp(lexemes.strs[p].value, commit.value, commit.length - 1));
    eassert(lexemes.ops[p] == T_CONST);
    eassert(lexemes.strs[p++].length == commit.length);

    auto amend = Str_Lit("--amend");
    eassert(!memcmp(lexemes.strs[p].value, amend.value, amend.length - 1));
    eassert(lexemes.ops[p] == T_CONST);
    eassert(lexemes.strs[p++].length == amend.length);

    auto dash_m = Str_Lit("-m");
    eassert(!memcmp(lexemes.strs[p].value, dash_m.value, dash_m.length - 1));
    eassert(lexemes.ops[p] == T_CONST);
    eassert(lexemes.strs[p++].length == dash_m.length);

    auto msg = Str_Lit("message");
    eassert(!memcmp(lexemes.strs[p].value, msg.value, msg.length - 1));
    eassert(lexemes.ops[p] == T_CONST);
    eassert(lexemes.strs[p++].length == msg.length);

    eassert(!lexemes.strs[p].value);

    SCRATCH_ARENA_TEST_TEARDOWN;
}

void lex_pipe_test()
{
    SCRATCH_ARENA_TEST_SETUP;

    auto line = Str_Lit("ls | sort");

    Lexemes lexemes = {0};
    lex(line, &lexemes, &scratch_arena);

    eassert(lexemes.count == 3);

    eassert(memcmp(lexemes.strs[0].value, "ls", 3) == 0);
    eassert(lexemes.ops[0] == T_CONST);
    eassert(lexemes.strs[0].length == 3);

    eassert(memcmp(lexemes.strs[1].value, "|", 2) == 0);
    eassert(lexemes.ops[1] == T_PIPE);
    eassert(lexemes.strs[1].length == 2);

    eassert(memcmp(lexemes.strs[2].value, "sort", 5) == 0);
    eassert(lexemes.ops[2] == T_CONST);
    eassert(lexemes.strs[2].length == 5);

    eassert(!lexemes.strs[3].value);

    SCRATCH_ARENA_TEST_TEARDOWN;
}

void lex_multiple_pipes_test()
{
    SCRATCH_ARENA_TEST_SETUP;

    auto line = Str_Lit("ls | sort | table");

    Lexemes lexemes = {0};
    lex(line, &lexemes, &scratch_arena);

    eassert(lexemes.count == 5);

    eassert(!memcmp(lexemes.strs[0].value, "ls", 3));
    eassert(lexemes.ops[0] == T_CONST);
    eassert(lexemes.strs[0].length == 3);

    eassert(!memcmp(lexemes.strs[1].value, "|", 2));
    eassert(lexemes.ops[1] == T_PIPE);
    eassert(lexemes.strs[1].length == 2);

    eassert(!memcmp(lexemes.strs[2].value, "sort", 5));
    eassert(lexemes.ops[2] == T_CONST);
    eassert(lexemes.strs[2].length == 5);

    eassert(!memcmp(lexemes.strs[3].value, "|", 2));
    eassert(lexemes.ops[3] == T_PIPE);
    eassert(lexemes.strs[3].length == 2);

    eassert(!memcmp(lexemes.strs[4].value, "table", 6));
    eassert(lexemes.ops[4] == T_CONST);
    eassert(lexemes.strs[4].length == 6);

    eassert(!lexemes.strs[5].value);

    SCRATCH_ARENA_TEST_TEARDOWN;
}

void lex_multiple_pipes_multiple_args_test()
{
    SCRATCH_ARENA_TEST_SETUP;

    auto line = Str_Lit("ls | sort | head -1 | wc -c");

    Lexemes lexemes = {0};
    lex(line, &lexemes, &scratch_arena);

    eassert(lexemes.count == 9);

    eassert(!memcmp(lexemes.strs[0].value, "ls", 2));
    eassert(lexemes.ops[0] == T_CONST);
    eassert(lexemes.strs[0].length == 3);

    eassert(memcmp(lexemes.strs[1].value, "|", 2) == 0);
    eassert(lexemes.ops[1] == T_PIPE);
    eassert(lexemes.strs[1].length == 2);

    eassert(!memcmp(lexemes.strs[2].value, "sort", 4));
    eassert(lexemes.ops[2] == T_CONST);
    eassert(lexemes.strs[2].length == 5);

    eassert(!memcmp(lexemes.strs[3].value, "|", 2));
    eassert(lexemes.ops[3] == T_PIPE);
    eassert(lexemes.strs[3].length == 2);

    eassert(!memcmp(lexemes.strs[4].value, "head", 4));
    eassert(lexemes.ops[4] == T_CONST);
    eassert(lexemes.strs[4].length == 5);

    eassert(!memcmp(lexemes.strs[5].value, "-1", 2));
    eassert(lexemes.ops[5] == T_NUM);
    eassert(lexemes.strs[5].length == 3);

    eassert(!memcmp(lexemes.strs[6].value, "|", 2));
    eassert(lexemes.ops[6] == T_PIPE);
    eassert(lexemes.strs[6].length == 2);

    eassert(!memcmp(lexemes.strs[7].value, "wc", 2));
    eassert(lexemes.ops[7] == T_CONST);
    eassert(lexemes.strs[7].length == 3);

    eassert(!memcmp(lexemes.strs[8].value, "-c", 2));
    eassert(lexemes.ops[8] == T_CONST);
    eassert(lexemes.strs[8].length == 3);

    eassert(!lexemes.strs[9].value);

    SCRATCH_ARENA_TEST_TEARDOWN;
}

void lex_background_job_test()
{
    SCRATCH_ARENA_TEST_SETUP;

    auto line = Str_Lit("longrunningprogram &");

    Lexemes lexemes = {0};
    lex(line, &lexemes, &scratch_arena);

    eassert(lexemes.count == 2);

    eassert(!memcmp(lexemes.strs[0].value, "longrunningprogram", 19));
    eassert(lexemes.ops[0] == T_CONST);
    eassert(lexemes.strs[0].length == 19);

    eassert(!memcmp(lexemes.strs[1].value, "&", 2));
    eassert(lexemes.ops[1] == T_AMP);
    eassert(lexemes.strs[1].length == 2);

    eassert(!lexemes.strs[2].value);

    SCRATCH_ARENA_TEST_TEARDOWN;
}

void lex_output_redirection_test()
{
    SCRATCH_ARENA_TEST_SETUP;

    auto line = Str_Lit("ls > text.txt");

    Lexemes lexemes = {0};
    lex(line, &lexemes, &scratch_arena);

    eassert(lexemes.count == 3);

    eassert(!memcmp(lexemes.strs[0].value, "ls", 3));
    eassert(lexemes.ops[0] == T_CONST);
    eassert(lexemes.strs[0].length == 3);

    eassert(!memcmp(lexemes.strs[1].value, ">", 2));
    eassert(lexemes.ops[1] == T_GT);
    eassert(lexemes.strs[1].length == 2);

    eassert(!memcmp(lexemes.strs[2].value, "text.txt", 9));
    eassert(lexemes.ops[2] == T_CONST);
    eassert(lexemes.strs[2].length == 9);

    eassert(!lexemes.strs[3].value);

    SCRATCH_ARENA_TEST_TEARDOWN;
}

void lex_output_redirection_append_test()
{
    lex_expect("ls >> text.txt", {T_CONST, "ls"}, {T_DGREAT, ">>"}, {T_CONST, "text.txt"});
}

void lex_input_redirection_test()
{
    SCRATCH_ARENA_TEST_SETUP;

    auto line = Str_Lit("t.txt < sort");

    Lexemes lexemes = {0};
    lex(line, &lexemes, &scratch_arena);

    eassert(lexemes.count == 3);

    eassert(!memcmp(lexemes.strs[0].value, "t.txt", 6));
    eassert(lexemes.ops[0] == T_CONST);
    eassert(lexemes.strs[0].length == 6);

    eassert(!memcmp(lexemes.strs[1].value, "<", 1));
    eassert(lexemes.ops[1] == T_LT);
    eassert(lexemes.strs[1].length == 2);

    eassert(!memcmp(lexemes.strs[2].value, "sort", 5));
    eassert(lexemes.ops[2] == T_CONST);
    eassert(lexemes.strs[2].length == 5);

    eassert(!lexemes.strs[3].value);

    SCRATCH_ARENA_TEST_TEARDOWN;
}

void lex_stderr_redirection_test()
{
    // digits right before > are the file descriptor
    lex_expect("ls 2> t.txt", {T_CONST, "ls"}, {T_IO_NUMBER, "2"}, {T_GT, ">"}, {T_CONST, "t.txt"});
}

void lex_stdout_and_stderr_redirection_test()
{
    lex_expect("ls &> text.txt", {T_CONST, "ls"}, {T_ANDGREAT, "&>"}, {T_CONST, "text.txt"});
}

void lex_stdout_and_stderr_redirection_append_test()
{
    lex_expect("ls &>> text.txt", {T_CONST, "ls"}, {T_ANDDGREAT, "&>>"}, {T_CONST, "text.txt"});
}

void lex_assignment_test()
{
    lex_expect("STR=\"Hello\"", {T_ASSIGNMENT, "STR=\"Hello\""});
}

void lex_assignment_spaces_test()
{
    lex_expect("STR=\"ls -a\"", {T_ASSIGNMENT, "STR=\"ls -a\""});
}

void lex_variable_test()
{
    lex_expect("echo $STR", {T_CONST, "echo"}, {T_WORD, "$STR"});
}

void lex_variable_and_test()
{
    lex_expect("STR=hello && echo $STR", {T_ASSIGNMENT, "STR=hello"}, {T_AND_IF, "&&"}, {T_CONST, "echo"},
               {T_WORD, "$STR"});
}

void lex_double_quotes_test()
{
    lex_expect("echo \"hello\"", {T_CONST, "echo"}, {T_WORD, "\"hello\""});
}

void lex_single_quotes_test()
{
    lex_expect("echo 'hello'", {T_CONST, "echo"}, {T_WORD, "'hello'"});
}

void lex_backtick_quotes_test()
{
    lex_expect("echo `hello`", {T_CONST, "echo"}, {T_WORD, "`hello`"});
}

void lex_home_test()
{
    lex_expect("ls ~", {T_CONST, "ls"}, {T_WORD, "~"});
}

void lex_home_at_start_test()
{
    lex_expect("ls ~/tmp", {T_CONST, "ls"}, {T_WORD, "~/tmp"});
}

void lex_glob_star_test()
{
    lex_expect("ls *.md", {T_CONST, "ls"}, {T_WORD, "*.md"});
}

void lex_glob_star_middle_test()
{
    lex_expect("ls src/*.c", {T_CONST, "ls"}, {T_WORD, "src/*.c"});
}

void lex_glob_question_test()
{
    lex_expect("ls ?.md", {T_CONST, "ls"}, {T_WORD, "?.md"});
}

void lex_glob_star_shouldnt_crash()
{
    SCRATCH_ARENA_TEST_SETUP;

    // found from fuzzer crashing inputs
    auto line = Str_Lit("* * * * * * * * * * * * * * * * * *");

    Lexemes lexemes = {0};
    lex(line, &lexemes, &scratch_arena);

    eassert(lexemes.count == 18);
    for (size_t i = 0; i < lexemes.count; ++i) {
        eassert(lexemes.strs[i].value[0] == '*');
        eassert(lexemes.strs[i].length == 2);
    }

    SCRATCH_ARENA_TEST_TEARDOWN;
}

void lex_tilde_home_shouldnt_crash()
{
    SCRATCH_ARENA_TEST_SETUP;

    // found from fuzzer crashing inputs
    auto line =
        Str_Lit("~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~?~");

    Lexemes lexemes = {0};
    lex(line, &lexemes, &scratch_arena);

    eassert(lexemes.count > 0);

    SCRATCH_ARENA_TEST_TEARDOWN;
}

void lex_glob_question_and_tilde_home_shouldnt_crash()
{
    SCRATCH_ARENA_TEST_SETUP;

    // found from fuzzer crashing inputs
    auto line = Str_Lit("??~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~"
                 "~~~~?~>w?");

    Lexemes lexemes = {0};
    lex(line, &lexemes, &scratch_arena);

    eassert(lexemes.count > 1);

    SCRATCH_ARENA_TEST_TEARDOWN;
}

void lex_bool_test()
{
    lex_expect("false && true || false", {T_FALSE, "false"}, {T_AND_IF, "&&"}, {T_TRUE, "true"},
               {T_OR_IF, "||"}, {T_FALSE, "false"});
}

void lex_if_test()
{
    lex_expect("if [ 1 -eq 1 ]; then echo 'hi'; fi", {T_IF, "if"}, {T_WORD, "["}, {T_NUM, "1"}, {T_EQ_A, "-eq"},
               {T_NUM, "1"}, {T_CONST, "]"}, {T_SEMIC, ";"}, {T_THEN, "then"}, {T_CONST, "echo"}, {T_WORD, "'hi'"},
               {T_SEMIC, ";"}, {T_FI, "fi"});
}

void lex_if_else_test()
{
    lex_expect("if [ 1 -eq 1 ]; then echo 'hi'; else echo hello; fi", {T_IF, "if"}, {T_WORD, "["}, {T_NUM, "1"},
               {T_EQ_A, "-eq"}, {T_NUM, "1"}, {T_CONST, "]"}, {T_SEMIC, ";"}, {T_THEN, "then"}, {T_CONST, "echo"},
               {T_WORD, "'hi'"}, {T_SEMIC, ";"}, {T_ELSE, "else"}, {T_CONST, "echo"}, {T_CONST, "hello"},
               {T_SEMIC, ";"}, {T_FI, "fi"});
}

void lex_if_elif_elif_else_test()
{
    lex_expect("if [ 1 -eq 1 ]; then echo 'hi'; elif [ 1 -eq 2 ]; then echo hey; elif [ 2 -lt 1 ]; then echo hiya; else "
               "echo hello; fi",
               {T_IF, "if"}, {T_WORD, "["}, {T_NUM, "1"}, {T_EQ_A, "-eq"}, {T_NUM, "1"}, {T_CONST, "]"},
               {T_SEMIC, ";"}, {T_THEN, "then"}, {T_CONST, "echo"}, {T_WORD, "'hi'"}, {T_SEMIC, ";"},
               {T_ELIF, "elif"}, {T_WORD, "["}, {T_NUM, "1"}, {T_EQ_A, "-eq"}, {T_NUM, "2"}, {T_CONST, "]"},
               {T_SEMIC, ";"}, {T_THEN, "then"}, {T_CONST, "echo"}, {T_CONST, "hey"}, {T_SEMIC, ";"},
               {T_ELIF, "elif"}, {T_WORD, "["}, {T_NUM, "2"}, {T_LT_A, "-lt"}, {T_NUM, "1"}, {T_CONST, "]"},
               {T_SEMIC, ";"}, {T_THEN, "then"}, {T_CONST, "echo"}, {T_CONST, "hiya"}, {T_SEMIC, ";"},
               {T_ELSE, "else"}, {T_CONST, "echo"}, {T_CONST, "hello"}, {T_SEMIC, ";"}, {T_FI, "fi"});
}

void lex_comment_test()
{
    lex_expect("echo \"hello\" # this is a comment", {T_CONST, "echo"}, {T_WORD, "\"hello\""});
}

void lex_math_operators_test()
{
    // $(( )) is part of the word, expanded when the command runs
    lex_expect("echo $(( 1 + 1 - 1 * 1 / 1 % 1 ** 1 )) x", {T_CONST, "echo"},
               {T_WORD, "$(( 1 + 1 - 1 * 1 / 1 % 1 ** 1 ))"}, {T_CONST, "x"});
}

void lex_var_increment_test()
{
    lex_expect("count=$((count + 1))", {T_ASSIGNMENT, "count=$((count + 1))"});
}

void lex_while_test()
{
    lex_expect("count=1\nwhile [ $count -lt 3 ]; do echo $count; count=$((count + 1)); done", {T_ASSIGNMENT, "count=1"},
               {T_NEWLINE, "\n"}, {T_WHILE, "while"}, {T_WORD, "["}, {T_WORD, "$count"}, {T_LT_A, "-lt"}, {T_NUM, "3"},
               {T_CONST, "]"}, {T_SEMIC, ";"}, {T_DO, "do"}, {T_CONST, "echo"}, {T_WORD, "$count"}, {T_SEMIC, ";"},
               {T_ASSIGNMENT, "count=$((count + 1))"}, {T_SEMIC, ";"}, {T_DONE, "done"});
}

void lex_for_test()
{
    // (( )) is one lexeme, the expression between the parentheses
    lex_expect("for ((i = 1; i <= 5; i++)); do echo $i; done", {T_FOR, "for"}, {T_ARITH, "i = 1; i <= 5; i++"},
               {T_SEMIC, ";"}, {T_DO, "do"}, {T_CONST, "echo"}, {T_WORD, "$i"}, {T_SEMIC, ";"}, {T_DONE, "done"});
}

void lex_for_ending_semic_test()
{
    // done without a ; before it is an argument, like other shells
    lex_expect("for ((i = 1; i <= 5; i++)); do echo $i done", {T_FOR, "for"}, {T_ARITH, "i = 1; i <= 5; i++"},
               {T_SEMIC, ";"}, {T_DO, "do"}, {T_CONST, "echo"}, {T_WORD, "$i"}, {T_CONST, "done"});
}

void lex_for_decrement_test()
{
    // do right after )) is still a reserved word
    lex_expect("for ((i = 5; i > 0; i--)) do echo $i; done", {T_FOR, "for"}, {T_ARITH, "i = 5; i > 0; i--"},
               {T_DO, "do"}, {T_CONST, "echo"}, {T_WORD, "$i"}, {T_SEMIC, ";"}, {T_DONE, "done"});
}

void lex_arith_command_test()
{
    lex_expect("((x = (1 + 2) * 3)); echo $x", {T_ARITH, "x = (1 + 2) * 3"}, {T_SEMIC, ";"}, {T_CONST, "echo"},
               {T_WORD, "$x"});
}

void lex_arith_condition_test()
{
    lex_expect("if ((x > 1)); then echo y; fi", {T_IF, "if"}, {T_ARITH, "x > 1"}, {T_SEMIC, ";"}, {T_THEN, "then"},
               {T_CONST, "echo"}, {T_CONST, "y"}, {T_SEMIC, ";"}, {T_FI, "fi"});
}

void lex_arith_quoted_paren_test()
{
    // a ) in quotes doesn't end it
    lex_expect("((x = \")\" ))", {T_ARITH, "x = \")\" "});
}

void lex_ansi_quote_test()
{
    // \' doesn't end $'...', it's one word
    lex_expect("echo $'a\\'b c' d", {T_CONST, "echo"}, {T_WORD, "$'a\\'b c'"}, {T_CONST, "d"});
}

void lex_ansi_quote_in_double_quotes_test()
{
    // in double quotes $' is just a $ and a '
    lex_expect("echo \"$'\" x", {T_CONST, "echo"}, {T_WORD, "\"$'\""}, {T_CONST, "x"});
}

void lex_tilde_after_equals_test()
{
    // a ~ after = or : makes the word expand
    lex_expect("echo a=~/x", {T_CONST, "echo"}, {T_WORD, "a=~/x"});
}

void lex_for_each_test()
{
    lex_expect("for fruit in apple banana orange; do echo $fruit; done", {T_FOR, "for"}, {T_CONST, "fruit"},
               {T_IN, "in"}, {T_CONST, "apple"}, {T_CONST, "banana"}, {T_CONST, "orange"}, {T_SEMIC, ";"},
               {T_DO, "do"}, {T_CONST, "echo"}, {T_WORD, "$fruit"}, {T_SEMIC, ";"}, {T_DONE, "done"});
}

void lex_for_each_expansion_test()
{
    lex_expect("for file in src/*.c; do echo $file; done", {T_FOR, "for"}, {T_CONST, "file"}, {T_IN, "in"},
               {T_WORD, "src/*.c"}, {T_SEMIC, ";"}, {T_DO, "do"}, {T_CONST, "echo"}, {T_WORD, "$file"},
               {T_SEMIC, ";"}, {T_DONE, "done"});
}

void lex_operators_test()
{
    lex_expect("a 2>&1 <> f >| g <&- 3<<< w", {T_CONST, "a"}, {T_IO_NUMBER, "2"}, {T_GREATAND, ">&"}, {T_NUM, "1"},
               {T_LESSGREAT, "<>"}, {T_CONST, "f"}, {T_CLOBBER, ">|"}, {T_CONST, "g"}, {T_LESSAND, "<&"},
               {T_CONST, "-"}, {T_IO_NUMBER, "3"}, {T_TLESS, "<<<"}, {T_CONST, "w"});
}

void lex_named_descriptor_test()
{
    lex_expect("a {fd}>f {b}<&- |& c {d} >g", {T_CONST, "a"}, {T_IO_NAME, "{fd}"}, {T_GT, ">"}, {T_CONST, "f"},
               {T_IO_NAME, "{b}"}, {T_LESSAND, "<&"}, {T_CONST, "-"}, {T_PIPE_AND, "|&"}, {T_CONST, "c"},
               {T_CONST, "{d}"}, {T_GT, ">"}, {T_CONST, "g"});
}

void lex_case_test()
{
    lex_expect("case x in a) b;; esac", {T_CONST, "case"}, {T_CONST, "x"}, {T_CONST, "in"}, {T_CONST, "a"},
               {T_C_PARAN, ")"}, {T_CONST, "b"}, {T_DSEMI, ";;"}, {T_CONST, "esac"});
}

void lex_heredoc_test()
{
    SCRATCH_ARENA_TEST_SETUP;

    Lexemes lexemes = {0};
    lex(Str_Lit("cat <<EOF; cat <<-'E2'\nline $x\nEOF\n\tkept\n\tE2\necho after"), &lexemes, &scratch_arena);
    eassert(lexemes.heredocs_count == 2);
    eassert(!strcmp(lexemes.heredocs[0].body.value, "line $x\n"));
    eassert(!lexemes.heredocs[0].quoted);
    eassert(!strcmp(lexemes.heredocs[1].body.value, "kept\n")); // <<- removes leading tabs
    eassert(lexemes.heredocs[1].quoted);
    eassert(!lexemes.heredoc_eof);
    // the body isn't lexed: the next lexemes are after the delimiter line
    eassert(!strcmp(lexemes.strs[lexemes.count - 2].value, "echo"));
    eassert(!strcmp(lexemes.strs[lexemes.count - 1].value, "after"));

    SCRATCH_ARENA_TEST_TEARDOWN;
}

void lex_incomplete_test()
{
    SCRATCH_ARENA_TEST_SETUP;

    Lexemes lexemes = {0};
    lex(Str_Lit("echo \"open"), &lexemes, &scratch_arena);
    eassert(lexemes.incomplete);
    lex(Str_Lit("echo $(ls"), &lexemes, &scratch_arena);
    eassert(lexemes.incomplete);
    lex(Str_Lit("echo a \\\n"), &lexemes, &scratch_arena);
    eassert(lexemes.incomplete);
    lex(Str_Lit("cat <<EOF\nno end"), &lexemes, &scratch_arena);
    eassert(lexemes.heredoc_eof);
    lex(Str_Lit("echo 'done'"), &lexemes, &scratch_arena);
    eassert(!lexemes.incomplete);

    SCRATCH_ARENA_TEST_TEARDOWN;
}

void lex_array_assignment_test()
{
    // the list is part of the word, also over several lines
    lex_expect("a=(x \"y z\" w) b[1]=q c+=(1\n2) local d=(e)", {T_ASSIGNMENT, "a=(x \"y z\" w)"},
               {T_ASSIGNMENT, "b[1]=q"}, {T_ASSIGNMENT, "c+=(1\n2)"}, {T_CONST, "local"}, {T_WORD, "d=(e)"});
}

void lex_process_substitution_test()
{
    // <(cmd) and >(cmd) are part of a word, not redirections
    lex_expect("diff <(ls a) x>(cat) < f", {T_CONST, "diff"}, {T_WORD, "<(ls a)"}, {T_WORD, "x>(cat)"}, {T_LT, "<"},
               {T_CONST, "f"});
}

void lex_regex_word_test()
{
    // after =~ in [[ ]], ( ) and | belong to the regex
    lex_expect("[[ x =~ ^(a|b)+$ ]]", {T_WORD, "[["}, {T_CONST, "x"}, {T_WORD, "=~"}, {T_WORD, "^(a|b)+$"},
               {T_CONST, "]]"});
}

// forward declaration: implementation put at the end because it messes with clangd lsp
void lex_word_quotes_joined_test()
{
    // a word is everything up to an unquoted blank or operator: a"b c"'d'$e is one word
    lex_expect("echo a\"b c\"'d'$e f", {T_CONST, "echo"}, {T_WORD, "a\"b c\"'d'$e"}, {T_CONST, "f"});
}

void lex_word_operators_in_quotes_test()
{
    lex_expect("echo 'a;b' \"c|d\" e\\&f", {T_CONST, "echo"}, {T_WORD, "'a;b'"}, {T_WORD, "\"c|d\""},
               {T_WORD, "e\\&f"});
}

void lex_word_command_substitution_test()
{
    // $( ) is part of the word, with its blanks, operators and quotes
    lex_expect("echo $(ls -a | wc -l; echo \")\")x y", {T_CONST, "echo"}, {T_WORD, "$(ls -a | wc -l; echo \")\")x"},
               {T_CONST, "y"});
}

void lex_word_braces_test()
{
    lex_expect("echo ${X:-a b} \"${Y}\"", {T_CONST, "echo"}, {T_WORD, "${X:-a b}"}, {T_WORD, "\"${Y}\""});
}

void lex_word_unterminated_quote_test()
{
    lex_expect("echo 'abc", {T_CONST, "echo"}, {T_WORD, "'abc"});
}

void lex_word_empty_quotes_test()
{
    lex_expect("echo '' \"\"", {T_CONST, "echo"}, {T_WORD, "''"}, {T_WORD, "\"\""});
}

void lex_keyword_not_in_command_position_test()
{
    // reserved words are only reserved where a command starts
    lex_expect("echo if then fi do done in", {T_CONST, "echo"}, {T_CONST, "if"}, {T_CONST, "then"}, {T_CONST, "fi"},
               {T_CONST, "do"}, {T_CONST, "done"}, {T_CONST, "in"});
}

void lex_assignment_not_in_command_position_test()
{
    lex_expect("echo x=1 a=b", {T_CONST, "echo"}, {T_CONST, "x=1"}, {T_CONST, "a=b"});
}

void lex_assignment_prefix_test()
{
    // assignments keep command position: X=1 Y=2 cmd
    lex_expect("X=1 Y=\"a b\" env if", {T_ASSIGNMENT, "X=1"}, {T_ASSIGNMENT, "Y=\"a b\""}, {T_CONST, "env"},
               {T_CONST, "if"});
}

void lex_not_assignment_test()
{
    // not a valid name before the =
    lex_expect("1X=2 a-b=c =x", {T_CONST, "1X=2"}, {T_CONST, "a-b=c"}, {T_CONST, "=x"});
}

void lex_double_brackets_test()
{
    lex_expect("[[ $X -eq 1 ]]", {T_WORD, "[["}, {T_WORD, "$X"}, {T_EQ_A, "-eq"}, {T_NUM, "1"},
               {T_CONST, "]]"});
}

void lex_bracket_pattern_test()
{
    lex_expect("ls [ab].txt", {T_CONST, "ls"}, {T_WORD, "[ab].txt"});
}

void lex_arithmetic_operators_outside_parens_test()
{
    // outside (( )) these are ordinary words
    lex_expect("echo + - / % =", {T_CONST, "echo"}, {T_CONST, "+"}, {T_CONST, "-"}, {T_CONST, "/"}, {T_CONST, "%"},
               {T_CONST, "="});
}

void lex_backslash_test()
{
    lex_expect("echo a\\ b \\$X", {T_CONST, "echo"}, {T_WORD, "a\\ b"}, {T_WORD, "\\$X"});
}

void lex_tilde_not_at_start_test()
{
    lex_expect("echo a~b", {T_CONST, "echo"}, {T_CONST, "a~b"});
}

void lex_bad_input_shouldnt_crash();

void lexer_tests()
{
    // etest_init(true);
    etest_start();

    etest_run(lex_many_tokens_test);
    etest_run(lex_many_operators_test);
    etest_run(lex_too_long_test);
    etest_run(lex_comment_operators_test);
    etest_run(lex_comment_mid_word_test);
    etest_run(lex_comment_in_quotes_test);
    etest_run(lex_comment_ends_at_newline_test);
    etest_run(lex_ls_test);
    etest_run(lex_ls_dash_l_test);
    etest_run(lex_double_dash_test);
    etest_run(lex_pipe_test);
    etest_run(lex_multiple_pipes_test);
    etest_run(lex_multiple_pipes_multiple_args_test);
    etest_run(lex_background_job_test);
    etest_run(lex_output_redirection_test);
    etest_run(lex_double_quotes_test);
    etest_run(lex_single_quotes_test);
    etest_run(lex_backtick_quotes_test);

    etest_run(lex_output_redirection_append_test);
    etest_run(lex_input_redirection_test);
    etest_run(lex_stderr_redirection_test);
    etest_run(lex_stdout_and_stderr_redirection_test);
    etest_run(lex_stdout_and_stderr_redirection_append_test);

    etest_run(lex_assignment_test);
    etest_run(lex_assignment_spaces_test);
    etest_run(lex_variable_test);
    etest_run(lex_variable_and_test);

    etest_run(lex_home_test);
    etest_run(lex_home_at_start_test);
    etest_run(lex_glob_star_test);
    etest_run(lex_glob_star_middle_test);
    etest_run(lex_glob_question_test);

    etest_run(lex_glob_star_shouldnt_crash);
    etest_run(lex_tilde_home_shouldnt_crash);
    etest_run(lex_glob_question_and_tilde_home_shouldnt_crash);
    etest_run(lex_bad_input_shouldnt_crash);

    etest_run(lex_bool_test);

    etest_run(lex_if_test);
    etest_run(lex_if_else_test);
    etest_run(lex_if_elif_elif_else_test);
    etest_run(lex_comment_test);

    etest_run(lex_math_operators_test);
    etest_run(lex_var_increment_test);

    etest_run(lex_while_test);
    etest_run(lex_operators_test);
    etest_run(lex_named_descriptor_test);
    etest_run(lex_case_test);
    etest_run(lex_heredoc_test);
    etest_run(lex_incomplete_test);
    etest_run(lex_array_assignment_test);
    etest_run(lex_regex_word_test);
    etest_run(lex_process_substitution_test);
    etest_run(lex_for_test);
    etest_run(lex_for_ending_semic_test);
    etest_run(lex_for_decrement_test);
    etest_run(lex_arith_command_test);
    etest_run(lex_arith_condition_test);
    etest_run(lex_arith_quoted_paren_test);
    etest_run(lex_ansi_quote_test);
    etest_run(lex_ansi_quote_in_double_quotes_test);
    etest_run(lex_tilde_after_equals_test);
    etest_run(lex_for_each_test);
    etest_run(lex_for_each_expansion_test);

    etest_run(lex_word_quotes_joined_test);
    etest_run(lex_word_operators_in_quotes_test);
    etest_run(lex_word_command_substitution_test);
    etest_run(lex_word_braces_test);
    etest_run(lex_word_unterminated_quote_test);
    etest_run(lex_word_empty_quotes_test);
    etest_run(lex_keyword_not_in_command_position_test);
    etest_run(lex_assignment_not_in_command_position_test);
    etest_run(lex_assignment_prefix_test);
    etest_run(lex_not_assignment_test);
    etest_run(lex_double_brackets_test);
    etest_run(lex_bracket_pattern_test);
    etest_run(lex_arithmetic_operators_outside_parens_test);
    etest_run(lex_backslash_test);
    etest_run(lex_tilde_not_at_start_test);

    etest_finish();
}

#ifndef TEST_ALL
int main()
{
    lexer_tests();

    return EXIT_SUCCESS;
}
#endif /* ifndef TEST_ALL */

// put at the end because line messes with clangd lsp
void lex_bad_input_shouldnt_crash()
{
    SCRATCH_ARENA_TEST_SETUP;

    auto line = Str_Lit("~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~C~~~~~~~~~~~~~k~"
                 "~~~~>ÿÿ> >ÿ>\
w\
>ÿ> >ÿ> \
> >");

    Lexemes lexemes = {0};
    lex(line, &lexemes, &scratch_arena);

    // not crashing is a test pass
    (void)lexemes;

    SCRATCH_ARENA_TEST_TEARDOWN;
}
