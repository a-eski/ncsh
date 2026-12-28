/* Copyright ncsh (C) by Alex Eski 2025 */
/* test.h: the test and [ builtins, and the operators [[ ]] shares with them */

#pragma once

#include "../eskilib/str.h"

/* test_builtin
 * test EXPR and [ EXPR ]: argv[0] is test or [ (then the last argument must be ]).
 * Returns: 0 when EXPR is true, 1 when it's false, 2 on an error (printed).
 */
[[nodiscard]]
int test_builtin(Str* restrict argv, size_t argc);

/* test_is_unary, test_is_binary
 * Operators like -f FILE and A -eq B.
 */
[[nodiscard]]
bool test_is_unary(const char* restrict op);

[[nodiscard]]
bool test_is_binary(const char* restrict op);

/* test_var_is_set
 * For -v: whether the variable named name (or name[sub]) is set. Set by the shell.
 */
extern bool (*test_var_is_set)(const char* name);

/* test_unary
 * Returns: 0 true, 1 false.
 */
[[nodiscard]]
int test_unary(const char* restrict op, const char* restrict arg);

/* test_binary
 * String comparisons, -eq and the other integer comparisons, -nt -ot -ef.
 * Returns: 0 true, 1 false, 2 when an operand of an integer comparison isn't an integer (printed).
 */
[[nodiscard]]
int test_binary(const char* restrict op, const char* restrict a, const char* restrict b);
