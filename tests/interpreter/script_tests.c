#include <stdlib.h>
#include <string.h>

#include "../etest.h"
#include "../../src/interpreter/script.h"
#include "../lib/arena_test_helper.h"

// the commands script_next returns for source, in order
static bool script_expect(const char* source, const char** expected, size_t expected_count, Arena* scratch)
{
    Script script = script_init((Str){.value = (char*)source, .length = strlen(source)});
    Str cmd;
    size_t i = 0;
    while (script_next(&script, &cmd, scratch)) {
        if (i >= expected_count) {
            printf("unexpected extra command: '%s'\n", cmd.value);
            return false;
        }
        if (strcmp(cmd.value, expected[i]) || cmd.length != strlen(expected[i]) + 1) {
            printf("command %zu: expected '%s', got '%s'\n", i, expected[i], cmd.value);
            return false;
        }
        if (script.unterminated) {
            printf("command %zu unexpectedly unterminated: '%s'\n", i, cmd.value);
            return false;
        }
        ++i;
    }
    if (i != expected_count) {
        printf("expected %zu commands, got %zu\n", expected_count, i);
        return false;
    }
    return true;
}

#define script_tester(source, ...)                                                                                     \
    SCRATCH_ARENA_TEST_SETUP;                                                                                          \
    const char* expected[] = {__VA_ARGS__};                                                                            \
    eassert(script_expect(source, expected, sizeof(expected) / sizeof(expected[0]), &scratch_arena));                  \
    SCRATCH_ARENA_TEST_TEARDOWN;

void script_lines_test()
{
    script_tester("echo a\necho b\n", "echo a", "echo b");
}

void script_no_trailing_newline_test()
{
    script_tester("echo a\necho b", "echo a", "echo b");
}

void script_crlf_test()
{
    script_tester("echo a\r\necho b\r\n", "echo a", "echo b");
}

void script_empty_and_comment_lines_test()
{
    script_tester("#!/bin/ncsh\n\n# comment\n   \necho a # trailing\n\t# indented comment\n", "echo a # trailing");
}

void script_only_comments_test()
{
    SCRATCH_ARENA_TEST_SETUP;
    const char* source = "# nothing\n\n";
    Script script = script_init((Str){.value = (char*)source, .length = strlen(source)});
    Str cmd;
    eassert(!script_next(&script, &cmd, &scratch_arena));
    SCRATCH_ARENA_TEST_TEARDOWN;
}

void script_if_test()
{
    script_tester("if [ 1 -eq 1 ]; then\n    echo a\nfi\necho b\n", "if [ 1 -eq 1 ]; then\n    echo a\nfi", "echo b");
}

void script_if_else_test()
{
    script_tester("if [ 1 -eq 2 ]; then\n  echo a\nelse\n  echo b\nfi",
                  "if [ 1 -eq 2 ]; then\n  echo a\nelse\n  echo b\nfi");
}

void script_if_comments_test()
{
    script_tester("if [ 1 -eq 1 ]; then # why\n  # explain\n  echo a # what\nfi # done",
                  "if [ 1 -eq 1 ]; then # why\n  # explain\n  echo a # what\nfi # done");
}

void script_for_do_own_line_test()
{
    script_tester("for i in 1 2\ndo\n  echo $i\ndone", "for i in 1 2\ndo\n  echo $i\ndone");
}

void script_while_test()
{
    script_tester("while [ 1 -eq 2 ]; do\n  echo a\n  echo b\ndone", "while [ 1 -eq 2 ]; do\n  echo a\n  echo b\ndone");
}

void script_nested_test()
{
    script_tester("for i in 1; do\n  if [ 1 -eq 1 ]; then\n    echo $i\n  fi\ndone\necho after",
                  "for i in 1; do\n  if [ 1 -eq 1 ]; then\n    echo $i\n  fi\ndone", "echo after");
}

void script_backslash_test()
{
    // the lines are kept, the lexer removes the backslash and newline
    script_tester("echo a \\\n  b\necho c\\\nd", "echo a \\\n  b", "echo c\\\nd");
}

void script_pipe_continuation_test()
{
    script_tester("ls |\n  wc -l\necho a", "ls |\n  wc -l", "echo a");
}

void script_and_or_continuation_test()
{
    script_tester("true &&\n  echo a ||\n  echo b", "true &&\n  echo a ||\n  echo b");
}

void script_comment_in_quotes_test()
{
    script_tester("echo 'a # b' \"c # d\"", "echo 'a # b' \"c # d\"");
}

void script_comment_mid_word_test()
{
    script_tester("echo a#b", "echo a#b");
}

void script_multiline_quote_test()
{
    script_tester("echo 'a\nb'\necho c", "echo 'a\nb'", "echo c");
}

void script_keywords_not_in_command_position_test()
{
    // arguments named like keywords don't open or close constructs
    script_tester("echo if\necho fi do done\necho 'if'", "echo if", "echo fi do done", "echo 'if'");
}

void script_semicolon_line_end_test()
{
    script_tester("if [ 1 -eq 1 ]; then\n  echo a;\nfi", "if [ 1 -eq 1 ]; then\n  echo a;\nfi");
}

void script_heredoc_test()
{
    // the body belongs to the command, even when it looks like commands
    script_tester("cat <<EOF\nif\nEOF\necho after", "cat <<EOF\nif\nEOF", "echo after");
}

void script_case_test()
{
    script_tester("case $x in\n  a) echo a;;\n  *) echo other;;\nesac\necho b",
                  "case $x in\n  a) echo a;;\n  *) echo other;;\nesac", "echo b");
}

void script_function_test()
{
    script_tester("f() {\n  echo in f\n}\nf", "f() {\n  echo in f\n}", "f");
}

void script_unterminated_test()
{
    SCRATCH_ARENA_TEST_SETUP;
    const char* source = "echo a\nif [ 1 -eq 1 ]; then\n  echo b\n";
    Script script = script_init((Str){.value = (char*)source, .length = strlen(source)});
    Str cmd;
    eassert(script_next(&script, &cmd, &scratch_arena));
    eassert(!script.unterminated);
    eassert(script_next(&script, &cmd, &scratch_arena));
    eassert(script.unterminated);
    eassert(script.cmd_line == 2);
    eassert(!script_next(&script, &cmd, &scratch_arena));
    SCRATCH_ARENA_TEST_TEARDOWN;
}

void script_unterminated_quote_test()
{
    SCRATCH_ARENA_TEST_SETUP;
    const char* source = "echo 'a\n";
    Script script = script_init((Str){.value = (char*)source, .length = strlen(source)});
    Str cmd;
    eassert(script_next(&script, &cmd, &scratch_arena));
    eassert(script.unterminated);
    SCRATCH_ARENA_TEST_TEARDOWN;
}

void script_line_numbers_test()
{
    SCRATCH_ARENA_TEST_SETUP;
    const char* source = "# comment\necho a\n\nif [ 1 -eq 1 ]; then\n  echo b\nfi\necho c\n";
    Script script = script_init((Str){.value = (char*)source, .length = strlen(source)});
    Str cmd;
    eassert(script_next(&script, &cmd, &scratch_arena));
    eassert(script.cmd_line == 2);
    eassert(script_next(&script, &cmd, &scratch_arena));
    eassert(script.cmd_line == 4);
    eassert(script_next(&script, &cmd, &scratch_arena));
    eassert(script.cmd_line == 7);
    SCRATCH_ARENA_TEST_TEARDOWN;
}

void script_tests()
{
    etest_start();

    etest_run(script_lines_test);
    etest_run(script_no_trailing_newline_test);
    etest_run(script_crlf_test);
    etest_run(script_empty_and_comment_lines_test);
    etest_run(script_only_comments_test);
    etest_run(script_if_test);
    etest_run(script_if_else_test);
    etest_run(script_if_comments_test);
    etest_run(script_for_do_own_line_test);
    etest_run(script_while_test);
    etest_run(script_nested_test);
    etest_run(script_backslash_test);
    etest_run(script_pipe_continuation_test);
    etest_run(script_and_or_continuation_test);
    etest_run(script_comment_in_quotes_test);
    etest_run(script_comment_mid_word_test);
    etest_run(script_multiline_quote_test);
    etest_run(script_keywords_not_in_command_position_test);
    etest_run(script_semicolon_line_end_test);
    etest_run(script_heredoc_test);
    etest_run(script_case_test);
    etest_run(script_function_test);
    etest_run(script_unterminated_test);
    etest_run(script_unterminated_quote_test);
    etest_run(script_line_numbers_test);

    etest_finish();
}

#ifndef TEST_ALL
int main(void)
{
    script_tests();

    return EXIT_SUCCESS;
}
#endif /* ifndef TEST_ALL */
