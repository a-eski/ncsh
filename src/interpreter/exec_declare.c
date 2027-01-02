/* Copyright ncsh (C) by Alex Eski 2027 */
/* exec_declare.c: declare, local, readonly and export */

#define _POSIX_C_SOURCE 200809L

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "../ttyio/ttyio.h"
#include "../vars.h"
#include "exec.h"
#include "exec_internal.h"
#include "scan.h"
#include "word.h"

extern char** environ;

bool exec_is_declaration(Str name)
{
    return estrcmp(name, Str_Lit("local")) || estrcmp(name, Str_Lit("declare")) || estrcmp(name, Str_Lit("typeset")) ||
           estrcmp(name, Str_Lit("readonly")) || estrcmp(name, Str_Lit("export"));
}

/* print_functions
 * declare -f [NAME...]: the functions' definitions, declare -F only their names.
 */
[[nodiscard]]
static int print_functions(Shell* restrict sh, Str* restrict names, size_t count, bool names_only,
                           Arena* restrict scratch)
{
    bool all = !count;
    if (all && sh->funcs.count) {
        count = sh->funcs.count;
        names = arena_malloc(scratch, count, Str);
        memcpy(names, sh->funcs.keys, count * sizeof(Str));
        qsort(names, count, sizeof(Str), estrorder);
    }
    int status = EXIT_SUCCESS;
    for (size_t i = 0; i < count; ++i) {
        Func* func = func_find(sh, names[i]);
        Node* body = func ? func->body : NULL;
        if (!body) {
            status = EXIT_FAILURE;
        }
        else if (names_only) {
            tty_println("%s%s", !all ? "" : func->exported ? "declare -fx " : "declare -f ", names[i].value);
        }
        else {
            tty_println("%s () %s", names[i].value, ast_source(body, scratch));
        }
    }
    fflush(stdout);
    return status;
}

/* export_functions
 * export -f NAME..., export -nf to undo it. Without names, the definitions of the exported ones.
 */
[[nodiscard]]
static int export_functions(Shell* restrict sh, Str* restrict names, size_t count, bool undo, const char* restrict cmd,
                            Arena* restrict scratch)
{
    Func** funcs = sh->funcs.values;
    for (size_t i = 0; !count && i < sh->funcs.count; ++i) {
        Func* func = funcs[i];
        if (func->exported) {
            tty_println("%s () %s\ndeclare -fx %s", func->name.value, ast_source(func->body, scratch),
                        func->name.value);
        }
    }
    int status = EXIT_SUCCESS;
    for (size_t i = 0; i < count; ++i) {
        Func* func = func_find(sh, names[i]);
        if (!func) {
            tty_fprintln(stderr, "ncsh: %s: %s: not a function", cmd, names[i].value);
            status = EXIT_FAILURE;
        }
        else if (undo) {
            func_unexport(func);
        }
        else {
            func_export(func, *scratch);
        }
    }
    fflush(stdout);
    return status;
}

/* Decl_Attrs
 * The attributes declare changes: 1 to set, -1 to remove (declare +i).
 */
typedef struct {
    int integer, lower, upper;
} Decl_Attrs;

static void decl_attrs_apply(Shell* restrict sh, Str name, const Decl_Attrs* restrict attrs)
{
    Var* var = attrs->integer || attrs->lower || attrs->upper ? vars_add_or_get(sh->vars, name) : NULL;
    if (!var) {
        return;
    }
    if (attrs->integer) {
        var->attrs.integer = attrs->integer > 0;
    }
    if (attrs->lower) {
        var->attrs.lower = attrs->lower > 0;
        var->attrs.upper &= attrs->lower < 0;
    }
    if (attrs->upper) {
        var->attrs.upper = attrs->upper > 0;
        var->attrs.lower &= attrs->upper < 0;
    }
}

/* exec_declare_ref
 * declare -n NAME[=TARGET]: TARGET is the value it has when it's missing. Returns: false on an error (printed).
 */
[[nodiscard]]
static bool exec_declare_ref(Shell* restrict sh, const char* restrict cmd, Str name, Str* restrict target)
{
    Var* var = vars_add_or_get(sh->vars, name);
    if (!target && var->type != V_STR) {
        var->attrs.nameref = true; // the first value it gets is the name
        return true;
    }
    Str value = target ? *target : var->val.s;
    if (estrcmp(value, name)) {
        tty_fprintln(stderr, "ncsh: %s: %s: nameref variable self references not allowed", cmd, name.value);
        return false;
    }
    if (!scan_is_name(value)) { // bash can also refer to an element of an array
        tty_fprintln(stderr, "ncsh: %s: `%s': invalid variable name for name reference", cmd, value.value);
        return false;
    }
    return vars_ref_set(sh, name, value);
}

enum Decl_Kind : uint8_t { DECL_LOCAL, DECL_DECLARE, DECL_READONLY, DECL_EXPORT };

/* exec_declare
 * local, declare (typeset), readonly and export: [-aAgilnprux] NAME[=VALUE]... and NAME=(words) for arrays.
 * Assignment arguments arrive unexpanded and are expanded as assignments (no field splitting), like bash.
 * In a function, local and declare (without -g) make the variables local.
 */
[[nodiscard]]
static int exec_declare(Exec* restrict ex, Str* restrict argv, size_t argc, Arena* restrict scratch,
                                enum Decl_Kind kind)
{
    Shell* sh = ex->sh;
    const char* cmd = argv[0].value;
    bool opt_a = false, opt_A = false, opt_r = kind == DECL_READONLY, opt_x = kind == DECL_EXPORT, opt_p = false;
    bool opt_g = false, opt_f = false, names_only = false;
    int ref = 0; // like Decl_Attrs
    Decl_Attrs attrs = {0};
    bool unexport = false;
    size_t i = 1;
    while (i < argc && (argv[i].value[0] == '-' || argv[i].value[0] == '+') && argv[i].value[1]) {
        if (estrcmp(argv[i], Str_Lit("--"))) {
            ++i;
            break;
        }
        bool on = argv[i].value[0] == '-';
        for (const char* c = argv[i].value + 1; *c; ++c) {
            switch (*c) {
            case 'a': opt_a = on; break;
            case 'r': opt_r |= on; break;
            case 'x':
                opt_x = on;
                unexport = !on;
                break;
            case 'p': opt_p = true; break;
            case 'g': opt_g = on; break;
            case 'A': opt_A = on; break;
            case 'f': opt_f = true; break;
            case 'F': opt_f = names_only = true; break;
            case 'i': attrs.integer = on ? 1 : -1; break;
            case 'l': attrs.lower = on ? 1 : -1; break;
            case 'u': attrs.upper = on ? 1 : -1; break;
            case 'n':
                if (kind == DECL_EXPORT) { // export -n: not exported anymore
                    opt_x = !on;
                    unexport = on;
                }
                else {
                    ref = on ? 1 : -1;
                }
                break;
            case 't': break; // accepted, not used
            default:
                tty_fprintln(stderr, "ncsh: %s: -%c: invalid option", cmd, *c);
                return 2;
            }
        }
        ++i;
    }
    if (kind == DECL_LOCAL && !ex->func_depth) {
        tty_fprintln(stderr, "ncsh: local: can only be used in a function");
        return EXIT_FAILURE;
    }
    if (opt_f && (kind == DECL_EXPORT || (kind == DECL_DECLARE && (opt_x || unexport) && i < argc))) {
        return export_functions(sh, argv + i, argc - i, unexport, cmd, scratch);
    }
    if (opt_f && kind == DECL_DECLARE) {
        return print_functions(sh, argv + i, argc - i, names_only, scratch);
    }
    if (opt_f) {
        tty_fprintln(stderr, "ncsh: %s: -f: not supported", cmd);
        return 2;
    }
    bool local = kind == DECL_LOCAL || (kind == DECL_DECLARE && ex->func_depth && !opt_g);

    if (i >= argc && kind == DECL_EXPORT) { // export, export -p: the environment
        for (char** e = environ; *e; ++e) {
            const char* eq = strchr(*e, '=');
            if (eq && strncmp(*e, FUNC_ENV_PREFIX, sizeof(FUNC_ENV_PREFIX) - 1)) {
                Arena memory = *scratch; // for each one
                tty_println("declare -x %.*s=%s", (int)(eq - *e), *e, word_declared_value(eq + 1, &memory).value);
            }
        }
        for (size_t k = 0; k < sh->vars->table.count; ++k) { // without a value they aren't in the environment
            Str name = sh->vars->table.keys[k];
            Var* v = vars_at(sh->vars, k);
            if (v->type == V_EMPTY && v->attrs.exported && !vars_env_get(sh->vars, name)) {
                tty_println("declare -x %s", name.value);
            }
        }
        fflush(stdout);
        return EXIT_SUCCESS;
    }
    if (i >= argc || (opt_p && kind != DECL_EXPORT && i >= argc)) {
        for (size_t k = 0; k < sh->vars->table.count; ++k) {
            Var* v = vars_at(sh->vars, k);
            if (!v->readonly && (v->type == V_EMPTY || kind == DECL_READONLY)) {
                continue;
            }
            tty_println("%s", word_declaration(sh->vars->table.keys[k], v, sh, scratch).value);
        }
        fflush(stdout);
        return EXIT_SUCCESS;
    }
    if (opt_p) {
        int status = EXIT_SUCCESS;
        for (; i < argc; ++i) {
            Var* v = vars_slot(sh->vars, argv[i]);
            bool declared = v && (v->type != V_EMPTY || v->readonly || v->attrs.exported || v->attrs.hidden ||
                                  v->attrs.nameref || v->attrs.integer || v->attrs.lower || v->attrs.upper);
            if (!declared && !vars_env_get(sh->vars, argv[i])) {
                tty_fprintln(stderr, "ncsh: %s: %s: not found", cmd, argv[i].value);
                status = EXIT_FAILURE;
                continue;
            }
            tty_println("%s", word_declaration(argv[i], v, sh, scratch).value);
        }
        fflush(stdout);
        return status;
    }

    int status = EXIT_SUCCESS;
    for (; i < argc; ++i) {
        Str arg = argv[i];
        bool assign = scan_is_assignment(arg);
        Str name = arg;
        if (assign) {
            Assign parsed;
            assign_parse(arg, &parsed, scratch);
            name = parsed.name;
        }
        if (!scan_is_name(name)) {
            tty_fprintln(stderr, "ncsh: %s: `%s': not a valid identifier", cmd, arg.value);
            status = EXIT_FAILURE;
            continue;
        }

        bool fresh = false; // a new local variable
        if (local) { // saved once per function call: the innermost function's locals come first, up to its marker
            bool saved = false;
            for (Saved_Var* sv = ex->locals; sv && sv->name.value; sv = sv->next) {
                if (estrcmp(sv->name, name)) {
                    saved = true;
                    break;
                }
            }
            fresh = !saved;
            Var* old = fresh ? vars_slot(sh->vars, name) : NULL;
            if (old && old->readonly) {
                tty_fprintln(stderr, "ncsh: %s: %s: readonly variable", cmd, name.value);
                status = EXIT_FAILURE;
                continue;
            }
        }

        if (!fresh && !ref) { // an existing reference: the variable it refers to
            name = *estrdup(&(Str){.value = vars_resolve(sh->vars, name).value,
                                   .length = vars_resolve(sh->vars, name).length}, scratch);
        }
        if (opt_A && !fresh && vars_array_get(sh->vars, name)) {
            tty_fprintln(stderr, "ncsh: %s: %s: cannot convert indexed to associative array", cmd, name.value);
            status = EXIT_FAILURE;
            continue;
        }
        Expanded_Assign e;
        if (assign && !assign_expand(sh, arg, opt_A || (!fresh && vars_assoc_get(sh->vars, name)), &e, scratch)) {
            status = EXIT_FAILURE;
            continue;
        }
        if (fresh) { // after expanding: local x=$x uses the value that's saved here
            var_save(ex, name, &ex->locals);
            Var* var = vars_add_or_get(sh->vars, name);
            var->attrs.exported = ex->locals->env != NULL; // like bash, the local variable is exported too
            var->attrs.hidden = true;                      // until it has a value
            if (estrcmp(name, Str_Lit("OPTIND"))) { // exec_call restores it
                sh->getopts_pos = 0;
            }
        }
        if (ref > 0) {
            if (!exec_declare_ref(sh, cmd, name, assign ? &e.value : NULL)) {
                status = EXIT_FAILURE;
            }
            continue;
        }
        if (ref < 0) {
            Var* var = vars_slot(sh->vars, name);
            if (var) {
                var->attrs.nameref = false;
            }
        }
        decl_attrs_apply(sh, name, &attrs);
        if (opt_A && !vars_assoc(sh, name, false)) { // declare -A m=(...): an associative array before the assignment
            status = EXIT_FAILURE;
            continue;
        }
        if (assign) {
            e.fresh = fresh;
            if (!assign_store(sh, &e, scratch)) {
                status = EXIT_FAILURE;
                continue;
            }
        }
        if (opt_a && !opt_A && !vars_array_get(sh->vars, name) && !vars_array(sh, name, false)) {
            status = EXIT_FAILURE;
            continue;
        }

        if (opt_x || unexport) {
            vars_export(sh, name, opt_x);
        }
        if (opt_r) {
            Var* slot = vars_add_or_get(sh->vars, name);
            if (slot) {
                slot->readonly = true;
            }
        }
    }
    return status;
}

int exec_builtin_local(Exec* restrict ex, Str* restrict argv, size_t argc, Arena* restrict scratch)
{
    return exec_declare(ex, argv, argc, scratch, DECL_LOCAL);
}

int exec_builtin_declare(Exec* restrict ex, Str* restrict argv, size_t argc, Arena* restrict scratch)
{
    return exec_declare(ex, argv, argc, scratch, DECL_DECLARE);
}

int exec_builtin_readonly(Exec* restrict ex, Str* restrict argv, size_t argc, Arena* restrict scratch)
{
    return exec_declare(ex, argv, argc, scratch, DECL_READONLY);
}

int exec_builtin_export(Exec* restrict ex, Str* restrict argv, size_t argc, Arena* restrict scratch)
{
    return exec_declare(ex, argv, argc, scratch, DECL_EXPORT);
}
