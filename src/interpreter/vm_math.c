/* Copyright ncsh (C) by Alex Eski 2025 */
/* vm_math.c: math processing */

#define _POSIX_C_SOURCE 200809L

#include <limits.h>
#include <assert.h>
#include <fcntl.h>
#include <stdlib.h>
#include <sys/wait.h>
#include <unistd.h>

#include "../defines.h"
#include "../signals.h"
#include "../eskilib/str.h"
#include "../ttyio/ttyio.h"
#include "parse.h"
#include "vm_types.h"

/* vm_math_condition
 * Processes math conditions and sets vm->status with result of operation
 */
void vm_math_condition(Vm_Data* restrict vm)
{
    if (!vm->cmds || !vm->cmds->strs || !vm->cmds->strs[0].value || !vm->cmds->strs[2].value) {
        vm->status = EXIT_FAILURE_CONTINUE;
        return;
    }

    if (vm->cmds->ops[0] != OP_VARIABLE && vm->cmds->ops[0] != OP_NUM) {
        vm->status = EXIT_FAILURE_CONTINUE;
        return;
    }
    if (vm->cmds->ops[2] != OP_VARIABLE && vm->cmds->ops[2] != OP_NUM) {
        vm->status = EXIT_FAILURE_CONTINUE;
        return;
    }

    Str s1 = vm->cmds->strs[0];
    if (!s1.length || s1.value[0] < '0' || s1.value[0] > '9') {
        vm->status = EXIT_FAILURE_CONTINUE;
        return;
    }
    enum Ops op = vm->cmds->ops[1];
    Str s2 = vm->cmds->strs[2];
    if (!s2.length || s2.value[0] < '0' || s2.value[0] > '9') {
        vm->status = EXIT_FAILURE_CONTINUE;
        return;
    }

    bool result;
    switch (op) {
    case OP_EQ_A: {
        result = numeq(estrtonum(s1), estrtonum(s2));
        break;
    }
    case OP_LT:
    case OP_LT_A: {
        result = numlt(estrtonum(s1), estrtonum(s2));
        break;
    }
    case OP_LE:
    case OP_LE_A: {
        result = numle(estrtonum(s1), estrtonum(s2));
        break;
    }
    case OP_GT:
    case OP_GT_A: {
        result = numgt(estrtonum(s1), estrtonum(s2));
        break;
    }
    case OP_GE:
    case OP_GE_A: {
        result = numge(estrtonum(s1), estrtonum(s2));
        break;
    }
    default: {
        tty_fprintln(stderr, "ncsh: while trying to process 'if' logic, found unsupported operation '%d'.", vm->op_current);
        result = false;
        break;
    }
    }

    vm->status = result ? EXIT_SUCCESS : EXIT_FAILURE;
}

typedef struct {
    size_t n;
    enum {
        M_OP,
        M_NUM
    } type;
    union {
        enum Ops op;
        Num num;
    } val;
} Expr;

/* vm_math_expr
 * Processes math operations in place in an array of Expr.
 * Example:
    PARAN, EXP, MULT, DIV, ADD, SUB
    1 + 1 - 1 * 1 / 1 % 1
    1 + 1 - 1 / 1 % 1
    1 + 1 - 1 % 1
    1 + 1 - 1
    2 - 1
    1
 */
/* Arithmetic wraps around on overflow (two's complement, like bash) instead of being undefined behavior. */
static int vm_math_mul(int a, int b)
{
    int rv;
    (void)__builtin_mul_overflow(a, b, &rv);
    return rv;
}

static int vm_math_add(int a, int b)
{
    int rv;
    (void)__builtin_add_overflow(a, b, &rv);
    return rv;
}

static int vm_math_sub(int a, int b)
{
    int rv;
    (void)__builtin_sub_overflow(a, b, &rv);
    return rv;
}

static int vm_math_div(int a, int b)
{
    if (a == INT_MIN && b == -1) // the only overflowing division, raises SIGFPE on x86
        return INT_MIN;
    return a / b;
}

Str vm_math_expr(Vm_Data* restrict vm)
{
    Commands* cmds = vm->cmds;
    constexpr size_t start = 1;
    if (cmds->ops[0] != OP_MATH_EXPR_START || cmds->ops[1] != OP_NUM) {
        if (!cmds->next || cmds->next->ops[0] != OP_MATH_EXPR_START || cmds->next->ops[1] != OP_NUM) {
            tty_fputs("ncsh: unable to process math expression.", stderr);
            return Str_Empty;
        }
        cmds = cmds->next;
    }

    // Setup
    Expr* exs = arena_malloc(vm->s, cmds->count, Expr);
    exs->n = cmds->count;
    for (size_t i = start; i < exs->n; ++i) {
        if (cmds->ops[i] == OP_NUM) {
            exs[i] = (Expr){.type = M_NUM, .val.num = estrtonum(cmds->strs[i])};
            continue;
        }
        if (cmds->ops[i] == OP_MATH_EXPR_END)
            break;
        exs[i] = (Expr){.type = M_OP, .val.op = cmds->ops[i]};
    }

    // Operations
    // TODO: parans support

    for (size_t i = start; i < exs->n; ++i) {
        if (exs[i].type == M_OP && exs[i].val.op == OP_EXP) {
            if (i + 1 >= exs->n) // operator without a right operand, like 1 +
                return Str_Empty;
            int rv = numpowi(exs[i - 1].val.num, exs[i + 1].val.num);
            exs[i - 1] = (Expr){.type = M_NUM, .val.num = (Num){.type = N_INT, .value.i = rv}};
            if (exs->n > 3) {
                memmove(exs + i, exs + i + 2, sizeof(Expr) * (exs->n - i + 1));
            }
            exs->n -= 2;
            i = start;
        }
    }

    if (exs->n == 1)
        return *numtostr((Num){.type = N_INT, .value.i = exs[1].val.num.value.i}, vm->s);

    for (size_t i = start; i < exs->n; ++i) {
        if (exs[i].type == M_OP && exs[i].val.op == OP_MUL) {
            if (i + 1 >= exs->n) // operator without a right operand, like 1 +
                return Str_Empty;
            int rv = vm_math_mul(exs[i - 1].val.num.value.i, exs[i + 1].val.num.value.i);
            exs[i - 1] = (Expr){.type = M_NUM, .val.num = (Num){.type = N_INT, .value.i = rv}};
            if (exs->n > 3) {
                memmove(exs + i, exs + i + 2, sizeof(Expr) * (exs->n - i + 1));
            }
            exs->n -= 2;
            i = start;
        }
    }

    if (exs->n == 1)
        return *numtostr((Num){.type = N_INT, .value.i = exs[1].val.num.value.i}, vm->s);

    for (size_t i = start; i < exs->n; ++i) {
        if (exs[i].type == M_OP && exs[i].val.op == OP_DIV) {
            if (i + 1 >= exs->n) // operator without a right operand, like 1 +
                return Str_Empty;
            if (exs[i + 1].val.num.value.i == 0)
                return Str_Empty;

            int rv = vm_math_div(exs[i - 1].val.num.value.i, exs[i + 1].val.num.value.i);
            exs[i - 1] = (Expr){.type = M_NUM, .val.num = (Num){.type = N_INT, .value.i = rv}};
            if (exs->n > 3) {
                memmove(exs + i, exs + i + 2, sizeof(Expr) * (exs->n - i + 1));
            }
            exs->n -= 2;
            i = start;
        }
    }

    if (exs->n == 1)
        return *numtostr((Num){.type = N_INT, .value.i = exs[1].val.num.value.i}, vm->s);

    for (size_t i = start; i < exs->n; ++i) {
        if (exs[i].type == M_OP && exs[i].val.op == OP_ADD) {
            if (i + 1 >= exs->n) // operator without a right operand, like 1 +
                return Str_Empty;
            int rv = vm_math_add(exs[i - 1].val.num.value.i, exs[i + 1].val.num.value.i);
            exs[i - 1] = (Expr){.type = M_NUM, .val.num = (Num){.type = N_INT, .value.i = rv}};
            if (exs->n > 3) {
                memmove(exs + i, exs + i + 2, sizeof(Expr) * (exs->n - i + 1));
            }
            exs->n -= 2;
            i = start;
        }
    }

    if (exs->n == 1)
        return *numtostr((Num){.type = N_INT, .value.i = exs[1].val.num.value.i}, vm->s);

    for (size_t i = start; i < exs->n; ++i) {
        if (exs[i].type == M_OP && exs[i].val.op == OP_SUB) {
            if (i + 1 >= exs->n) // operator without a right operand, like 1 +
                return Str_Empty;
            int rv = vm_math_sub(exs[i - 1].val.num.value.i, exs[i + 1].val.num.value.i);
            exs[i - 1] = (Expr){.type = M_NUM, .val.num = (Num){.type = N_INT, .value.i = rv}};
            if (exs->n > 3) {
                memmove(exs + i, exs + i + 2, sizeof(Expr) * (exs->n - i + 1));
            }
            exs->n -= 2;
            i = start;
        }
    }

    return *numtostr((Num){.type = N_INT, .value.i = exs[1].val.num.value.i}, vm->s);
}
