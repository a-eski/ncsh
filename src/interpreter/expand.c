/* Copyright ncsh (C) by Alex Eski 2025 */
/* expand.c: expand a command's words before the VM runs it */

#define _POSIX_C_SOURCE 200809L

#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "../alias.h"
#include "../debug.h"
#include "../vars.h"
#include "../types.h"
#include "expand.h"
#include "parse.h"
#include "vm_types.h"
#include "word.h"

Str* expand_variable(Commands* cmds, size_t i, Vars* restrict vars, Arena* restrict scratch)
{
    Str* in = cmds->keys[i].value ? &cmds->keys[i] : &cmds->strs[i];
    assert(in); assert(in->value);
    if (!in || in->length < 2 || !in->value) {
        return NULL;
    }

    Str key;
    if (in->value[0] == '$')
        key = (Str){.value = in->value + 1, .length = in->length - 1};
    else
        key = (Str){.value = in->value, .length = in->length};

    Var* val = vars_get(vars, key);
    if (!val) {
        return NULL;
    }

    // a number assigned as a string, like i=$((i + 1)) in the body: ++ and -- need it as a number
    if (val->type == V_STR && estrisnum(val->val.s) && i < cmds->count - 1 &&
        (cmds->op == OP_INCREMENT || cmds->op == OP_DECREMENT)) {
        *val = Var_n(estrtonum(val->val.s));
    }

    if (val->type == V_STR)
        return estrdup(&val->val.s, scratch);

    if (i < cmds->count - 1) {
        if (cmds->op == OP_INCREMENT) {
            ++val->val.n.value.i;
        }
        else if (cmds->op == OP_DECREMENT) {
            --val->val.n.value.i;
        }
    }

    return numtostr(val->val.n, scratch);
}

size_t expand_assignments_count(Commands* restrict cmds)
{
    if (cmds->op != OP_ASSIGNMENT) {
        return 0;
    }
    size_t n = 0;
    while (n * 3 + 2 < cmds->count && cmds->ops[n * 3 + 1] == OP_ASSIGNMENT) {
        ++n;
    }
    return n;
}

void expand_assign(Commands* restrict cmds, size_t count, Shell* restrict shell)
{
    assert(cmds); assert(shell);

    for (size_t a = 0; a < count; ++a) {
        Str name = cmds->strs[a * 3];
        Str value = a * 3 + 2 < cmds->count && cmds->strs[a * 3 + 2].value ? cmds->strs[a * 3 + 2] : Str_Lit("");
        if (cmds->ops[a * 3 + 2] == OP_NUM) {
            // numbers stay numbers: C style for loops increment them
            Var* var = vars_add_or_get(shell->vars, name, &shell->arena);
            if (var) {
                *var = Var_n(estrtonum(value));
                if (getenv(name.value)) { // keep exported variables exported
                    setenv(name.value, value.value, 1);
                }
            }
            continue;
        }
        vars_set_str(shell, name, value);
    }
}

static void expand_alias(Str* restrict s, Arena* restrict scratch)
{
    Str alias = alias_check(*s);
    if (!alias.length) {
        return;
    }

    char* space = strchr(alias.value, ' ');
    if (!space) {
        char* value = arena_malloc(scratch, alias.length, char);
        memcpy(value, alias.value, alias.length);
        s->value = value;
        s->length = alias.length;
        return;
    }

    // TODO: alias expansion. Aliases with " " are not expanded into multiple commands.
    debug("found space in alias");
}

static void cmds_push(Commands* restrict cmds, Str s, enum Ops op, Str key, Arena* restrict scratch)
{
    if (cmds->count + 2 >= cmds->cap) {
        cmd_realloc_exact(cmds, scratch, cmds->cap * 2 + 8);
    }
    cmds->strs[cmds->count] = s;
    cmds->ops[cmds->count] = op;
    cmds->keys[cmds->count] = key;
    ++cmds->count;
    cmds->strs[cmds->count] = (Str){0};
    cmds->keys[cmds->count] = (Str){0};
    cmds->ops[cmds->count] = OP_NONE;
}

[[nodiscard]]
static enum Ops field_op(Str s)
{
    return estrisnum(s) && strpbrk(s.value, "0123456789") ? OP_NUM : OP_CONST; // estrisnum accepts a lone -
}

/* expand_each_list
 * for NAME in words: expand the words once, when the loop starts. The parsed commands are replaced, the loop goes
 * through them with vm->pos.
 */
[[nodiscard]]
static bool expand_each_list(Vm_Data* restrict vm)
{
    Commands* cmds = vm->cmds;
    Commands ex = {.cap = cmds->count * 2 + 8};
    ex.strs = arena_malloc(vm->s, ex.cap, Str);
    ex.keys = arena_malloc(vm->s, ex.cap, Str);
    ex.ops = arena_malloc(vm->s, ex.cap, enum Ops);
    cmds_push(&ex, cmds->strs[0], cmds->ops[0], (Str){0}, vm->s);

    for (size_t i = 1; i < cmds->count; ++i) {
        if (cmds->ops[i] != OP_WORD) {
            cmds_push(&ex, cmds->strs[i], cmds->ops[i], (Str){0}, vm->s);
            continue;
        }
        Fields fields = {0};
        if (!word_expand(cmds->strs[i], WF_NONE, vm->sh, vm->s, &fields)) {
            return false;
        }
        for (size_t f = 0; f < fields.count; ++f) {
            cmds_push(&ex, fields.strs[f], field_op(fields.strs[f]), (Str){0}, vm->s);
        }
    }

    cmds->strs = ex.strs;
    cmds->keys = ex.keys;
    cmds->ops = ex.ops;
    cmds->count = ex.count;
    cmds->cap = ex.cap;
    return true;
}

[[nodiscard]]
static bool expand_each_init(Vm_Data* restrict vm)
{
    Commands* cmds = vm->cmds;
    if (vm->pos == 1 && !expand_each_list(vm)) {
        return false;
    }
    if (vm->pos >= cmds->count) { // the words expanded to nothing: for f in $EMPTY
        vm->end = true;
        return true;
    }

    vars_set_str(vm->sh, cmds->strs[0], cmds->strs[vm->pos]);
    return true;
}

bool expand(Vm_Data* restrict vm, Arena* restrict scratch)
{
    if (vm->state == VS_IN_LOOP_EACH_INIT) {
        return expand_each_init(vm);
    }

    Commands* cmds = vm->cmds;
    Shell* sh = vm->sh;
    sh->cmdsub_ran = false;

    Commands* ex = arena_malloc(scratch, 1, Commands);
    *ex = *cmds;
    ex->count = 0;
    ex->cap = cmds->count * 2 + 8;
    ex->strs = arena_malloc(scratch, ex->cap, Str);
    ex->keys = arena_malloc(scratch, ex->cap, Str);
    ex->ops = arena_malloc(scratch, ex->cap, enum Ops);

    size_t i = 0;
    size_t assignments = expand_assignments_count(cmds);
    for (size_t a = 0; a < assignments; ++a, i += 3) {
        cmds_push(ex, cmds->strs[i], OP_CONST, (Str){0}, scratch);
        cmds_push(ex, cmds->strs[i + 1], OP_ASSIGNMENT, (Str){0}, scratch);
        Str value = cmds->strs[i + 2];
        enum Ops op = cmds->ops[i + 2];
        if (op == OP_WORD) {
            Str* expanded = word_expand_str(value, sh, scratch);
            if (!expanded) {
                return false;
            }
            value = *expanded;
            op = OP_CONST; // NAME=$((1 + 1)) is a string, like other shells
        }
        cmds_push(ex, value, op, (Str){0}, scratch);
    }
    if (!assignments) {
        ex->op = cmds->op;
    }

    for (; i < cmds->count; ++i) {
        switch (cmds->ops[i]) {
        case OP_WORD: {
            Fields fields = {0};
            if (!word_expand(cmds->strs[i], WF_NONE, sh, scratch, &fields)) {
                return false;
            }
            for (size_t f = 0; f < fields.count; ++f) {
                cmds_push(ex, fields.strs[f], field_op(fields.strs[f]), (Str){0}, scratch);
            }
            break;
        }
        case OP_VARIABLE: {
            // bare names in (( )): C style for loop conditions and increments. The parsed commands keep the name in
            // keys (allocated once, in the statement's memory: scratch is reset after every command).
            if (!cmds->keys[i].value) {
                cmds->keys[i] = *estrdup(&cmds->strs[i], vm->s);
            }
            Str* out = expand_variable(cmds, i, sh->vars, scratch);
            cmds_push(ex, out ? *out : cmds->strs[i], OP_VARIABLE, cmds->keys[i], scratch);
            break;
        }
        default:
            if (cmds->strs[i].value) {
                cmds_push(ex, cmds->strs[i], cmds->ops[i], cmds->keys[i], scratch);
            }
            break;
        }
    }

    // aliases: the command name, after any assignments
    size_t first = assignments * 3;
    if (first < ex->count && ex->ops[first] == OP_CONST && cmds->ops[first] == OP_CONST) {
        expand_alias(&ex->strs[first], scratch);
    }

    vm->cmds = ex;
    return true;
}
