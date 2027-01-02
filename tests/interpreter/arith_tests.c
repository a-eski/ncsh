/* arith_tests.c: tests for $(( )) arithmetic (arith.c). Results are checked against bash's. */

#include <stdlib.h>
#include <string.h>

#include "../etest.h"
#include "../lib/arena_test_helper.h"
#include "../lib/shell_test_helper.h"
#include "../../src/interpreter/arith.h"
#include "../../src/ttyio/ttyio.h"

static bool arith(Shell* shell, const char* expr, int64_t* out)
{
    return arith_eval(expr, strlen(expr), shell, &shell->scratch, out);
}

// expr evaluates to expected
static bool arith_is(Shell* shell, const char* expr, int64_t expected)
{
    int64_t v = 0;
    if (!arith(shell, expr, &v)) {
        printf("'%s' failed, expected %lld\n", expr, (long long)expected);
        return false;
    }
    if (v != expected) {
        printf("'%s' is %lld, expected %lld\n", expr, (long long)v, (long long)expected);
        return false;
    }
    return true;
}

static bool var_is(Shell* shell, const char* name, const char* expected)
{
    Var* var = vars_get(shell->vars, Str_Get((char*)name));
    return var && var->type == V_STR && !strcmp(var->val.s.value, expected);
}

#define ARITH_TEST_SETUP                                                                                               \
    ARENA_TEST_SETUP;                                                                                                  \
    Shell shell = {0};                                                                                                 \
    char* envp[] = {NULL};                                                                                             \
    shell_init(&shell, &a, envp)

#define ARITH_TEST_TEARDOWN                                                                                            \
    vars_free(&shell);                                                                                                 \
    env_free(&shell);                                                                                                  \
    ARENA_TEST_TEARDOWN

void arith_basic_test()
{
    ARITH_TEST_SETUP;

    eassert(arith_is(&shell, "1 + 1", 2));
    eassert(arith_is(&shell, "1+2*3", 7));
    eassert(arith_is(&shell, "(1 + 2) * 3", 9));
    eassert(arith_is(&shell, "7 / 2", 3));
    eassert(arith_is(&shell, "-7 / 2", -3));
    eassert(arith_is(&shell, "7 % 3", 1));
    eassert(arith_is(&shell, "-7 % 3", -1));
    eassert(arith_is(&shell, "10 - 2 - 3", 5));
    eassert(arith_is(&shell, "  42  ", 42));
    eassert(arith_is(&shell, "", 0));

    ARITH_TEST_TEARDOWN;
}

void arith_pow_test()
{
    ARITH_TEST_SETUP;

    eassert(arith_is(&shell, "2 ** 10", 1024));
    eassert(arith_is(&shell, "3 ** 0", 1));
    eassert(arith_is(&shell, "2 ** 3 ** 2", 512)); // right associative
    eassert(arith_is(&shell, "-2 ** 2", 4));       // unary minus binds tighter, like bash
    eassert(arith_is(&shell, "1 ** 2000000000", 1)); // fast, not a loop per exponent
    int64_t v;
    eassert(!arith(&shell, "2 ** -1", &v));

    ARITH_TEST_TEARDOWN;
}

// 64 bit like bash, overflow wraps around
void arith_overflow_test()
{
    ARITH_TEST_SETUP;

    eassert(arith_is(&shell, "2147483647 + 1", 2147483648LL));
    eassert(arith_is(&shell, "9223372036854775807 + 1", INT64_MIN));
    eassert(arith_is(&shell, "2 ** 63", INT64_MIN));
    eassert(arith_is(&shell, "-9223372036854775807 - 1", INT64_MIN));
    eassert(arith_is(&shell, "(-9223372036854775807 - 1) / -1", INT64_MIN));
    eassert(arith_is(&shell, "(-9223372036854775807 - 1) % -1", 0));

    ARITH_TEST_TEARDOWN;
}

void arith_comparison_logic_test()
{
    ARITH_TEST_SETUP;

    eassert(arith_is(&shell, "1 < 2", 1));
    eassert(arith_is(&shell, "2 <= 1", 0));
    eassert(arith_is(&shell, "3 > 2 && 2 > 1", 1));
    eassert(arith_is(&shell, "0 || 0", 0));
    eassert(arith_is(&shell, "1 == 1", 1));
    eassert(arith_is(&shell, "1 != 1", 0));
    eassert(arith_is(&shell, "!0", 1));
    eassert(arith_is(&shell, "!5", 0));
    eassert(arith_is(&shell, "1 ? 10 : 20", 10));
    eassert(arith_is(&shell, "0 ? 10 : 0 ? 20 : 30", 30));

    ARITH_TEST_TEARDOWN;
}

void arith_bitwise_test()
{
    ARITH_TEST_SETUP;

    eassert(arith_is(&shell, "6 & 3", 2));
    eassert(arith_is(&shell, "6 | 3", 7));
    eassert(arith_is(&shell, "6 ^ 3", 5));
    eassert(arith_is(&shell, "~0", -1));
    eassert(arith_is(&shell, "1 << 4", 16));
    eassert(arith_is(&shell, "-16 >> 2", -4));
    eassert(arith_is(&shell, "1 << 2 < 5", 1)); // shift before comparison

    ARITH_TEST_TEARDOWN;
}

void arith_bases_test()
{
    ARITH_TEST_SETUP;

    eassert(arith_is(&shell, "0x1f", 31));
    eassert(arith_is(&shell, "0X10", 16));
    eassert(arith_is(&shell, "017", 15));
    eassert(arith_is(&shell, "2#101", 5));
    eassert(arith_is(&shell, "16#ff", 255));
    eassert(arith_is(&shell, "36#z", 35));
    int64_t v;
    eassert(!arith(&shell, "08", &v)); // 8 isn't an octal digit
    eassert(!arith(&shell, "2#2", &v));
    eassert(!arith(&shell, "1#0", &v));

    ARITH_TEST_TEARDOWN;
}

void arith_variables_test()
{
    ARITH_TEST_SETUP;

    eassert(arith_is(&shell, "x", 0)); // unset is 0
    eassert(arith_is(&shell, "x = 5", 5));
    eassert(var_is(&shell, "x", "5"));
    eassert(arith_is(&shell, "x * 2", 10));
    eassert(arith_is(&shell, "x += 3", 8));
    eassert(arith_is(&shell, "x -= 1", 7));
    eassert(arith_is(&shell, "x *= 2", 14));
    eassert(arith_is(&shell, "x /= 3", 4));
    eassert(arith_is(&shell, "x %= 3", 1));
    eassert(arith_is(&shell, "x <<= 3", 8));
    eassert(arith_is(&shell, "x >>= 1", 4));
    eassert(arith_is(&shell, "x |= 3", 7));
    eassert(arith_is(&shell, "x &= 5", 5));
    eassert(arith_is(&shell, "x ^= 1", 4));
    eassert(arith_is(&shell, "x++", 4));
    eassert(var_is(&shell, "x", "5"));
    eassert(arith_is(&shell, "++x", 6));
    eassert(arith_is(&shell, "x--", 6));
    eassert(arith_is(&shell, "--x", 4));
    eassert(arith_is(&shell, "y = x = 2", 2)); // right associative
    eassert(var_is(&shell, "y", "2"));
    eassert(arith_is(&shell, "x == 2", 1)); // == isn't an assignment
    eassert(arith_is(&shell, "a = 1, b = 2, a + b", 3));

    ARITH_TEST_TEARDOWN;
}

// a variable's value is evaluated as an expression, like bash
void arith_variable_expression_test()
{
    ARITH_TEST_SETUP;

    (void)vars_set_str(&shell, Str_Lit("e"), Str_Lit("1 + 2"));
    eassert(arith_is(&shell, "e * 2", 6)); // (1 + 2) * 2
    (void)vars_set_str(&shell, Str_Lit("self"), Str_Lit("self"));
    int64_t v;
    eassert(!arith(&shell, "self", &v)); // recursion is limited, not a stack overflow

    ARITH_TEST_TEARDOWN;
}

// branches that aren't taken don't assign or fail
void arith_short_circuit_test()
{
    ARITH_TEST_SETUP;

    eassert(arith_is(&shell, "0 && (x = 5)", 0));
    eassert(arith_is(&shell, "x", 0));
    eassert(arith_is(&shell, "1 || (x = 5)", 1));
    eassert(arith_is(&shell, "x", 0));
    eassert(arith_is(&shell, "1 ? 2 : (x = 5)", 2));
    eassert(arith_is(&shell, "x", 0));
    eassert(arith_is(&shell, "0 && 1 / 0", 0));
    eassert(arith_is(&shell, "1 ? 1 : 1 / 0", 1));

    ARITH_TEST_TEARDOWN;
}

void arith_errors_test()
{
    ARITH_TEST_SETUP;

    int64_t v;
    eassert(!arith(&shell, "1 / 0", &v));
    eassert(!arith(&shell, "1 % 0", &v));
    eassert(!arith(&shell, "1 +", &v));
    eassert(!arith(&shell, "2 *", &v));
    eassert(!arith(&shell, "(1 + 2", &v));
    eassert(!arith(&shell, "1 2", &v));
    eassert(!arith(&shell, "1 ? 2", &v));
    eassert(!arith(&shell, ")", &v));
    eassert(!arith(&shell, "$", &v));
    // deep nesting is an error, not a stack overflow
    char deep[400];
    memset(deep, '(', sizeof(deep) - 1);
    deep[sizeof(deep) - 1] = 0;
    eassert(!arith(&shell, deep, &v));

    ARITH_TEST_TEARDOWN;
}

void arith_tests()
{
    etest_start();

    etest_run(arith_basic_test);
    etest_run(arith_pow_test);
    etest_run(arith_overflow_test);
    etest_run(arith_comparison_logic_test);
    etest_run(arith_bitwise_test);
    etest_run(arith_bases_test);
    etest_run(arith_variables_test);
    etest_run(arith_variable_expression_test);
    etest_run(arith_short_circuit_test);
    etest_run(arith_errors_test);

    etest_finish();
}

#ifndef TEST_ALL
int main(void)
{
    tty_init_caps();
    arith_tests();
    tty_deinit_caps();

    return EXIT_SUCCESS;
}
#endif /* ifndef TEST_ALL */
