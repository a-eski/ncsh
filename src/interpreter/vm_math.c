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
