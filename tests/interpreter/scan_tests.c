/* scan_tests.c: tests for where quotes and expansions end (scan.c). */

#include <stdlib.h>
#include <string.h>

#include "../../src/interpreter/scan.h"
#include "../etest.h"

typedef size_t (*Scan)(const char* restrict s, size_t len, size_t i);

// The closing character that fn finds for the one at start is where rest begins. rest is NULL when there's none.
static bool ends_at(Scan fn, const char* text, size_t start, const char* rest)
{
    size_t len = strlen(text);
    size_t expected = rest ? len - strlen(rest) : len;
    char* copy = malloc(len); // without a null terminator: reading past the end is an error the sanitizer reports
    memcpy(copy, text, len);
    size_t end = fn(copy, len, start);
    free(copy);
    if (end != expected) {
        printf("%s: ends at %zu, expected %zu\n", text, end, expected);
    }
    return end == expected;
}

void scan_names_test()
{
    eassert(scan_is_name(Str_Lit("a")) && scan_is_name(Str_Lit("_")) && scan_is_name(Str_Lit("a_1Z")));
    eassert(!scan_is_name(Str_Lit("")) && !scan_is_name(Str_Empty));
    eassert(!scan_is_name(Str_Lit("1a")) && !scan_is_name(Str_Lit("a-b")) && !scan_is_name(Str_Lit("a b")));
    eassert(!scan_is_name(Str_Lit("\xc3\xa9")));
    eassert(!scan_is_name_start('1') && scan_is_name_char('1'));
}

static size_t eq(const char* text)
{
    return scan_assignment_eq(text, strlen(text));
}

void scan_assignment_test()
{
    eassert(eq("a=1") == 1 && eq("a_1+=x") == 4 && eq("a=") == 1);
    eassert(eq("a[1]=x") == 4 && eq("a[b[0]]+=x") == 8 && eq("a[]=x") == 3);
    eassert(eq("") == 0 && eq("a") == 1 && eq("=x") == 2 && eq("1a=x") == 4);
    eassert(eq("a+") == 2 && eq("a+x=1") == 5 && eq("a-b=1") == 5);
    eassert(eq("a[1=x") == 5 && eq("a[b[0]=x") == 8 && eq("a[1]") == 4 && eq("a[1]x=y") == 7);
    eassert(scan_is_assignment(Str_Lit("a=1")) && !scan_is_assignment(Str_Lit("a")));
    eassert(!scan_is_assignment(Str_Lit("")) && !scan_is_assignment(Str_Empty));
    eassert(ends_at(scan_subscript_end, "a[b[1]]=2", 1, "]=2"));
    eassert(ends_at(scan_subscript_end, "a[b[1]", 1, NULL));
}

void scan_quotes_test()
{
    eassert(ends_at(scan_single_quote_end, "'a\\' b'", 0, "' b'"));
    eassert(ends_at(scan_single_quote_end, "'a", 0, NULL));
    eassert(ends_at(scan_ansi_quote_end, "$'a\\'b' c'", 1, "' c'"));
    eassert(ends_at(scan_ansi_quote_end, "$'a\\", 1, NULL));
    eassert(ends_at(scan_backtick_end, "`a \\` b` `", 0, "` `"));
    eassert(ends_at(scan_backtick_end, "`", 0, NULL));
}

void scan_double_quote_test()
{
    eassert(ends_at(scan_double_quote_end, "\"a\" \"", 0, "\" \""));
    eassert(ends_at(scan_double_quote_end, "\"a\\\" b\"", 0, "\""));
    eassert(ends_at(scan_double_quote_end, "\"it's\" '", 0, "\" '"));
    eassert(ends_at(scan_double_quote_end, "\"$(echo \"a b\")\" c", 0, "\" c"));
    eassert(ends_at(scan_double_quote_end, "\"${x:-\"a\"}\" c", 0, "\" c"));
    eassert(ends_at(scan_double_quote_end, "\"`echo \"a\"`\" c", 0, "\" c"));
    eassert(ends_at(scan_double_quote_end, "\"$((1 + 2))\" c", 0, "\" c"));
    eassert(ends_at(scan_double_quote_end, "\"$(echo \"", 0, NULL));
    eassert(ends_at(scan_double_quote_end, "\"a\\", 0, NULL));
    eassert(ends_at(scan_double_quote_end, "\"a$", 0, NULL));
}

void scan_brace_test()
{
    eassert(ends_at(scan_brace_end, "${a} }", 1, "} }"));
    eassert(ends_at(scan_brace_end, "${a:-${b}} }", 1, "} }"));
    eassert(ends_at(scan_brace_end, "${a:-'}'} }", 1, "} }"));
    eassert(ends_at(scan_brace_end, "${a:-\"}\"} }", 1, "} }"));
    eassert(ends_at(scan_brace_end, "${a:-\\}} }", 1, "} }"));
    eassert(ends_at(scan_brace_end, "${a:-$(echo })} }", 1, "} }"));
    eassert(ends_at(scan_brace_end, "${a", 1, NULL));
}

void scan_paren_test()
{
    eassert(ends_at(scan_paren_end, "(a|(b)) )", 0, ") )"));
    eassert(ends_at(scan_paren_end, "(a|')'|\\)|\")\") )", 0, ") )"));
    eassert(ends_at(scan_paren_end, "(a|(b)", 0, NULL));
}

void scan_arithmetic_test()
{
    eassert(ends_at(scan_arithmetic_end, "$((1 + 2)) )", 1, ") )"));
    eassert(ends_at(scan_arithmetic_end, "$(((1 + 2) * 3)) )", 1, ") )"));
    eassert(ends_at(scan_arithmetic_end, "$(($(echo 1) + 2)) )", 1, ") )"));
    eassert(ends_at(scan_arithmetic_end, "$((a); (b))", 1, NULL)); // a command
    eassert(ends_at(scan_arithmetic_end, "$((1 + 2)", 1, NULL));
}

void scan_command_test()
{
    eassert(ends_at(scan_command_end, "$(echo a) )", 1, ") )"));
    eassert(ends_at(scan_command_end, "$(echo (a) b) )", 1, ") )"));
    eassert(ends_at(scan_command_end, "$(echo ')' \")\" \\)) )", 1, ") )"));
    eassert(ends_at(scan_command_end, "$(echo $(echo a)) )", 1, ") )"));
    eassert(ends_at(scan_command_end, "$(echo ${a:-)}) )", 1, ") )"));
    eassert(ends_at(scan_command_end, "$((a); (b)) )", 1, ") )"));
    eassert(ends_at(scan_command_end, "<(echo a) )", 1, ") )"));
    eassert(ends_at(scan_command_end, "$(echo a", 1, NULL));
    eassert(ends_at(scan_command_end, "$(", 1, NULL));
}

void scan_command_case_test()
{
    eassert(ends_at(scan_command_end, "$(case a in a) echo;; esac) )", 1, ") )"));
    eassert(ends_at(scan_command_end, "$(case a in (a) echo;; b|c) echo;; esac) )", 1, ") )"));
    eassert(ends_at(scan_command_end, "$(case a in a) case b in b) :;; esac;; esac) )", 1, ") )"));
    eassert(ends_at(scan_command_end, "$(echo case in) )", 1, ") )")); // not at the start of a command
}

void scan_command_comment_test()
{
    eassert(ends_at(scan_command_end, "$(echo a # it's ) \"\n) )", 1, ") )"));
    eassert(ends_at(scan_command_end, "$(echo a#b) )", 1, ") )"));
    eassert(ends_at(scan_command_end, "$(echo ${#a}) )", 1, ") )"));
}

void scan_command_heredoc_test()
{
    eassert(ends_at(scan_command_end, "$(cat <<E\nit's )\nE\n) )", 1, ") )"));
    eassert(ends_at(scan_command_end, "$(cat <<'E F'\n) \"\nE F\n) )", 1, ") )"));
    eassert(ends_at(scan_command_end, "$(cat <<-E\n\t)\n\tE\n) )", 1, ") )"));
    eassert(ends_at(scan_command_end, "$(cat <<A <<B\n)\nA\n)\nB\n) )", 1, ") )"));
    eassert(ends_at(scan_command_end, "$(cat <<< E) )", 1, ") )"));
    eassert(ends_at(scan_command_end, "$(cat <<E\n)", 1, NULL));
}

int main()
{
    etest_start();

    etest_run(scan_names_test);
    etest_run(scan_assignment_test);
    etest_run(scan_quotes_test);
    etest_run(scan_double_quote_test);
    etest_run(scan_brace_test);
    etest_run(scan_paren_test);
    etest_run(scan_arithmetic_test);
    etest_run(scan_command_test);
    etest_run(scan_command_case_test);
    etest_run(scan_command_comment_test);
    etest_run(scan_command_heredoc_test);

    etest_finish();

    return EXIT_SUCCESS;
}
