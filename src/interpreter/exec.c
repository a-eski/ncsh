/* Copyright ncsh (C) by Alex Eski 2025 */
/* exec.c: runs the syntax tree from parse.c.
 *
 * Every node returns its exit status. Expansions are done when a command runs, into a copy of the scratch arena that
 * is dropped when the command finishes, so loops can run any number of times. break, continue, return and exit set
 * flags in Exec that unwind the nodes between them and the loop, function, or top level they apply to.
 */

#define _POSIX_C_SOURCE 200809L
#ifndef _DEFAULT_SOURCE
#define _DEFAULT_SOURCE // syscall
#endif

#include <assert.h>
#include <errno.h>
#include <fcntl.h>
#include <fnmatch.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <stdio_ext.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <sys/resource.h>
#include <sys/stat.h>
#ifdef __linux__
#include <sys/prctl.h>
#include <sys/syscall.h>
#endif
#include <sys/wait.h>
#include <termios.h>
#include <time.h>
#include <unistd.h>

#include "../alias.h"
#include "../coverage.h"
#include "../defines.h"
#include "../signals.h"
#include "../ttyio/ttyio.h"
#include "../vars.h"
#include "arith.h"
#include "brace.h"
#include "builtin_options.h"
#include "builtins.h"
#include "exec_internal.h"
#include "fc.h"
#include "glob.h"
#include "interpreter.h"
#include "jobs.h"
#include "lex.h"
#include "more.h"
#include "printf.h"
#include "scan.h"
#include "shopt.h"
#include "stack.h"
#include "test.h"
#include "word.h"

extern char** environ;

/* vm_child_pid: the foreground job, signals are forwarded to it (signals.h, main.c). Negative for a process group. */
extern sig_atomic_t vm_child_pid;

/* Interrupt watch
 * Ctrl-C goes to the process group of the foreground job. When the program is just exiting, the system drops the
 * signal, and a loop of short programs goes on. So in a loop that started some programs, another process is moved into
 * the group of each job: it does nothing but note the SIGINT. Ends with the command line. Only on Linux, /proc tells
 * whether a program that ended normally handles SIGINT itself (an editor in a loop: then the loop goes on).
 */
#define WATCH_AFTER_JOBS 8
static struct {
    pid_t pid; // 0 when it doesn't run
    int jobs;  // jobs in loops in this command line
    volatile sig_atomic_t* interrupted; // memory shared with it
} watch;

/* vm_output_fd: where builtins write their output. Pipes and redirections are on file descriptor 1 itself. */
int vm_output_fd = STDOUT_FILENO;

#define EXEC_MAX_FUNC_DEPTH 1000

static int exec_node(Exec* restrict ex, Node* restrict n, Arena scratch);
[[nodiscard]]
static bool exec_is_own_builtin(Str name);
static int exec_simple(Exec* restrict ex, Node* restrict n, Arena scratch, bool no_fork);

pid_t exec_fork_shell(Shell* restrict sh, bool reset)
{
    sigset_t all, old;
    sigfillset(&all);
    sigprocmask(SIG_SETMASK, &all, &old);
    pid_t pid = fork();
    if (!pid) {
        if (reset) {
            signal_reset();
        }
        exec_traps_child(sh);
    }
    sigprocmask(SIG_SETMASK, &old, NULL);
    return pid;
}

/* Exit statuses */

[[nodiscard]]
static int exec_status_normalize(int status)
{
    if (status == EXIT_SYNTAX_ERROR) {
        return 2;
    }
    if (status < 0) {
        return EXIT_FAILURE;
    }
    return status & 0xFF;
}

/* Params_Save
 * The positional parameters while a function or a sourced file has its own.
 */
typedef struct {
    Str* params;
    size_t count;
    void* owned;
    bool set;
} Params_Save;

[[nodiscard]]
static Params_Save params_replace(Shell* restrict sh, Str* restrict params, size_t count)
{
    Params_Save save = {
        .params = sh->params, .count = sh->params_count, .owned = sh->params_owned, .set = sh->params_set};
    sh->params = params;
    sh->params_count = count;
    sh->params_owned = NULL;
    sh->params_set = false;
    return save;
}

static void params_restore(Shell* restrict sh, Params_Save save)
{
    free(sh->params_owned); // from a set -- in the function
    sh->params = save.params;
    sh->params_count = save.count;
    sh->params_owned = save.owned;
    sh->params_set = save.set;
}

/* exec_expand_words
 * Brace expansion, then word expansion, of each word into out. Returns: false when expansion failed.
 */
[[nodiscard]]
static bool exec_expand_words(Shell* restrict sh, Str* restrict words, size_t count, Fields* restrict out,
                              Arena* restrict scratch)
{
    for (size_t i = 0; i < count; ++i) {
        if (!memchr(words[i].value, '{', words[i].length - 1)) {
            if (!word_expand(words[i], WF_NONE, sh, scratch, out)) {
                return false;
            }
            continue;
        }
        Str* braced;
        size_t n = brace_expand(words[i], scratch, &braced);
        for (size_t k = 0; k < n; ++k) {
            if (!word_expand(braced[k], WF_NONE, sh, scratch, out)) {
                return false;
            }
        }
    }
    return true;
}

/* exec_expansion_failed
 * Like ${X:?message}: the command doesn't run. Scripts stop, the interactive shell skips the rest of the line.
 */
[[nodiscard]]
static int exec_expansion_failed(Exec* restrict ex)
{
    int status = ex->sh->status ? ex->sh->status : EXIT_FAILURE;
    if (!ex->sh->interactive && !ex->sh->line_discarded) {
        ex->sh->exit_requested = true;
    }
    else {
        ex->aborted = true;
    }
    ex->sh->line_discarded = false;
    return status;
}

/* Variables */

void var_save(Exec* restrict ex, Str name, Saved_Var** restrict list)
{
    Saved_Var* s = heap_malloc(1, Saved_Var);
    s->name = estrown(name);
    Var* v = vars_slot(ex->sh->vars, name);
    if (v) {
        s->value = var_take(v);
    }
    char* env = getenv(s->name.value);
    if (env) {
        s->env = estrown(Str_Get(env)).value;
    }
    s->next = *list;
    *list = s;
}

/* var_restore
 * Put the value back and free s.
 */
static void var_restore(Exec* restrict ex, Saved_Var* restrict s)
{
    Var* v = vars_add_or_get(ex->sh->vars, s->name);
    if (v) {
        var_put(v, s->value);
    }
    if (s->env) {
        setenv(s->name.value, s->env, 1);
    }
    else {
        unsetenv(s->name.value);
    }
    free(s->env);
    free(s->name.value);
    free(s);
}

/* vars_restore_to
 * Restore the saved variables down to (not including) mark.
 */
static void vars_restore_to(Exec* restrict ex, Saved_Var** restrict list, Saved_Var* mark)
{
    while (*list && *list != mark) {
        Saved_Var* s = *list;
        *list = s->next;
        var_restore(ex, s);
    }
}

void assign_parse(Str raw, Assign* restrict a, Arena* restrict scratch)
{
    *a = (Assign){0};
    size_t len = raw.length - 1;
    size_t i = 0;
    while (i < len && raw.value[i] != '[' && raw.value[i] != '=' && raw.value[i] != '+') {
        ++i;
    }
    a->name = estrndup(raw.value, i, scratch);
    if (i < len && raw.value[i] == '[') {
        size_t start = i + 1;
        i = scan_subscript_end(raw.value, len, i);
        a->sub = estrndup(raw.value + start, i - start, scratch);
        a->has_sub = true;
        ++i;
    }
    if (i < len && raw.value[i] == '+') {
        a->append = true;
        ++i;
    }
    ++i; // =
    a->value = (Str){.value = raw.value + i, .length = len - i + 1};
    a->compound = !a->has_sub && a->value.length > 2 && a->value.value[0] == '(' &&
                  a->value.value[a->value.length - 2] == ')';
}

static void assign_item_push(Expanded_Assign* restrict e, Assign_Item item, Arena* restrict scratch)
{
    arena_grow(scratch, e->items, e->count, e->capacity);
    e->items[e->count++] = item;
}

/* assign_expand_list
 * The words between the parentheses of NAME=(...): [sub]=value, or words expanded like arguments (split, globbed).
 * For an associative array [key]=value, or key value key value ... like bash 5.1.
 */
[[nodiscard]]
static bool assign_expand_list(Shell* restrict sh, Str text, Expanded_Assign* restrict e, Arena* restrict scratch)
{
    Lexemes lexemes = {0};
    lex(estrndup(text.value + 1, text.length - 3, scratch), &lexemes, scratch);

    Str pending_key = {0};
    for (size_t i = 0; i < lexemes.count; ++i) {
        if (lexemes.ops[i] == T_NEWLINE) {
            continue;
        }
        Str w = lexemes.strs[i];
        char* close = NULL;
        if (w.value[0] == '[') {
            char* set = strstr(w.value, "]=");
            char* append = strstr(w.value, "]+=");
            close = set && append ? (set < append ? set : append) : (set ? set : append);
        }
        if (close) {
            Assign_Item item = {.type = e->assoc ? ITEM_KEY : ITEM_INDEX, .append = close[1] == '+'};
            item.sub = estrndup(w.value + 1, (size_t)(close - w.value) - 1, scratch);
            if (e->assoc) { // a string, not arithmetic
                Str* key = word_expand_str(item.sub, WF_NONE, sh, scratch);
                if (!key) {
                    return false;
                }
                item.key = *key;
            }
            char* start = close + (item.append ? 3 : 2);
            Str* value = word_expand_str((Str){.value = start, .length = w.length - (size_t)(start - w.value)},
                                         WF_ASSIGNMENT, sh, scratch);
            if (!value) {
                return false;
            }
            item.value = *value;
            assign_item_push(e, item, scratch);
            continue;
        }
        if (e->assoc) {
            Str* word = word_expand_str(w, WF_NONE, sh, scratch);
            if (!word) {
                return false;
            }
            if (!pending_key.value) {
                pending_key = *word;
                continue;
            }
            assign_item_push(e, (Assign_Item){.type = ITEM_KEY, .key = pending_key, .value = *word}, scratch);
            pending_key = Str_Empty;
            continue;
        }
        Fields f = {0};
        if (!exec_expand_words(sh, &w, 1, &f, scratch)) {
            return false;
        }
        for (size_t k = 0; k < f.count; ++k) {
            assign_item_push(e, (Assign_Item){.type = ITEM_NEXT, .value = f.strs[k]}, scratch);
        }
    }
    if (pending_key.value) { // a key without its value: an empty value
        assign_item_push(e, (Assign_Item){.type = ITEM_KEY, .key = pending_key, .value = Str_Lit("")}, scratch);
    }

    for (size_t i = 0; i < e->count; ++i) { // after all the values, like bash
        if (e->items[i].type == ITEM_INDEX && !word_arith(e->items[i].sub, sh, scratch, &e->items[i].idx)) {
            return false;
        }
    }
    return true;
}

bool assign_expand(Shell* restrict sh, Str raw, bool assoc, Expanded_Assign* restrict out,
                   Arena* restrict scratch)
{
    Assign a;
    assign_parse(raw, &a, scratch);
    *out = (Expanded_Assign){.name = a.name, .append = a.append, .assoc = assoc, .shown = a.value};
    if (a.compound) {
        out->type = ASSIGN_LIST;
        return assign_expand_list(sh, a.value, out, scratch);
    }

    Str* key = NULL;
    if (a.has_sub && assoc) { // the key is a string, not arithmetic
        key = word_expand_str(a.sub, WF_NONE, sh, scratch);
        if (!key) {
            return false;
        }
    }
    Str* value = word_expand_str(a.value, WF_ASSIGNMENT, sh, scratch);
    if (!value) {
        return false;
    }
    out->value = *value;
    out->shown = *value;
    if (!a.has_sub) {
        out->type = ASSIGN_SCALAR;
        return true;
    }

    out->type = ASSIGN_ELEMENT;
    out->element =
        (Assign_Item){.type = key ? ITEM_KEY : ITEM_INDEX, .append = a.append, .sub = a.sub, .value = *value};
    if (key) {
        out->element.key = *key;
        return true;
    }
    return word_arith(a.sub, sh, scratch, &out->element.idx);
}

static void assign_store_key(Assoc* restrict m, Assign_Item* restrict item, Arena* restrict scratch)
{
    Str* old = item->append ? assoc_get(m, item->key) : NULL;
    assoc_set(m, item->key, old ? *estrcat(old, &item->value, scratch) : item->value);
}

/* assign_store_index
 * next: the index for an element without a subscript, moved to the one after this element.
 * Returns: false when the subscript is negative and before the start of the array (printed).
 */
[[nodiscard]]
static bool assign_store_index(Array* restrict arr, Assign_Item* restrict item, int64_t* restrict next,
                               Arena* restrict scratch)
{
    int64_t idx = item->type == ITEM_NEXT ? *next : item->idx;
    if (idx < 0) {
        idx += array_max(arr) + 1;
        if (idx < 0) {
            tty_fprintln(stderr, "ncsh: %s: bad array subscript", item->sub.value);
            return false;
        }
    }
    Str* old = item->append ? array_get(arr, idx) : NULL;
    array_set(arr, idx, old ? *estrcat(old, &item->value, scratch) : item->value);
    *next = idx + 1;
    return true;
}

/* assign_attributes
 * Change the values of an assignment to what the variable stores (declare -i, -l and -u). += is done here for them: it
 * adds to a number, and changes the case of the whole value.
 * Returns: false when a value isn't a valid expression (printed).
 */
[[nodiscard]]
static bool assign_attributes(Shell* restrict sh, Expanded_Assign* restrict e, Arena* restrict scratch)
{
    Var* var = vars_slot(sh->vars, vars_resolve(sh->vars, e->name));
    if (!var || (!var->attrs.integer && !var->attrs.lower && !var->attrs.upper)) {
        return true;
    }
    bool integer = var->attrs.integer;
    if (e->type == ASSIGN_LIST) {
        for (size_t i = 0; i < e->count; ++i) { // [sub]+=value: what it's added to can be in the same list
            if (!word_attributes(e->name, &e->items[i].value, sh, scratch)) {
                return false;
            }
        }
        return true;
    }

    Str* value = e->type == ASSIGN_SCALAR ? &e->value : &e->element.value;
    bool* append = e->type == ASSIGN_SCALAR ? &e->append : &e->element.append;
    Str old = {0};
    if (*append && var->type == V_STR) {
        old = var->val.s;
    }
    else if (*append && var->type == V_ARRAY) {
        int64_t idx = e->type == ASSIGN_SCALAR ? 0 : e->element.idx;
        Str* element = array_get(var->val.a, idx < 0 ? idx + array_max(var->val.a) + 1 : idx);
        old = element ? *element : old;
    }
    else if (*append && var->type == V_ASSOC) {
        Str* element = assoc_get(var->val.m, e->type == ASSIGN_SCALAR ? Str_Lit("0") : e->element.key);
        old = element ? *element : old;
    }
    if (old.length > 1) {
        *value = *estrcat(&old, integer ? estrcat(&Str_Lit("+"), value, scratch) : value, scratch);
    }
    *append = false;
    return word_attributes(e->name, value, sh, scratch);
}

bool assign_store(Shell* restrict sh, Expanded_Assign* restrict e, Arena* restrict scratch)
{
    if (!assign_attributes(sh, e, scratch)) {
        sh->status = EXIT_FAILURE;
        return false;
    }
    if (e->type == ASSIGN_SCALAR) {
        if (e->append ? !vars_append_str(sh, e->name, e->value, !e->fresh) : !vars_set_str(sh, e->name, e->value)) {
            sh->status = EXIT_FAILURE;
            return false;
        }
        return true;
    }

    bool clear = e->type == ASSIGN_LIST && !e->append;
    if (e->assoc) {
        Assoc* m = vars_assoc(sh, e->name, clear);
        if (!m) {
            sh->status = EXIT_FAILURE;
            return false;
        }
        if (e->type == ASSIGN_ELEMENT) {
            assign_store_key(m, &e->element, scratch);
            return true;
        }
        for (size_t i = 0; i < e->count; ++i) {
            assign_store_key(m, &e->items[i], scratch);
        }
        return true;
    }

    Array* arr = vars_array(sh, e->name, clear);
    if (!arr) {
        sh->status = EXIT_FAILURE;
        return false;
    }
    int64_t next = array_max(arr) + 1;
    if (e->type == ASSIGN_ELEMENT) {
        if (!assign_store_index(arr, &e->element, &next, scratch)) {
            sh->status = EXIT_FAILURE;
            return false;
        }
        return true;
    }
    for (size_t i = 0; i < e->count; ++i) {
        (void)assign_store_index(arr, &e->items[i], &next, scratch); // a bad subscript skips the element, like bash
    }
    return true;
}

/* exec_assign
 * Apply one assignment to the shell's variables.
 * Returns: false when expansion failed or the variable is readonly (printed).
 */
[[nodiscard]]
static bool exec_assign(Shell* restrict sh, Str raw, Arena* restrict scratch, Str* restrict shown)
{
    Assign a;
    assign_parse(raw, &a, scratch);
    Expanded_Assign e;
    if (!assign_expand(sh, raw, vars_assoc_get(sh->vars, a.name) != NULL, &e, scratch)) {
        return false;
    }
    *shown = e.shown;
    return assign_store(sh, &e, scratch);
}

int exec_assign_to(Shell* restrict sh, Str target, Str value, Arena* restrict scratch)
{
    size_t len = target.length - 1;
    size_t name_len = strcspn(target.value, "[");
    Expanded_Assign e = {.name = estrndup(target.value, name_len, scratch), .value = value};
    if (!scan_is_name(e.name)) {
        return 2;
    }
    e.assoc = vars_assoc_get(sh->vars, e.name) != NULL;
    if (name_len < len) { // NAME[sub]
        if (target.value[len - 1] != ']' || len - name_len < 3) {
            return 2;
        }
        Str sub = estrndup(target.value + name_len + 1, len - name_len - 2, scratch);
        e.type = ASSIGN_ELEMENT;
        e.element = (Assign_Item){.type = e.assoc ? ITEM_KEY : ITEM_INDEX, .sub = sub, .key = sub, .value = value};
        if (!e.assoc && !word_arith(sub, sh, scratch, &e.element.idx)) {
            return EXIT_FAILURE;
        }
    }
    return assign_store(sh, &e, scratch) ? EXIT_SUCCESS : EXIT_FAILURE;
}

/* Functions */

#define FUNC_ENV_SUFFIX "%%"

void func_unexport(Func* restrict func)
{
    if (!func->exported) {
        return;
    }
    func->exported = false;
    char* key = heap_malloc(func->name.length + sizeof(FUNC_ENV_PREFIX FUNC_ENV_SUFFIX), char);
    sprintf(key, "%s%s%s", FUNC_ENV_PREFIX, func->name.value, FUNC_ENV_SUFFIX);
    unsetenv(key);
    free(key);
}

void func_export(Func* restrict func, Arena scratch)
{
    bool group = func->body->type == N_GROUP;
    const char* source = ast_source(func->body, &scratch);
    size_t key_size = func->name.length + sizeof(FUNC_ENV_PREFIX FUNC_ENV_SUFFIX);
    char* key = arena_malloc(&scratch, key_size, char);
    snprintf(key, key_size, "%s%s%s", FUNC_ENV_PREFIX, func->name.value, FUNC_ENV_SUFFIX);
    size_t size = strlen(source) + sizeof("() { \n}");
    char* value = arena_malloc(&scratch, size, char);
    snprintf(value, size, "() %s%s%s", group ? "" : "{ ", source, group ? "" : "\n}");
    setenv(key, value, 1);
    func->exported = true;
}

Func* func_find(Shell* restrict sh, Str name)
{
    Func** func = hash_get(&sh->funcs, name);
    return func ? *func : NULL;
}

static void func_remove(Func* restrict func)
{
    func_unexport(func);
    func->removed = true;
    if (!func->running) {
        free(func);
    }
}

bool exec_is_function(Shell* restrict shell, Str name)
{
    return func_find(shell, name) != NULL;
}

void exec_unset_function(Shell* restrict shell, Str name)
{
    Func* func = func_find(shell, name);
    if (func) {
        (void)hash_remove(&shell->funcs, name); // first: name can be the function's own
        func_remove(func);
    }
}

void exec_free(Shell* restrict shell)
{
    for (int i = 0; i < 66; ++i) {
        trap_forget(shell, i);
    }
    jobs_clear(&shell->pcs);
    more_free(shell);
    free(shell->frames);
    shell->frames = NULL;
    shell->frames_count = shell->frames_capacity = 0;
    Func** funcs = shell->funcs.values;
    for (size_t i = 0; i < shell->funcs.count; ++i) {
        free(funcs[i]);
    }
    hash_free(&shell->funcs);
}

static void func_define(Shell* restrict sh, Str name, Node* restrict body, Arena scratch)
{
    // copied twice: first in scratch, to know how much memory it takes. At the same alignment, for the same padding
    constexpr size_t align = alignof(max_align_t);
    scratch.start += (align - (uintptr_t)scratch.start % align) % align;
    Arena measure = scratch;
    (void)arena_malloc(&measure, 1, Func);
    (void)estrdup(&name, &measure);
    (void)ast_copy(body, &measure);
    size_t size = (size_t)(measure.start - scratch.start);

    char* block = heap_malloc(size, char);
    Arena memory = {.start = block, .end = block + size};
    Func* func = arena_malloc(&memory, 1, Func); // first: it's the block, for free
    func->name = *estrdup(&name, &memory);
    func->body = ast_copy(body, &memory);

    if (!sh->funcs.value_size) {
        sh->funcs = Hash_Of(Func*);
    }
    Func** known = hash_add_or_get(&sh->funcs, name);
    Func* old = *known;
    *known = func;
    if (old) {
        bool exported = old->exported;
        func_remove(old);
        if (exported) {
            func_export(func, scratch);
        }
    }
}

void exec_functions_import(Shell* restrict shell, Arena scratch)
{
    constexpr size_t prefix = sizeof(FUNC_ENV_PREFIX) - 1;
    constexpr size_t suffix = sizeof(FUNC_ENV_SUFFIX) - 1;
    for (char** e = environ; *e; ++e) { // func_define doesn't change the environment: none is exported yet
        const char* eq = strchr(*e, '=');
        size_t key = eq ? (size_t)(eq - *e) : 0;
        if (key <= prefix + suffix || memcmp(*e, FUNC_ENV_PREFIX, prefix) ||
            memcmp(eq - suffix, FUNC_ENV_SUFFIX, suffix) || strncmp(eq + 1, "() {", 4)) {
            continue;
        }
        Arena memory = scratch;
        size_t name_len = key - prefix - suffix;
        size_t len = name_len + 1 + strlen(eq + 1);
        char* text = arena_malloc(&memory, len + 1, char);
        snprintf(text, len + 1, "%.*s %s", (int)name_len, *e + prefix, eq + 1);
        Lexemes lexemes = {0};
        lex((Str){.value = text, .length = len + 1}, &lexemes, &memory);
        Parser_Output parsed = parse(&lexemes, &memory);
        // only a definition: nothing in the value runs now
        if (parsed.parser_errno || lexemes.too_long || parsed.root->type != N_FUNC ||
            parsed.root->func.name.length != name_len + 1) {
            tty_fprintln(stderr, "ncsh: error importing function definition for `%.*s'", (int)name_len, *e + prefix);
            continue;
        }
        func_define(shell, parsed.root->func.name, parsed.root->func.body, memory);
        func_find(shell, parsed.root->func.name)->exported = true;
    }
}

/* frames_push, frames_pop
 * A function or a sourced file that runs, for $FUNCNAME.
 */
static void frames_push(Shell* restrict sh, const char* restrict name, bool function)
{
    if (sh->frames_count == sh->frames_capacity) {
        size_t capacity = sh->frames_capacity ? sh->frames_capacity * 2 : 16;
        const char** frames = heap_malloc(capacity, const char*);
        if (sh->frames_count) {
            memcpy(frames, sh->frames, sh->frames_count * sizeof(const char*));
        }
        free(sh->frames);
        sh->frames = frames;
        sh->frames_capacity = capacity;
    }
    sh->frames[sh->frames_count++] = name;
    sh->frames_funcs += function;
}

static void frames_pop(Shell* restrict sh, bool function)
{
    --sh->frames_count;
    sh->frames_funcs -= function;
}

void exec_script_frame(Shell* restrict shell)
{
    frames_push(shell, "main", false);
}

/* Redirections */

typedef struct {
    struct {
        int fd;
        int saved; // a copy of the original, -1 when fd wasn't open
    } fds[16];
    size_t count;
} Redir_Save;

static void redir_save_fd(Redir_Save* restrict save, int fd)
{
    if (!save) {
        return;
    }
    for (size_t i = 0; i < save->count; ++i) {
        if (save->fds[i].fd == fd) {
            return;
        }
    }
    if (save->count >= sizeof(save->fds) / sizeof(save->fds[0])) {
        return;
    }
    int saved = fcntl(fd, F_DUPFD_CLOEXEC, 10);
    save->fds[save->count].fd = fd;
    save->fds[save->count].saved = saved;
    ++save->count;
}

static void redirs_restore(Redir_Save* restrict save)
{
    fflush(stdout);
    fflush(stderr);
    for (size_t i = save->count; i-- > 0;) {
        if (save->fds[i].saved >= 0) {
            dup2(save->fds[i].saved, save->fds[i].fd);
            close(save->fds[i].saved);
        }
        else {
            close(save->fds[i].fd);
        }
    }
    save->count = 0;
}

/* redir_move
 * Put the open file descriptor fd on target.
 */
static void redir_move(int fd, int target, Redir_Save* restrict save)
{
    if (fd == target) {
        return;
    }
    redir_save_fd(save, target);
    dup2(fd, target);
    close(fd);
}

/* redir_content
 * A here-document or here-string: a file descriptor to read the text from. A pipe when it fits, a temporary file
 * otherwise (writing more than the pipe holds would block).
 */
[[nodiscard]]
static int redir_content(Str text)
{
    size_t len = text.length ? text.length - 1 : 0;
    if (len < 60000) {
        int fds[2];
        if (pipe(fds)) {
            return -1;
        }
        (void)tty_dwrite(fds[1], text.value, len);
        close(fds[1]);
        return fds[0];
    }

    char path[] = "/tmp/ncsh-heredoc-XXXXXX";
    int fd = mkstemp(path);
    if (fd < 0) {
        return -1;
    }
    unlink(path);
    (void)tty_dwrite(fd, text.value, len);
    lseek(fd, 0, SEEK_SET);
    return fd;
}

[[nodiscard]]
static bool redir_is_fd_number(const char* restrict s, int* restrict fd)
{
    if (!*s) {
        return false;
    }
    int n = 0;
    for (; *s; ++s) {
        if (*s < '0' || *s > '9' || n > 100000) {
            return false;
        }
        n = n * 10 + (*s - '0');
    }
    *fd = n;
    return true;
}

/* redir_store
 * {NAME}>file: put the open file descriptor fd on a free one, and its number in NAME. It stays open after the command.
 * Returns: false on an error (printed).
 */
[[nodiscard]]
static bool redir_store(Exec* restrict ex, Str name, int fd, Redir_Save* restrict save)
{
    int high = fcntl(fd, F_DUPFD, 10);
    close(fd);
    if (high < 0) {
        tty_perror("ncsh: redirection");
        return false;
    }
    if (!vars_set_num(ex->sh, name, high)) {
        tty_fprintln(stderr, "ncsh: %s: cannot assign fd to variable", name.value);
        close(high);
        return false;
    }
    if (save && ex->sh->shopt[SHOPT_VARREDIR_CLOSE] && save->count < sizeof(save->fds) / sizeof(save->fds[0])) {
        save->fds[save->count].fd = high; // closed when the command is done
        save->fds[save->count++].saved = -1;
    }
    return true;
}

/* redir_place
 * Put the open file descriptor fd where the redirection wants it.
 */
[[nodiscard]]
static bool redir_place(Exec* restrict ex, Redir* restrict r, int fd, Redir_Save* restrict save)
{
    if (r->var.value) {
        return redir_store(ex, r->var, fd, save);
    }
    redir_move(fd, r->fd, save);
    return true;
}

/* redirs_apply
 * Apply the redirections in order. save (NULL in a child that's about to exec) gets what's needed to undo them.
 * Returns: false on an error (printed).
 */
[[nodiscard]]
static bool redirs_apply(Exec* restrict ex, Redir* restrict redirs, Arena* restrict scratch, Redir_Save* restrict save)
{
    fflush(stdout);
    fflush(stderr);
    for (Redir* r = redirs; r; r = r->next) {
        Str target = r->target;
        if (r->type == R_HEREDOC) {
            if (!r->quoted) {
                Str* body = word_expand_heredoc(target, ex->sh, scratch);
                if (!body) {
                    return false;
                }
                target = *body;
            }
            int fd = redir_content(target);
            if (fd < 0) {
                tty_perror("ncsh: here-document");
                return false;
            }
            if (!redir_place(ex, r, fd, save)) {
                return false;
            }
            continue;
        }

        Str* expanded = word_expand_str(target, WF_NONE, ex->sh, scratch);
        if (!expanded) {
            return false;
        }
        target = *expanded;

        if (r->type == R_HERESTRING) {
            int fd = redir_content(*estrcat(&target, &Str_Lit("\n"), scratch));
            if (fd < 0) {
                tty_perror("ncsh: here-string");
                return false;
            }
            if (!redir_place(ex, r, fd, save)) {
                return false;
            }
            continue;
        }

        if (r->type == R_DUP_IN || r->type == R_DUP_OUT) {
            int from;
            if (estrcmp(target, Str_Lit("-")) && r->var.value) { // {NAME}>&- closes $NAME
                Var* var = vars_get(ex->sh->vars, r->var);
                if (!var || var->type != V_STR || !redir_is_fd_number(var->val.s.value, &from)) {
                    tty_fprintln(stderr, "ncsh: %s: not a file descriptor", r->var.value);
                    return false;
                }
                close(from);
                continue;
            }
            if (estrcmp(target, Str_Lit("-"))) { // n>&- closes n
                redir_save_fd(save, r->fd);
                close(r->fd);
                continue;
            }
            if (redir_is_fd_number(target.value, &from)) {
                if (fcntl(from, F_GETFD) < 0) {
                    tty_fprintln(stderr, "ncsh: %s: bad file descriptor", target.value);
                    return false;
                }
                if (r->var.value) {
                    int copy = dup(from);
                    if (copy < 0 || !redir_store(ex, r->var, copy, save)) {
                        return false;
                    }
                }
                else if (from != r->fd) {
                    redir_save_fd(save, r->fd);
                    dup2(from, r->fd);
                }
                continue;
            }
            if (r->type == R_DUP_IN || r->fd != 1) {
                tty_fprintln(stderr, "ncsh: %s: ambiguous redirect", target.value);
                return false;
            }
            // >&file is &>file, like bash
        }

        if (r->type == R_OUT && ex->sh->opt.noclobber) { // set -C: > doesn't overwrite a file, >| does
            struct stat st;
            if (!stat(target.value, &st) && S_ISREG(st.st_mode)) {
                tty_fprintln(stderr, "ncsh: %s: cannot overwrite existing file", target.value);
                return false;
            }
        }

        int flags;
        switch (r->type) {
        case R_IN: flags = O_RDONLY; break;
        case R_INOUT: flags = O_RDWR | O_CREAT; break;
        case R_APPEND:
        case R_APPEND_ERR: flags = O_WRONLY | O_CREAT | O_APPEND; break;
        default: flags = O_WRONLY | O_CREAT | O_TRUNC; break;
        }
        int fd = open(target.value, flags, 0666);
        if (fd < 0) {
            tty_fprintln(stderr, "ncsh: %s: %s", target.value, strerror(errno));
            return false;
        }
        if (r->type == R_OUT_ERR || r->type == R_APPEND_ERR || r->type == R_DUP_OUT) {
            redir_save_fd(save, STDERR_FILENO);
            dup2(fd, STDERR_FILENO);
            redir_move(fd, STDOUT_FILENO, save);
        }
        else if (!redir_place(ex, r, fd, save)) {
            return false;
        }
    }
    return true;
}

/* Processes */

void fg_begin(Exec* restrict ex, Fg* restrict fg)
{
    fflush(stdout);
    fflush(stderr);
    fg->active = exec_job_control(ex);
    if (!fg->active) {
        return;
    }
    sigset_t block;
    sigemptyset(&block);
    sigaddset(&block, SIGINT);
    sigaddset(&block, SIGQUIT);
    sigprocmask(SIG_BLOCK, &block, &fg->old_mask);
    fg->has_modes = !tcgetattr(STDIN_FILENO, &fg->modes);
}

void fg_end(Exec* restrict ex, Fg* restrict fg)
{
    vm_child_pid = 0;
    if (!fg->active) {
        return;
    }
    tcsetpgrp(STDIN_FILENO, ex->sh->pgid);
    if (fg->has_modes) {
        tcsetattr(STDIN_FILENO, TCSADRAIN, &fg->modes);
    }

    // the job has its own process group: a SIGINT that arrived here was for the shell, it's delivered now
    sigprocmask(SIG_SETMASK, &fg->old_mask, NULL);
}

/* exec_fork
 * Fork a process for part of a job. pgid is the job's process group, 0 to start a new one (job control only).
 * Returns: like fork. In the child, ex is marked as forked.
 */
[[nodiscard]]
static pid_t exec_fork(Exec* restrict ex, Fg* restrict fg, pid_t pgid)
{
    pid_t pid = exec_fork_shell(ex->sh, true);
    if (pid < 0) {
        tty_perror("ncsh: Error when forking process");
        return pid;
    }
    if (pid == 0) {
        if (fg && fg->active) {
            setpgid(0, pgid);
            sigprocmask(SIG_SETMASK, &fg->old_mask, NULL); // after the handlers are reset: a Ctrl-C until now ends it
        }
        ex->forked = true;
        return 0;
    }
    if (fg && fg->active) {
        setpgid(pid, pgid ? pgid : pid);
    }
    return pid;
}

void watch_forget()
{
    watch.pid = 0;
}

#ifdef __linux__
static void watch_handler([[maybe_unused]] int sig)
{
    *watch.interrupted = 1;
}

static void watch_start()
{
    if (!watch.interrupted) {
        void* shared =
            mmap(NULL, sizeof(*watch.interrupted), PROT_READ | PROT_WRITE, MAP_SHARED | MAP_ANONYMOUS, -1, 0);
        if (shared == MAP_FAILED) {
            return;
        }
        watch.interrupted = shared;
    }
    *watch.interrupted = 0;
    pid_t shell = getpid();
    sigset_t all, old;
    sigfillset(&all);
    sigprocmask(SIG_SETMASK, &all, &old);
    pid_t pid = fork();
    if (!pid) {
        prctl(PR_SET_PDEATHSIG, SIGKILL); // ends with the shell
        if (getppid() != shell) {
            _exit(0);
        }
        // the pipes and files the shell has open aren't kept open by it
        if (syscall(SYS_close_range, 0U, ~0U, 0U)) {
            for (int fd = 0; fd < 1024; ++fd) {
                close(fd);
            }
        }
        for (int sig = 1; sig < 65; ++sig) {
            signal(sig, sig == SIGINT ? watch_handler : SIG_IGN);
        }
        sigdelset(&all, SIGINT);
        while (true) {
            sigsuspend(&all);
        }
    }
    sigprocmask(SIG_SETMASK, &old, NULL);
    watch.pid = pid > 0 ? pid : 0;
}

/* watch_handles_sigint
 * Whether a process that ended, but wasn't waited for, catches or ignores SIGINT.
 */
[[nodiscard]]
static bool watch_handles_sigint(pid_t pid)
{
    char path[64];
    snprintf(path, sizeof(path), "/proc/%d/status", (int)pid);
    FILE* file = fopen(path, "r");
    if (!file) {
        return false;
    }
    char line[256];
    unsigned long long handled = 0, mask;
    while (fgets(line, sizeof(line), file)) {
        if (sscanf(line, "SigIgn: %llx", &mask) == 1 || sscanf(line, "SigCgt: %llx", &mask) == 1) {
            handled |= mask;
        }
    }
    fclose(file);
    return handled & (1ULL << (SIGINT - 1));
}
#endif

static void watch_stop()
{
    watch.jobs = 0;
    if (watch.pid) {
        kill(watch.pid, SIGKILL);
        while (waitpid(watch.pid, NULL, 0) == -1 && errno == EINTR)
            ;
        watch.pid = 0;
    }
}

/* watch_job
 * A foreground job with the process group pgid starts.
 */
static void watch_job([[maybe_unused]] Exec* restrict ex, [[maybe_unused]] pid_t pgid)
{
#ifdef __linux__
    if (ex->loop_depth && ++watch.jobs > WATCH_AFTER_JOBS && !watch.pid) {
        watch_start();
    }
    if (watch.pid) {
        (void)setpgid(watch.pid, pgid);
    }
#endif
}

/* watch_interrupted
 * Wait until pid ended or stopped, without reaping it. Returns: whether Ctrl-C was pressed while it ran, and it didn't
 * handle that.
 */
[[nodiscard]]
static bool watch_interrupted([[maybe_unused]] pid_t pid)
{
#ifdef __linux__
    if (watch.pid) {
        siginfo_t info;
        while (waitid(P_PID, (id_t)pid, &info, WEXITED | WSTOPPED | WNOWAIT) == -1 && errno == EINTR)
            ;
        if (*watch.interrupted) {
            *watch.interrupted = 0;
            return !watch_handles_sigint(pid);
        }
    }
#endif
    return false;
}

static void job_source_text(Job_Source* restrict src, char* restrict out, size_t size, Arena* restrict scratch)
{
    if (src && src->node) {
        snprintf(out, size, "%s", ast_text(src->node, scratch));
        return;
    }
    size_t n = 0;
    out[0] = 0;
    for (size_t i = 0; src && i < src->argc && n + 1 < size; ++i) {
        n += (size_t)snprintf(out + n, size - n, "%s%s", i ? " " : "", src->argv[i].value);
    }
}

int exec_wait_job(Exec* restrict ex, Fg* restrict fg, pid_t* restrict pids, size_t count,
                  Job_Source* restrict src, Job* restrict resumed, Arena scratch)
{
    if (fg->active) {
        watch_job(ex, resumed && resumed->pgid ? resumed->pgid : pids[0]);
        tcsetpgrp(STDIN_FILENO, resumed && resumed->pgid ? resumed->pgid : pids[0]);
        vm_child_pid = -(resumed && resumed->pgid ? resumed->pgid : pids[0]);
    }
    else {
        vm_child_pid = pids[count - 1];
    }

    sigint_during_job = 0;
    count = count < JOB_MAX_PROCS ? count : JOB_MAX_PROCS;
    int raw[JOB_MAX_PROCS] = {0};
    bool done[JOB_MAX_PROCS] = {0};
    if (resumed) {
        for (size_t i = 0; i < count; ++i) {
            done[i] = resumed->done[i];
            raw[i] = resumed->status[i];
        }
    }
    int stop_signal = 0;
    for (size_t i = 0; i < count && !stop_signal; ++i) {
        if (done[i] || pids[i] <= 0) {
            continue;
        }
        if (fg->active && watch_interrupted(pids[i]) && ex->loop_depth) {
            shell_interrupted = 1;
        }
        while (true) {
            int st = 0;
            pid_t r = waitpid(pids[i], &st, WUNTRACED);
            if (r == -1) {
                if (errno == EINTR) {
                    if (shell_terminating) { // the shell doesn't wait for the job, like bash
                        return 128 + shell_terminating;
                    }
                    continue;
                }
                done[i] = true;
                raw[i] = 0;
                break;
            }
            if (WIFSTOPPED(st)) {
                if (!fg->active) {
                    continue; // no job control: keep waiting
                }
                stop_signal = WSTOPSIG(st);
                break;
            }
            done[i] = true;
            raw[i] = st;
            break;
        }
    }

    if (stop_signal) { // Ctrl-Z: the job goes in the table, stopped
        Processes* pcs = &ex->sh->pcs;
        Job* job = resumed;
        if (!job) {
            char text[256];
            job_source_text(src, text, sizeof(text), &scratch);
            job = jobs_add(pcs, pids[0], pids, count, text, JOB_STOPPED);
        }
        if (job) {
            for (size_t i = 0; i < count; ++i) {
                job->done[i] = done[i];
                job->status[i] = raw[i];
                job->stopped[i] = !done[i];
            }
            job->state = JOB_STOPPED;
            job->has_tmodes = !tcgetattr(STDIN_FILENO, &job->tmodes);
            pcs->previous = pcs->current != job->number ? pcs->current : pcs->previous;
            pcs->current = job->number;
            tty_print("\n");
            jobs_print(pcs, job, stdout, false);
        }
        ex->sh->pipestatus[0] = 128 + stop_signal;
        ex->sh->pipestatus_count = 1;
        return 128 + stop_signal;
    }
    if (resumed) {
        jobs_remove(&ex->sh->pcs, resumed);
    }

    // the status of the last command, or with set -o pipefail of the last one that failed
    int status = 0;
    size_t max = sizeof(ex->sh->pipestatus) / sizeof(ex->sh->pipestatus[0]);
    ex->sh->pipestatus_count = count < max ? count : max;
    for (size_t i = 0; i < count; ++i) {
        int s = WIFEXITED(raw[i]) ? WEXITSTATUS(raw[i]) : WIFSIGNALED(raw[i]) ? 128 + WTERMSIG(raw[i]) : EXIT_FAILURE;
        if (pids[i] <= 0) {
            s = EXIT_FAILURE;
        }
        // Ctrl-C: like bash, it ends the line. With a trap for INT it only ends loops.
        if (fg->active && WIFSIGNALED(raw[i]) && WTERMSIG(raw[i]) == SIGINT &&
            (!ex->sh->traps[SIGINT].value || ex->loop_depth)) {
            shell_interrupted = 1;
        }
        else if (sigint_during_job && WIFSIGNALED(raw[i]) && WTERMSIG(raw[i]) == SIGINT) {
            shell_terminating = SIGINT;
            shell_interrupted = 1;
        }
        if (i < max) {
            ex->sh->pipestatus[i] = s; // $PIPESTATUS
        }
        if (ex->sh->opt.pipefail) {
            status = s ? s : status;
        }
        else if (i == count - 1) {
            status = s;
        }
    }
    return status;
}

/* exec_child_exit
 * End a forked child with status, without running the parent's atexit handlers.
 */
[[noreturn]]
static void exec_child_exit(int status)
{
    fflush(stdout);
    fflush(stderr);
    coverage_dump();
    exec_end_by_signal();
    _exit(exec_status_normalize(status));
}

/* exec_child_run
 * Run a command in a forked child, and end it: a part of a pipeline, a subshell, or a background job.
 */
[[noreturn]]
static void exec_child_run(Exec* restrict ex, Node* restrict n, Arena scratch)
{
    if (n->type == N_SUBSHELL) { // the child is already the subshell: $! and signals are for what runs
        if (!redirs_apply(ex, n->redirs, &scratch, NULL)) {
            exec_child_exit(EXIT_FAILURE);
        }
        ex->loop_depth = 0;
        n = n->one.child;
    }
    int status = n->type == N_CMD ? exec_simple(ex, n, scratch, true) : exec_node(ex, n, scratch);
    Shell* sh = ex->sh;
    if (!sh->exit_requested) {
        sh->status = exec_status_normalize(status);
    }
    exec_exit_trap(sh, scratch); // (trap ... EXIT; ...): when the subshell ends
    exec_child_exit(sh->status);
}

/* exec_replace
 * Replace the process with the command. path is where the program is, NULL to look for argv[0].
 * Returns: only when that failed (printed). 127 when it can't be found, 126 when it can't be run, like other shells.
 */
[[nodiscard]]
static int exec_replace(Str* restrict argv, size_t argc, const char* restrict path, Arena* restrict scratch)
{
    watch_stop(); // exec: the program would have it as a child
    char** args = estrtoarr(argv, argc, scratch);
    if (!args || !*args) {
        return EXIT_FAILURE;
    }
#ifdef NCSH_FUZZ_NO_EXEC
    (void)path;
    return 127; // fuzzers run their input: never as commands on the machine
#else
    coverage_dump();
    execvp(path ? path : *args, args);
    int exec_errno = errno;
    // not found in PATH (an entry that isn't a directory gives ENOTDIR), like bash
    bool not_found = exec_errno == ENOENT || (exec_errno == ENOTDIR && !strchr(*args, '/'));
    if (not_found && !strchr(*args, '/')) {
        tty_fprintln(stderr, "ncsh: %s: command not found", *args);
    }
    else {
        tty_fprintln(stderr, "ncsh: %s: %s", *args, strerror(exec_errno));
    }
    return not_found ? 127 : 126;
#endif /* NCSH_FUZZ_NO_EXEC */
}

/* exec_builtin_exec
 * exec [-cl] [-a NAME] COMMAND [ARGS]: the program replaces the shell. -a: its $0, -l: with a - before it like a login
 * shell, -c: without an environment. When it can't run, a script ends and the interactive shell goes on.
 */
[[nodiscard]]
static int exec_builtin_exec(Exec* restrict ex, Str* restrict argv, size_t argc, Arena* restrict scratch)
{
    bool clear = false, login = false;
    Str name = {0};
    Builtin_Options o = {.argv = argv, .argc = argc, .letters = "cla:", .next = 1};
    for (char c; (c = builtin_options_next(&o));) {
        switch (c) {
        case 'c': clear = true; break;
        case 'l': login = true; break;
        default: name = o.value; break; // a
        }
    }
    if (o.failed) {
        return 2;
    }
    size_t i = o.next;
    if (i >= argc) { // only redirections: they stay, handled by exec_command
        return EXIT_SUCCESS;
    }

    Str* args = arena_malloc(scratch, argc - i + 1, Str);
    memcpy(args, argv + i, (argc - i) * sizeof(Str));
    const char* path = find_in_path(args[0].value, scratch);
    path = path ? path : args[0].value;
    if (name.value) {
        args[0] = name;
    }
    if (login) {
        args[0] = *estrcat(&Str_Lit("-"), &args[0], scratch);
    }

    // the program takes the shell's place: it isn't one level deeper. Undone when it can't run
    const char* level = ex->forked ? NULL : getenv("SHLVL"); // a subshell counts
    char* old_level = level ? estrdup(&Str_Get((char*)level), scratch)->value : NULL;
    if (old_level) {
        setenv("SHLVL", estrnum(strtol(old_level, NULL, 10) - 1, scratch).value, 1);
    }
    fflush(stdout);
    fflush(stderr);
    char** old_environ = environ;
    char* empty[] = {NULL};
    if (clear) {
        environ = empty;
    }
    int status = exec_replace(args, argc - i, path, scratch);
    environ = old_environ;
    if (old_level) {
        setenv("SHLVL", old_level, 1);
    }
    if (!ex->sh->interactive && !ex->sh->shopt[SHOPT_EXECFAIL]) {
        ex->sh->status = status;
        ex->sh->exit_requested = true;
    }
    return status;
}

/* exec_builtin_suspend
 * suspend [-f]: stop the shell, until the one that started it continues it. -f also when it's a login shell.
 */
[[nodiscard]]
static int exec_builtin_suspend(Exec* restrict ex, Str* restrict argv, size_t argc, Arena*)
{
    Shell* sh = ex->sh;
    bool force = argc > 1 && estrcmp(argv[1], Str_Lit("-f"));
    if (argc > 1 && !force) {
        tty_fprintln(stderr, "ncsh: suspend: %s: invalid option", argv[1].value);
        return 2;
    }
    if (!sh->interactive || sh->no_job_control || ex->forked) {
        tty_fprintln(stderr, "ncsh: suspend: cannot suspend: no job control");
        return EXIT_FAILURE;
    }
    if (sh->shopt[SHOPT_LOGIN_SHELL] && !force) {
        tty_fprintln(stderr, "ncsh: suspend: cannot suspend a login shell");
        return EXIT_FAILURE;
    }
    kill(0, SIGSTOP);
    tcsetpgrp(STDIN_FILENO, sh->pgid); // continued: with the terminal, it's the other shell's until now
    return EXIT_SUCCESS;
}

[[nodiscard]]
static bool exec_parse_count(Str* restrict argv, size_t argc, const char* restrict name, int* restrict n)
{
    *n = 1;
    if (argc < 2) {
        return true;
    }
    char* end;
    long v = strtol(argv[1].value, &end, 10);
    if (*end || end == argv[1].value || v < 1) {
        tty_fprintln(stderr, "ncsh: %s: %s: loop count out of range", name, argv[1].value);
        return false;
    }
    *n = v > 100000 ? 100000 : (int)v;
    return true;
}

[[nodiscard]]
static int exec_builtin_loop_control(Exec* restrict ex, Str* restrict argv, size_t argc, Arena*)
{
    int n;
    if (!exec_parse_count(argv, argc, argv[0].value, &n)) {
        return EXIT_FAILURE;
    }
    if (!ex->loop_depth) {
        // like bash: only meaningful in a loop, otherwise a no-op
        return EXIT_SUCCESS;
    }
    if (n > ex->loop_depth) {
        n = ex->loop_depth;
    }
    if (estrcmp(argv[0], Str_Lit("break"))) {
        ex->breaks = n;
    }
    else {
        ex->continues = n;
    }
    return EXIT_SUCCESS;
}

[[nodiscard]]
static int exec_builtin_return(Exec* restrict ex, Str* restrict argv, size_t argc, Arena*)
{
    int status = ex->sh->status;
    if (argc > 1) {
        char* end;
        long v = strtol(argv[1].value, &end, 10);
        if (*end || end == argv[1].value) {
            tty_fprintln(stderr, "ncsh: return: %s: numeric argument required", argv[1].value);
            status = 2;
        }
        else {
            status = (int)(v & 0xFF);
        }
    }
    if (!ex->func_depth) {
        tty_fprintln(stderr, "ncsh: return: can only `return' from a function or sourced script");
        return EXIT_FAILURE;
    }
    ex->returning = true;
    ex->return_status = status;
    return status;
}

[[nodiscard]]
static int exec_builtin_eval(Exec* restrict ex, Str* restrict argv, size_t argc, Arena* restrict scratch)
{
    if (argc < 2) {
        return EXIT_SUCCESS;
    }
    Str* joined = estrsjoin(argv + 1, argc - 1, ' ', scratch);
    if (!joined) {
        return EXIT_SUCCESS;
    }
    return exec_source_text(ex, *joined, ex->sh->lineno, *scratch);
}

[[nodiscard]]
static int exec_builtin_source(Exec* restrict ex, Str* restrict argv, size_t argc, Arena* restrict scratch)
{
    if (argc < 2) {
        tty_fprintln(stderr, "ncsh: %s: filename argument required", argv[0].value);
        return 2;
    }
    const char* path = argv[1].value;
    char* found = NULL;
    if (!strchr(path, '/') && ex->sh->shopt[SHOPT_SOURCEPATH]) { // like bash: search PATH, then the current directory
        const char* env_path = getenv("PATH");
        if (env_path) {
            size_t plen = strlen(path);
            const char* p = env_path;
            while (*p && !found) {
                const char* colon = strchr(p, ':');
                size_t dlen = colon ? (size_t)(colon - p) : strlen(p);
                char* candidate = arena_malloc(scratch, dlen + plen + 2, char);
                memcpy(candidate, p, dlen);
                candidate[dlen] = '/';
                memcpy(candidate + dlen + 1, path, plen + 1);
                if (dlen && !access(candidate, R_OK)) {
                    found = candidate;
                }
                p = colon ? colon + 1 : p + dlen;
            }
        }
    }
    FILE* f = fopen(found ? found : path, "r");
    if (!f) {
        tty_fprintln(stderr, "ncsh: %s: %s", path, strerror(errno));
        return EXIT_FAILURE;
    }
    Str_Buffer text = {.arena = scratch};
    bool read = sbuf_read(&text, f);
    int read_errno = errno;
    fclose(f);
    if (!read) {
        tty_fprintln(stderr, "ncsh: %s: %s", path, strerror(read_errno));
        return EXIT_FAILURE;
    }

    // arguments after the file are its positional parameters while it runs
    Params_Save saved = {0};
    if (argc > 2) {
        saved = params_replace(ex->sh, argv + 2, argc - 2);
    }
    ++ex->func_depth; // return works in a sourced file
    frames_push(ex->sh, "source", false);
    int status = exec_source_text(ex, sbuf_str(&text), 1, *scratch);
    frames_pop(ex->sh, false);
    --ex->func_depth;
    if (ex->returning) {
        ex->returning = false;
        status = ex->return_status;
    }
    if (argc > 2) {
        if (ex->sh->params_set && !ex->locals) { // like bash: set -- in the file stays, except in a function
            free(saved.owned);
        }
        else {
            params_restore(ex->sh, saved);
        }
    }
    return status;
}

static const Str exec_reserved_words[] = {
    Str_Init("if"), Str_Init("then"), Str_Init("else"), Str_Init("elif"), Str_Init("fi"), Str_Init("do"),
    Str_Init("done"), Str_Init("while"), Str_Init("until"), Str_Init("for"), Str_Init("in"), Str_Init("case"),
    Str_Init("esac"), Str_Init("{"), Str_Init("}"), Str_Init("!"), Str_Init("[["), Str_Init("]]"),
    Str_Init("function"), Str_Init("select"), Str_Init("time"), Str_Init("coproc"),
};

/* type_programs
 * The programs named name in $PATH: the first, or all of them. style: as type prints it, see exec_builtin_type.
 * Returns: how many.
 */
[[nodiscard]]
static size_t type_programs(Exec* restrict ex, Str name, char style, bool all, Arena* restrict scratch)
{
    const char* hashed = all ? NULL : program_path(ex->sh, name);
    size_t count = 0;
    const char* rest = strchr(name.value, '/') ? NULL : getenv("PATH");
    while (true) {
        const char* path = hashed ? hashed : find_in_path_list(name.value, &rest, scratch);
        if (!path) {
            return count;
        }
        ++count;
        if (style == 't') {
            tty_println("file");
        }
        else if (style) {
            tty_println("%s", path);
        }
        else if (hashed) {
            tty_println("%s is hashed (%s)", name.value, path);
        }
        else {
            tty_println("%s is %s", name.value, path);
        }
        if (!all || !rest) {
            return count;
        }
    }
}

/* exec_builtin_type
 * type [-afptP] NAME...: what NAME is as a command. -t: only alias, keyword, function, builtin or file. -p: only the
 * path, when it's a program. -P: the path, also when it's something else too. -a: all it is, -f: without functions.
 */
[[nodiscard]]
static int exec_builtin_type(Exec* restrict ex, Str* restrict argv, size_t argc, Arena* restrict scratch)
{
    bool all = false, functions = true;
    char style = 0;
    Builtin_Options o = {.argv = argv, .argc = argc, .letters = "afptP", .next = 1};
    for (char c; (c = builtin_options_next(&o));) {
        all |= c == 'a';
        functions &= c != 'f';
        style = c == 't' || c == 'p' || c == 'P' ? c : style;
    }
    if (o.failed) {
        return 2;
    }
    size_t i = o.next;

    int status = EXIT_SUCCESS;
    for (; i < argc; ++i) {
        Str name = argv[i];
        bool reserved = false;
        for (size_t k = 0; k < sizeof(exec_reserved_words) / sizeof(exec_reserved_words[0]); ++k) {
            reserved |= estrcmp(name, exec_reserved_words[k]);
        }
        Str alias = ex->sh->shopt[SHOPT_EXPAND_ALIASES] ? alias_check(name) : Str_Empty;
        Func* func = functions ? func_find(ex->sh, name) : NULL;
        bool builtin = exec_is_own_builtin(name) || builtins_is(name);
        const char* kinds[] = {alias.length ? "alias" : NULL, reserved ? "keyword" : NULL, func ? "function" : NULL,
                               builtin ? "builtin" : NULL};
        size_t found = 0;
        for (size_t k = 0; k < sizeof(kinds) / sizeof(kinds[0]) && style != 'P' && (all || !found); ++k) {
            if (!kinds[k]) {
                continue;
            }
            ++found;
            if (style == 't') {
                tty_println("%s", kinds[k]);
            }
            else if (style == 'p') {
                continue;
            }
            else if (k == 0) {
                tty_println("%s is aliased to `%s'", name.value, alias.value);
            }
            else if (k == 2) {
                tty_println("%s is a function\n%s () %s", name.value, name.value, ast_source(func->body, scratch));
            }
            else {
                tty_println("%s is a shell %s", name.value, kinds[k]);
            }
        }
        if (all || !found) {
            found += type_programs(ex, name, style, all, scratch);
        }
        if (!found) {
            if (!style) {
                tty_fprintln(stderr, "ncsh: type: %s: not found", name.value);
            }
            status = EXIT_FAILURE;
        }
    }
    fflush(stdout);
    return status;
}

static int exec_command(Exec* restrict ex, Str* restrict argv, size_t argc, Str* restrict names,
                        Str* restrict values, size_t assigns, Redir* restrict redirs, Arena scratch, bool no_fork,
                        bool skip_functions);

/* exec_fc_run
 * For fc: run commands from the history.
 */
static int exec_fc_run(void* ex, Str text, Arena scratch)
{
    return exec_source_text(ex, text, ((Exec*)ex)->sh->lineno, scratch);
}

/* exec_builtin_command
 * command [-p] NAME ARGS: run NAME, not a function with that name. command -v NAME, -V NAME: what it is.
 */
[[nodiscard]]
static int exec_builtin_command(Exec* restrict ex, Str* restrict argv, size_t argc, Arena* restrict scratch)
{
    bool describe = false;
    Builtin_Options o = {.argv = argv, .argc = argc, .letters = "pvV", .next = 1};
    for (char c; (c = builtin_options_next(&o));) {
        describe |= c == 'v' || c == 'V';
    }
    size_t i = o.next;
    if (o.failed) {
        return 2;
    }
    if (i >= argc) {
        return EXIT_SUCCESS;
    }
    if (!describe) {
        return exec_command(ex, argv + i, argc - i, NULL, NULL, 0, NULL, *scratch, false, true);
    }

    const char* found = argv[i].value;
    if (!exec_is_own_builtin(argv[i]) && !builtins_is(argv[i]) && !func_find(ex->sh, argv[i])) {
        found = find_in_path(argv[i].value, scratch);
    }
    if (found) {
        tty_println("%s", found);
    }
    fflush(stdout);
    return found ? EXIT_SUCCESS : EXIT_FAILURE;
}

/* exec_builtin_builtin
 * builtin NAME ARGS: run the builtin, also when there's a function with that name.
 */
[[nodiscard]]
static int exec_builtin_builtin(Exec* restrict ex, Str* restrict argv, size_t argc, Arena* restrict scratch)
{
    size_t i = argc > 1 && estrcmp(argv[1], Str_Lit("--")) ? 2 : 1;
    if (i >= argc) {
        return EXIT_SUCCESS;
    }
    if (!exec_is_own_builtin(argv[i]) && !builtins_is(argv[i])) {
        tty_fprintln(stderr, "ncsh: builtin: %s: not a shell builtin", argv[i].value);
        return EXIT_FAILURE;
    }
    return exec_command(ex, argv + i, argc - i, NULL, NULL, 0, NULL, *scratch, false, true);
}

[[nodiscard]]
static int exec_builtin_logout(Exec* restrict ex, Str* restrict argv, size_t argc, Arena* restrict scratch)
{
    if (!ex->sh->shopt[SHOPT_LOGIN_SHELL]) {
        tty_fprintln(stderr, "ncsh: logout: not login shell: use `exit'");
        return EXIT_FAILURE;
    }
    int status = EXIT_FAILURE;
    argv[0] = Str_Lit("exit");
    (void)builtins_run(argv, argc, ex->sh, scratch, &status);
    return status;
}

// The ones that are somewhere else, and the names of declare.
static int exec_builtin_colon(Exec*, Str*, size_t, Arena*)
{
    return EXIT_SUCCESS;
}

static int exec_builtin_test(Exec*, Str* restrict argv, size_t argc, Arena*)
{
    return test_builtin(argv, argc);
}

static int exec_builtin_printf(Exec* restrict ex, Str* restrict argv, size_t argc, Arena* restrict scratch)
{
    fflush(stdout);
    return printf_builtin(argv, argc, ex->sh, scratch);
}

static int exec_builtin_shopt(Exec* restrict ex, Str* restrict argv, size_t argc, Arena*)
{
    return shopt_builtin(argv, argc, ex->sh);
}

static int exec_builtin_fc(Exec* restrict ex, Str* restrict argv, size_t argc, Arena* restrict scratch)
{
    return fc_builtin(argv, argc, ex->sh, exec_fc_run, ex, scratch);
}

typedef struct {
    Str name;
    int (*run)(Exec* restrict ex, Str* restrict argv, size_t argc, Arena* restrict scratch);
} Own_Builtin;

static const Own_Builtin exec_own_builtins[] = {
    {Str_Init("break"), exec_builtin_loop_control},
    {Str_Init("continue"), exec_builtin_loop_control},
    {Str_Init("return"), exec_builtin_return},
    {Str_Init("local"), exec_builtin_local},
    {Str_Init("eval"), exec_builtin_eval},
    {Str_Init("."), exec_builtin_source},
    {Str_Init("source"), exec_builtin_source},
    {Str_Init("exec"), exec_builtin_exec},
    {Str_Init("command"), exec_builtin_command},
    {Str_Init("type"), exec_builtin_type},
    {Str_Init(":"), exec_builtin_colon},
    {Str_Init("test"), exec_builtin_test},
    {Str_Init("["), exec_builtin_test},
    {Str_Init("wait"), exec_builtin_wait},
    {Str_Init("export"), exec_builtin_export},
    {Str_Init("read"), exec_builtin_read},
    {Str_Init("readonly"), exec_builtin_readonly},
    {Str_Init("printf"), exec_builtin_printf},
    {Str_Init("declare"), exec_builtin_declare},
    {Str_Init("typeset"), exec_builtin_declare},
    {Str_Init("jobs"), exec_builtin_jobs},
    {Str_Init("fg"), exec_builtin_fg},
    {Str_Init("bg"), exec_builtin_bg},
    {Str_Init("kill"), exec_builtin_kill},
    {Str_Init("disown"), exec_builtin_disown},
    {Str_Init("trap"), exec_builtin_trap},
    {Str_Init("mapfile"), exec_builtin_mapfile},
    {Str_Init("readarray"), exec_builtin_mapfile},
    {Str_Init("builtin"), exec_builtin_builtin},
    {Str_Init("shopt"), exec_builtin_shopt},
    {Str_Init("fc"), exec_builtin_fc},
    {Str_Init("logout"), exec_builtin_logout},
    {Str_Init("suspend"), exec_builtin_suspend},
};
constexpr size_t exec_own_builtins_count = sizeof(exec_own_builtins) / sizeof(exec_own_builtins[0]);

const char* exec_name(Shell* restrict shell, size_t i)
{
    constexpr size_t reserved_count = sizeof(exec_reserved_words) / sizeof(exec_reserved_words[0]);
    if (i < reserved_count) {
        return exec_reserved_words[i].value;
    }
    i -= reserved_count;
    if (i < exec_own_builtins_count) {
        return exec_own_builtins[i].name.value;
    }
    i -= exec_own_builtins_count;
    size_t more_count = 0;
    while (more_name(more_count).value) {
        ++more_count;
    }
    if (i < more_count) {
        return more_name(i).value;
    }
    i -= more_count;
    return i < shell->funcs.count ? shell->funcs.keys[i].value : NULL;
}

/* exec_own_find
 * The builtins that need the executor. Returns: NULL when name isn't one of them.
 */
[[nodiscard]]
static const Own_Builtin* exec_own_find(Str name)
{
    for (size_t i = 0; i < exec_own_builtins_count; ++i) {
        if (estrcmp(name, exec_own_builtins[i].name)) {
            return &exec_own_builtins[i];
        }
    }
    return NULL;
}

static bool exec_is_own_builtin(Str name)
{
    return exec_own_find(name) || more_is(name);
}

/* exec_own_builtin
 * Run one of the builtins exec_is_own_builtin is true for.
 * Returns: false when argv[0] isn't one.
 */
[[nodiscard]]
static bool exec_own_builtin(Exec* restrict ex, Str* restrict argv, size_t argc, Arena* restrict scratch,
                             int* restrict status)
{
    const Own_Builtin* builtin = exec_own_find(argv[0]);
    if (!builtin) {
        return more_run(argv, argc, ex->sh, scratch, status);
    }
    *status = builtin->run(ex, argv, argc, scratch);
    return true;
}

/* Simple commands */

/* exec_call
 * Run a function: its arguments are the positional parameters while it runs.
 */
[[nodiscard]]
static int exec_call(Exec* restrict ex, Func* restrict func, Str* restrict argv, size_t argc, Arena scratch)
{
    if (ex->func_depth >= EXEC_MAX_FUNC_DEPTH) {
        tty_fprintln(stderr, "ncsh: %s: maximum function nesting level exceeded (%d)", argv[0].value,
                     EXEC_MAX_FUNC_DEPTH);
        return EXIT_FAILURE;
    }
    Shell* sh = ex->sh;
    Params_Save saved = params_replace(sh, argv + 1, argc - 1);

    // a marker for this call's locals: local stops looking for an existing one at it
    Saved_Var* marker = arena_malloc(&scratch, 1, Saved_Var);
    *marker = (Saved_Var){.next = ex->locals};
    Saved_Var* outer = ex->locals;
    ex->locals = marker;
    int saved_loop_depth = ex->loop_depth;
    ex->loop_depth = 0; // break in a function doesn't reach the caller's loops

    ++ex->func_depth;
    ++func->running;
    frames_push(sh, func->name.value, true);
    size_t getopts_pos = sh->getopts_pos;
    Str trap_err = sh->traps[TRAP_ERR]; // it doesn't run for commands in functions, like in bash without errtrace
    sh->traps[TRAP_ERR] = Str_Empty;
    int status = exec_node(ex, func->body, scratch);
    if (!sh->traps[TRAP_ERR].value) {
        sh->traps[TRAP_ERR] = trap_err;
    }
    else if (trap_err.length > 1) { // the function set another one
        free(trap_err.value);
    }
    frames_pop(sh, true);
    if (!--func->running && func->removed) {
        free(func);
    }
    --ex->func_depth;
    if (ex->returning) {
        ex->returning = false;
        status = ex->return_status;
    }
    ex->breaks = 0;
    ex->continues = 0;
    ex->loop_depth = saved_loop_depth;

    for (Saved_Var* sv = ex->locals; sv != marker; sv = sv->next) {
        if (estrcmp(sv->name, Str_Lit("OPTIND"))) { // local OPTIND: the caller's getopts goes on where it was
            sh->getopts_pos = getopts_pos;
        }
    }
    vars_restore_to(ex, &ex->locals, marker);
    ex->locals = outer;
    params_restore(sh, saved);
    return status;
}

/* exec_external
 * Run a program: in a child process, or in this one when it's a child that has nothing else to do (no_fork).
 */
[[nodiscard]]
static int exec_external(Exec* restrict ex, Str* restrict argv, size_t argc, Str* restrict names,
                         Str* restrict values, size_t assigns, Redir* restrict redirs, Arena scratch, bool no_fork)
{
    bool own_path = false; // PATH=... cmd: the program is looked for in that one
    for (size_t i = 0; i < assigns; ++i) {
        Var* var = vars_slot(ex->sh->vars, names[i]);
        if (var && var->readonly) { // the program runs without it
            tty_fprintln(stderr, "ncsh: %s: readonly variable", names[i].value);
            names[i] = Str_Empty;
            continue;
        }
        own_path |= estrcmp(names[i], Str_Lit("PATH"));
    }
    const char* path = own_path ? NULL : program_lookup(ex->sh, argv[0], &scratch);
    if (!path && argc == 1 && !assigns && !redirs && ex->sh->interactive && ex->sh->shopt[SHOPT_AUTOCD]) {
        struct stat st;
        if (!stat(argv[0].value, &st) && S_ISDIR(st.st_mode)) {
            tty_fprintln(stderr, "cd -- %s", argv[0].value);
            return builtins_cd_dir(argv[0]);
        }
    }

    Fg fg = {0};
    pid_t pid = 0;
    if (!no_fork) {
        fg_begin(ex, &fg);
        pid = exec_fork(ex, &fg, 0);
        if (pid < 0) {
            fg_end(ex, &fg);
            return EXIT_FAILURE;
        }
    }
    if (pid == 0) {
        if (!redirs_apply(ex, redirs, &scratch, NULL)) {
            exec_child_exit(EXIT_FAILURE);
        }
        for (size_t i = 0; i < assigns; ++i) { // X=1 cmd: only in cmd's environment
            if (names[i].value) {
                setenv(names[i].value, values[i].value ? values[i].value : "", 1);
            }
        }
        _exit(exec_replace(argv, argc, path, &scratch));
    }
    Job_Source src = {.argv = argv, .argc = argc};
    int status = exec_wait_job(ex, &fg, &pid, 1, &src, NULL, scratch);
    fg_end(ex, &fg);
    return status;
}

/* exec_output_check
 * After a builtin: output that couldn't be written is an error (a full disk, a closed descriptor).
 * Returns: status, or a failure when it was 0.
 */
[[nodiscard]]
static int exec_output_check(Str name, int status)
{
    if (!fflush(stdout) && !ferror(stdout)) {
        return status;
    }
    const char* reason = strerror(errno ? errno : EIO);
    clearerr(stdout);
    __fpurge(stdout); // not for the next command, whose output can go somewhere else
    tty_fprintln(stderr, "ncsh: %s: write error: %s", name.value, reason);
    return status ? status : EXIT_FAILURE;
}

/* exec_command
 * Run a command whose words are expanded: a function, a builtin, or a program.
 */
static int exec_command(Exec* restrict ex, Str* restrict argv, size_t argc, Str* restrict names,
                        Str* restrict values, size_t assigns, Redir* restrict redirs, Arena scratch, bool no_fork,
                        bool skip_functions)
{
    Shell* sh = ex->sh;
    Str name = argv[0];
    Func* func = skip_functions ? NULL : func_find(sh, name);
    bool own = exec_is_own_builtin(argv[0]);
    bool builtin = !func && !own && builtins_is(argv[0]);
    if (!func && !own && !builtin) {
        return exec_external(ex, argv, argc, names, values, assigns, redirs, scratch, no_fork);
    }

    // functions and builtins run in the shell: redirections and NAME=value prefixes are undone afterwards
    // exec >file: for the rest of the shell
    bool keep_redirs = own && estrcmp(name, Str_Lit("exec")) &&
                       (argc == 1 || (argc == 2 && estrcmp(argv[1], Str_Lit("--"))));
    Redir_Save save = {0};
    if (!redirs_apply(ex, redirs, &scratch, keep_redirs ? NULL : &save)) {
        redirs_restore(&save);
        return EXIT_FAILURE;
    }
    // the programs that functions, eval, . and command run get them too. Other builtins run none
    bool exported = func || estrcmp(name, Str_Lit("eval")) || estrcmp(name, Str_Lit(".")) ||
                    estrcmp(name, Str_Lit("source")) || estrcmp(name, Str_Lit("command")) ||
                    estrcmp(name, Str_Lit("exec")) || estrcmp(name, Str_Lit("builtin")) ||
                    estrcmp(name, Str_Lit("fc"));
    Saved_Var* prefixes = NULL;
    for (size_t i = 0; i < assigns; ++i) {
        Var* old = vars_slot(sh->vars, names[i]);
        if (!old || !old->readonly) { // setting a readonly one fails below
            var_save(ex, names[i], &prefixes);
            Var* var = vars_add_or_get(sh->vars, names[i]);
            if (var) {
                var->attrs.exported = exported;
            }
        }
        (void)vars_set_str(sh, names[i], values[i]); // like bash, the command runs also when it's readonly (printed)
    }

    int status = EXIT_SUCCESS;
    clearerr(stdout);
    errno = 0;
    if (func) {
        status = exec_call(ex, func, argv, argc, scratch);
    }
    else if (own) {
        bool blocks = estrcmp(name, Str_Lit("read")) || estrcmp(name, Str_Lit("wait")) ||
                      estrcmp(name, Str_Lit("mapfile")) || estrcmp(name, Str_Lit("readarray"));
        if (blocks) {
            sigint_restart(false);
        }
        (void)exec_own_builtin(ex, argv, argc, &scratch, &status);
        if (blocks) {
            sigint_restart(true);
        }
    }
    else {
        (void)builtins_run(argv, argc, sh, &scratch, &status);
    }
    status = exec_output_check(name, status);

    vars_restore_to(ex, &prefixes, NULL);
    redirs_restore(&save);
    return status;
}

/* xtrace_word
 * A word as set -x shows it: quoted when it has characters the shell would treat specially.
 */
[[nodiscard]]
static Str xtrace_word(Str word, Arena* restrict scratch)
{
    bool plain = *word.value;
    for (const char* c = word.value; *c && plain; ++c) {
        plain = scan_is_name_char(*c) || strchr("@%+=:,./-", *c);
    }
    return plain ? word : estrquote(word, scratch);
}

void xtrace(Exec* restrict ex, const char* restrict prefix, Str* restrict names, Str* restrict values,
            size_t assigns, Str* restrict words, size_t count, const char* restrict suffix, Arena scratch)
{
    Str ps4 = vars_str(ex->sh->vars, Str_Lit("PS4"));
    if (ps4.length) {
        ps4 = *estrdup(&ps4, &scratch); // expanding it can change PS4
        Str* expanded = word_expand_str(ps4, WF_NONE, ex->sh, &scratch);
        ps4 = expanded ? *expanded : ps4;
    }
    else {
        ps4 = Str_Lit("+ ");
    }

    Str_Builder* line = sb_new(&scratch);
    sb_add(&ps4, line, &scratch);
    size_t start = line->n;
    if (prefix) {
        sb_add(&Str_Get((char*)prefix), line, &scratch);
    }
    for (size_t i = 0; i < assigns; ++i) {
        if (line->n > start) {
            sb_add(&Str_Lit(" "), line, &scratch);
        }
        sb_add(&names[i], line, &scratch);
        sb_add(&Str_Lit("="), line, &scratch);
        if (values[i].length > 1) {
            Str value = xtrace_word(values[i], &scratch);
            sb_add(&value, line, &scratch);
        }
    }
    for (size_t i = 0; i < count; ++i) {
        if (line->n > start) {
            sb_add(&Str_Lit(" "), line, &scratch);
        }
        Str word = xtrace_word(words[i], &scratch);
        sb_add(&word, line, &scratch);
    }
    tty_fprint(stderr, "%s%s\n", sb_to_str(line, &scratch)->value, suffix ? suffix : "");
}

/* exec_prefix_value
 * The name and value of NAME=value or NAME+=value before a command. Returns: false when expansion failed (printed).
 */
[[nodiscard]]
static bool exec_prefix_value(Shell* restrict sh, Str raw, Str* restrict name, Str* restrict value,
                              Arena* restrict scratch)
{
    Assign a;
    assign_parse(raw, &a, scratch);
    *name = a.name;
    Str* expanded = word_expand_str(a.value, WF_ASSIGNMENT, sh, scratch);
    if (!expanded) {
        return false;
    }
    *value = *expanded;
    if (a.append) {
        Var* var = vars_get(sh->vars, a.name);
        Str old = vars_str(sh->vars, a.name);
        old = old.length ? old : Str_Lit("");
        bool integer = var && var->attrs.integer && old.length > 1;
        *value = *estrcat(&old, integer ? estrcat(&Str_Lit("+"), value, scratch) : value, scratch);
    }
    return word_attributes(a.name, value, sh, scratch);
}

[[nodiscard]]
static int exec_simple(Exec* restrict ex, Node* restrict n, Arena scratch, bool no_fork)
{
    Shell* sh = ex->sh;
    sh->cmdsub_ran = false;

    size_t assigns = n->cmd.assigns_count;
    Fields f = {0};
    if (n->cmd.count && exec_is_declaration(n->cmd.words[0])) {
        // local a=(x y), export P="$a b": assignment arguments are expanded by the builtin, as assignments
        for (size_t i = 0; i < n->cmd.count; ++i) {
            if (i && scan_is_assignment(n->cmd.words[i])) {
                fields_push(&f, n->cmd.words[i], &scratch);
            }
            else if (!exec_expand_words(sh, &n->cmd.words[i], 1, &f, &scratch)) {
                return exec_expansion_failed(ex);
            }
        }
    }
    else if (!exec_expand_words(sh, n->cmd.words, n->cmd.count, &f, &scratch)) {
        return exec_expansion_failed(ex);
    }

    if (!f.count) {
        // only assignments (and redirections): they're for the shell, applied in order (a=1 b=$a)
        for (size_t i = 0; i < assigns; ++i) {
            Str shown;
            if (!exec_assign(sh, n->cmd.assigns[i], &scratch, &shown)) {
                // an expansion error, or a readonly variable: like bash, a script stops
                return exec_expansion_failed(ex);
            }
            if (sh->opt.xtrace) {
                const char* assign = n->cmd.assigns[i].value;
                Str name = estrndup(assign, strcspn(assign, "="), &scratch);
                xtrace(ex, NULL, &name, &shown, 1, NULL, 0, NULL, scratch);
            }
        }
        int status = sh->cmdsub_ran ? sh->cmdsub_status : EXIT_SUCCESS;
        if (n->redirs) {
            Redir_Save save = {0};
            if (!redirs_apply(ex, n->redirs, &scratch, &save)) {
                status = EXIT_FAILURE;
            }
            redirs_restore(&save);
        }
        return status;
    }

    // NAME=value cmd: the assignments are only for cmd
    Str* names = NULL;
    Str* values = NULL;
    if (assigns) {
        names = arena_malloc(&scratch, assigns, Str);
        values = arena_malloc(&scratch, assigns, Str);
        Saved_Var* earlier = NULL; // a=1 b=$a cmd: the ones before have their values while the next is expanded
        bool ok = true;
        for (size_t i = 0; i < assigns && ok; ++i) {
            ok = exec_prefix_value(sh, n->cmd.assigns[i], &names[i], &values[i], &scratch);
            Var* old = vars_slot(sh->vars, names[i]);
            if (ok && i + 1 < assigns && !(old && old->readonly)) {
                var_save(ex, names[i], &earlier);
                (void)vars_set_str(sh, names[i], values[i]); // not readonly
            }
        }
        vars_restore_to(ex, &earlier, NULL);
        if (!ok) {
            return exec_expansion_failed(ex);
        }
    }
    if (shell_interrupted) { // Ctrl-C in a $( ) of this command: its arguments aren't complete
        return EXIT_INTERRUPTED;
    }
    if (sh->opt.xtrace) {
        xtrace(ex, NULL, names, values, assigns, f.strs, f.count, NULL, scratch);
    }

    return exec_command(ex, f.strs, f.count, names, values, assigns, n->redirs, scratch, no_fork, false);
}

/* Compound commands */

[[nodiscard]]
static int exec_pipeline(Exec* restrict ex, Node* restrict n, Arena scratch)
{
    size_t count = n->list.count;
    pid_t* pids = arena_malloc(&scratch, count, pid_t);
    Fg fg = {0};
    fg_begin(ex, &fg);

    bool last_here = ex->sh->shopt[SHOPT_LASTPIPE] && !exec_job_control(ex); // the last command runs in the shell
    int prev_read = -1;
    pid_t pgid = 0;
    for (size_t i = 0; i < count - last_here; ++i) {
        int fds[2] = {-1, -1};
        if (i + 1 < count && pipe(fds)) {
            tty_perror("ncsh: Error when piping process");
            break;
        }
        pid_t pid = exec_fork(ex, &fg, pgid);
        if (pid < 0) {
            if (fds[0] >= 0) {
                close(fds[0]);
                close(fds[1]);
            }
            break;
        }
        if (pid == 0) {
            if (prev_read >= 0) {
                dup2(prev_read, STDIN_FILENO);
                close(prev_read);
            }
            if (fds[1] >= 0) {
                dup2(fds[1], STDOUT_FILENO);
                close(fds[1]);
                close(fds[0]);
            }
            exec_child_run(ex, n->list.items[i], scratch);
        }
        if (!pgid) {
            pgid = pid;
        }
        pids[i] = pid;
        if (prev_read >= 0) {
            close(prev_read);
        }
        if (fds[1] >= 0) {
            close(fds[1]);
        }
        prev_read = fds[0];
    }
    Job_Source src = {.node = n};
    if (last_here && pgid && prev_read >= 0) {
        Redir_Save save = {0};
        redir_move(prev_read, STDIN_FILENO, &save);
        int last = exec_node(ex, n->list.items[count - 1], scratch);
        redirs_restore(&save);
        int others = exec_wait_job(ex, &fg, pids, count - 1, &src, NULL, scratch);
        fg_end(ex, &fg);
        if (count <= sizeof(ex->sh->pipestatus) / sizeof(ex->sh->pipestatus[0])) {
            ex->sh->pipestatus[count - 1] = last;
            ex->sh->pipestatus_count = count;
        }
        return last || !ex->sh->opt.pipefail ? last : others;
    }
    if (prev_read >= 0) {
        close(prev_read);
    }

    int status = pgid ? exec_wait_job(ex, &fg, pids, count, &src, NULL, scratch) : EXIT_FAILURE;
    fg_end(ex, &fg);
    return status;
}

[[nodiscard]]
static int exec_background(Exec* restrict ex, Node* restrict n, Arena scratch)
{
    fflush(stdout);
    fflush(stderr);
    bool job_control = exec_job_control(ex);
    pid_t pid = exec_fork_shell(ex->sh, true);
    if (pid < 0) {
        tty_perror("ncsh: Error when forking process");
        return EXIT_FAILURE;
    }
    if (pid == 0) {
        if (job_control) {
            setpgid(0, 0);
        }
        else { // no job control: an asynchronous command doesn't read the shell's stdin, and Ctrl-C isn't for it
            signal(SIGINT, SIG_IGN);
            signal(SIGQUIT, SIG_IGN);
            ex->sh->traps[SIGINT] = ex->sh->traps[SIGQUIT] = Str_Lit(""); // also in what it runs
            int null_fd = open("/dev/null", O_RDONLY);
            if (null_fd >= 0) {
                dup2(null_fd, STDIN_FILENO);
                close(null_fd);
            }
        }
        ex->forked = true;
        jobs_clear(&ex->sh->pcs);
        exec_child_run(ex, n->one.child, scratch);
    }

    if (job_control) {
        setpgid(pid, pid);
    }
    Processes* pcs = &ex->sh->pcs;
    Job* job = jobs_add(pcs, job_control ? pid : 0, &pid, 1, ast_text(n->one.child, &scratch), JOB_RUNNING);
    if (ex->sh->interactive && !ex->forked) {
        tty_println("[%d] %d", job->number, pid); // like bash
    }
    ex->sh->last_bg_pid = pid;
    return EXIT_SUCCESS;
}

[[nodiscard]]
static int exec_subshell(Exec* restrict ex, Node* restrict n, Arena scratch)
{
    Fg fg = {0};
    fg_begin(ex, &fg);
    pid_t pid = exec_fork(ex, &fg, 0);
    if (pid < 0) {
        fg_end(ex, &fg);
        return EXIT_FAILURE;
    }
    if (pid == 0) {
        exec_child_run(ex, n, scratch);
    }
    Job_Source src = {.node = n};
    int status = exec_wait_job(ex, &fg, &pid, 1, &src, NULL, scratch);
    fg_end(ex, &fg);
    return status;
}

/* exec_loop_body
 * After a loop body ran: handle break and continue. Returns: true when the loop should stop.
 */
[[nodiscard]]
static bool exec_loop_stop(Exec* restrict ex)
{
    if (shell_interrupted) {
        return true;
    }
    if (ex->breaks) {
        --ex->breaks;
        return true;
    }
    if (ex->continues) {
        if (--ex->continues > 0) {
            return true; // continue N: the outer loop continues
        }
        return false;
    }
    return ex->returning || ex->aborted || ex->sh->exit_requested;
}

[[nodiscard]]
static int exec_while(Exec* restrict ex, Node* restrict n, Arena scratch)
{
    int status = EXIT_SUCCESS;
    ++ex->loop_depth;
    while (true) {
        ++ex->sh->no_errexit;
        int cond = exec_node(ex, n->loop.cond, scratch);
        --ex->sh->no_errexit;
        if (exec_stopping(ex)) {
            if (exec_loop_stop(ex)) {
                break;
            }
            continue;
        }
        if ((cond == EXIT_SUCCESS) == (n->type == N_UNTIL)) {
            break;
        }
        status = exec_node(ex, n->loop.body, scratch);
        if (exec_stopping(ex) && exec_loop_stop(ex)) {
            break;
        }
    }
    --ex->loop_depth;
    return status;
}

[[nodiscard]]
static int exec_for(Exec* restrict ex, Node* restrict n, Arena scratch)
{
    Shell* sh = ex->sh;
    Fields words = {0};
    if (n->for_.has_in) {
        if (!exec_expand_words(sh, n->for_.words, n->for_.count, &words, &scratch)) {
            return exec_expansion_failed(ex);
        }
    }
    else { // for NAME; do: the positional parameters
        for (size_t i = 0; i < sh->params_count; ++i) { // copied: set -- in the loop frees them
            fields_push(&words, *estrdup(&sh->params[i], &scratch), &scratch);
        }
    }

    int status = EXIT_SUCCESS;
    ++ex->loop_depth;
    for (size_t i = 0; i < words.count; ++i) {
        if (sh->opt.xtrace) {
            char prefix[300];
            snprintf(prefix, sizeof(prefix), "for %s in", n->for_.name.value);
            xtrace(ex, prefix, NULL, NULL, 0, words.strs, words.count, NULL, scratch);
        }
        Str value = words.strs[i];
        if (!word_attributes(n->for_.name, &value, sh, &scratch) || !vars_set_str(sh, n->for_.name, value)) {
            status = EXIT_FAILURE;
            break;
        }
        status = exec_node(ex, n->for_.body, scratch);
        if (exec_stopping(ex) && exec_loop_stop(ex)) {
            break;
        }
    }
    --ex->loop_depth;
    return status;
}

/* exec_time
 * time [-p] PIPELINE: run it, and print how long it took and the processor time of the shell and its programs.
 */
[[nodiscard]]
static int exec_time(Exec* restrict ex, Node* restrict n, Arena scratch)
{
    struct rusage before[2], after[2];
    struct timespec start, end;
    clock_gettime(CLOCK_MONOTONIC, &start);
    getrusage(RUSAGE_SELF, &before[0]);
    getrusage(RUSAGE_CHILDREN, &before[1]);
    int status = n->time.child ? exec_node(ex, n->time.child, scratch) : EXIT_SUCCESS;
    clock_gettime(CLOCK_MONOTONIC, &end);
    getrusage(RUSAGE_SELF, &after[0]);
    getrusage(RUSAGE_CHILDREN, &after[1]);

    long long us[3] = {(end.tv_sec - start.tv_sec) * 1000000LL + (end.tv_nsec - start.tv_nsec) / 1000}; // real user sys
    for (size_t i = 0; i < 2; ++i) {
        us[1] += (after[i].ru_utime.tv_sec - before[i].ru_utime.tv_sec) * 1000000LL +
                 (after[i].ru_utime.tv_usec - before[i].ru_utime.tv_usec);
        us[2] += (after[i].ru_stime.tv_sec - before[i].ru_stime.tv_sec) * 1000000LL +
                 (after[i].ru_stime.tv_usec - before[i].ru_stime.tv_usec);
    }
    static const char* const names[] = {"real", "user", "sys"};
    fflush(stdout);
    if (!n->time.posix) {
        tty_fprint(stderr, "\n");
    }
    for (size_t i = 0; i < 3; ++i) {
        long long ms = us[i] / 1000;
        if (n->time.posix) {
            tty_fprintln(stderr, "%s %lld.%02lld", names[i], ms / 1000, ms % 1000 / 10);
        }
        else {
            tty_fprintln(stderr, "%s\t%lldm%lld.%03llds", names[i], ms / 60000, ms / 1000 % 60, ms % 1000);
        }
    }
    fflush(stderr);
    return status;
}

/* select_width
 * How many columns a menu entry takes: characters, not bytes.
 */
[[nodiscard]]
static size_t select_width(Str word, bool utf8)
{
    size_t width = 0;
    for (size_t i = 0; i + 1 < word.length; ++i) {
        width += !utf8 || ((unsigned char)word.value[i] & 0xC0) != 0x80;
    }
    return width;
}

/* select_menu
 * The numbered words in columns on stderr, laid out like bash does.
 */
static void select_menu(Shell* restrict sh, Fields* restrict words)
{
    size_t columns = 80;
    const char* set = vars_str(sh->vars, Str_Lit("COLUMNS")).value;
    struct winsize size;
    if (set && atoi(set) > 0) {
        columns = (size_t)atoi(set);
    }
    else if (!ioctl(STDERR_FILENO, TIOCGWINSZ, &size) && size.ws_col) {
        columns = size.ws_col;
    }

    bool utf8 = word_is_utf8(sh);
    size_t count = words->count, widest = 0;
    for (size_t i = 0; i < count; ++i) {
        size_t width = select_width(words->strs[i], utf8);
        widest = width > widest ? width : widest;
    }
    size_t digits = (size_t)snprintf(NULL, 0, "%zu", count);
    size_t column = widest + digits + 4;
    size_t across = columns / column ? columns / column : 1;
    size_t rows = (count + across - 1) / across;
    if (rows == 1) { // a short list goes down, not across
        rows = (count + rows - 1) / rows;
    }
    size_t first_digits = (size_t)snprintf(NULL, 0, "%zu", rows);
    for (size_t row = 0; row < rows; ++row) {
        size_t start = 0;
        for (size_t i = row; i < count; i += rows, start += column) {
            size_t number_width = i == row ? first_digits : digits;
            tty_fprint(stderr, "%*zu) %s", (int)number_width, i + 1, words->strs[i].value);
            if (i + rows >= count) {
                break;
            }
            size_t at = start + number_width + 2 + select_width(words->strs[i], utf8);
            while (at < start + column) { // tabs where they fit
                bool tab = (start + column) / 8 > at / 8;
                tty_fputc(stderr, tab ? '\t' : ' ');
                at = tab ? (at / 8 + 1) * 8 : at + 1;
            }
        }
        tty_fprint(stderr, "\n");
    }
}

/* exec_select
 * select NAME [in WORDS]; do ...; done: show a menu, read a number, and run the body with NAME set to its word. Until
 * break or the end of the input.
 */
[[nodiscard]]
static int exec_select(Exec* restrict ex, Node* restrict n, Arena scratch)
{
    Shell* sh = ex->sh;
    Fields words = {0};
    if (!n->for_.has_in) {
        for (size_t i = 0; i < sh->params_count; ++i) {
            fields_push(&words, *estrdup(&sh->params[i], &scratch), &scratch);
        }
    }
    else if (!exec_expand_words(sh, n->for_.words, n->for_.count, &words, &scratch)) {
        return exec_expansion_failed(ex);
    }
    if (!words.count) {
        return EXIT_SUCCESS;
    }

    int status = EXIT_SUCCESS;
    bool menu = true;
    ++ex->loop_depth;
    while (true) {
        fflush(stdout);
        if (menu) {
            select_menu(sh, &words);
        }
        Str ps3 = vars_str(sh->vars, Str_Lit("PS3"));
        tty_fprint(stderr, "%s", ps3.length ? ps3.value : "#? ");
        fflush(stderr);

        Arena read_scratch = scratch;
        Str read[] = {Str_Lit("read"), {0}};
        sigint_restart(false);
        int ended = exec_builtin_read(ex, read, 1, &read_scratch);
        sigint_restart(true);
        if (shell_interrupted) {
            status = EXIT_INTERRUPTED;
            break;
        }
        if (ended) { // Ctrl-D
            tty_print("\n");
            fflush(stdout);
            status = EXIT_FAILURE;
            break;
        }
        Var* reply = vars_get(sh->vars, Str_Lit("REPLY"));
        const char* answer = reply && reply->type == V_STR ? reply->val.s.value : "";
        menu = !*answer; // again after an empty line
        if (menu) {
            continue;
        }
        char* end;
        long choice = strtol(answer, &end, 10);
        bool valid = end != answer && !*end && choice > 0 && (size_t)choice <= words.count;
        if (!vars_set_str(sh, n->for_.name, valid ? words.strs[choice - 1] : Str_Lit(""))) {
            status = EXIT_FAILURE;
            break;
        }
        status = exec_node(ex, n->for_.body, scratch);
        if (exec_stopping(ex) && exec_loop_stop(ex)) {
            break;
        }
    }
    --ex->loop_depth;
    return status;
}

[[nodiscard]]
static int exec_for_arith(Exec* restrict ex, Node* restrict n, Arena scratch)
{
    Shell* sh = ex->sh;
    int64_t v;
    if (!word_arith(n->for_arith.init, sh, &scratch, &v)) {
        return EXIT_FAILURE;
    }
    int status = EXIT_SUCCESS;
    ++ex->loop_depth;
    while (true) {
        Arena expr_scratch = scratch;
        if (!word_arith(n->for_arith.cond, sh, &expr_scratch, &v)) {
            status = EXIT_FAILURE;
            break;
        }
        if (!v) {
            break;
        }
        status = exec_node(ex, n->for_arith.body, scratch);
        if (exec_stopping(ex) && exec_loop_stop(ex)) {
            break;
        }
        expr_scratch = scratch;
        if (!word_arith(n->for_arith.step, sh, &expr_scratch, &v)) {
            status = EXIT_FAILURE;
            break;
        }
    }
    --ex->loop_depth;
    return status;
}

[[nodiscard]]
static int exec_case(Exec* restrict ex, Node* restrict n, Arena scratch)
{
    Str* word = word_expand_str(n->case_.word, WF_NONE, ex->sh, &scratch);
    if (!word) {
        return exec_expansion_failed(ex);
    }
    int status = EXIT_SUCCESS;
    bool fall = false;
    for (size_t i = 0; i < n->case_.count; ++i) {
        Case_Item* item = &n->case_.items[i];
        bool match = fall;
        for (size_t p = 0; !match && p < item->count; ++p) {
            Arena pattern_scratch = scratch;
            Str* pattern = word_expand_pattern(item->patterns[p], ex->sh, &pattern_scratch);
            if (!pattern) {
                return exec_expansion_failed(ex);
            }
            match = !fnmatch(pattern->value, word->value, glob_flags(ex->sh, false, true));
        }
        if (!match) {
            continue;
        }
        status = item->body ? exec_node(ex, item->body, scratch) : EXIT_SUCCESS;
        if (exec_stopping(ex) || item->end == CASE_BREAK) {
            break;
        }
        fall = item->end == CASE_FALLTHROUGH;
    }
    return status;
}

/* exec_node */

[[nodiscard]]
static int exec_node_inner(Exec* restrict ex, Node* restrict n, Arena scratch)
{
    switch (n->type) {
    case N_CMD:
        return exec_simple(ex, n, scratch, false);
    case N_PIPE:
        return exec_pipeline(ex, n, scratch);
    case N_AND: {
        ++ex->sh->no_errexit;
        int status = exec_node(ex, n->bin.left, scratch);
        --ex->sh->no_errexit;
        if (status != EXIT_SUCCESS || exec_stopping(ex)) {
            return status;
        }
        return exec_node(ex, n->bin.right, scratch);
    }
    case N_OR: {
        ++ex->sh->no_errexit;
        int status = exec_node(ex, n->bin.left, scratch);
        --ex->sh->no_errexit;
        if (status == EXIT_SUCCESS || exec_stopping(ex)) {
            return status;
        }
        return exec_node(ex, n->bin.right, scratch);
    }
    case N_NOT: {
        ++ex->sh->no_errexit;
        int status = exec_node(ex, n->one.child, scratch);
        --ex->sh->no_errexit;
        return status == EXIT_SUCCESS ? EXIT_FAILURE : EXIT_SUCCESS;
    }
    case N_TIME:
        return exec_time(ex, n, scratch);
    case N_LIST: {
        int status = EXIT_SUCCESS;
        for (size_t i = 0; i < n->list.count && !exec_stopping(ex); ++i) {
            status = exec_node(ex, n->list.items[i], scratch);
        }
        return status;
    }
    case N_BG:
        return exec_background(ex, n, scratch);
    case N_IF: {
        ++ex->sh->no_errexit;
        int cond = exec_node(ex, n->if_.cond, scratch);
        --ex->sh->no_errexit;
        if (exec_stopping(ex)) {
            return cond;
        }
        if (cond == EXIT_SUCCESS) {
            return exec_node(ex, n->if_.then, scratch);
        }
        return n->if_.els ? exec_node(ex, n->if_.els, scratch) : EXIT_SUCCESS;
    }
    case N_WHILE:
    case N_UNTIL:
        return exec_while(ex, n, scratch);
    case N_FOR:
        return exec_for(ex, n, scratch);
    case N_SELECT:
        return exec_select(ex, n, scratch);
    case N_FOR_ARITH:
        return exec_for_arith(ex, n, scratch);
    case N_CASE:
        return exec_case(ex, n, scratch);
    case N_GROUP:
        return exec_node(ex, n->one.child, scratch);
    case N_SUBSHELL:
        return exec_subshell(ex, n, scratch);
    case N_ARITH: {
        int64_t v;
        if (ex->sh->opt.xtrace) {
            xtrace(ex, "((", NULL, NULL, 0, &n->arith.expr, 1, " ))", scratch);
        }
        if (!word_arith(n->arith.expr, ex->sh, &scratch, &v)) {
            return EXIT_FAILURE;
        }
        return v ? EXIT_SUCCESS : EXIT_FAILURE;
    }
    case N_COND:
        return exec_cond(ex, n, scratch);
    case N_FUNC:
        func_define(ex->sh, n->func.name, n->func.body, scratch);
        return EXIT_SUCCESS;
    }
    return EXIT_FAILURE;
}

static int exec_node(Exec* restrict ex, Node* restrict n, Arena scratch)
{
    if (!n) {
        return EXIT_SUCCESS;
    }
    if (shell_interrupted) {
        return EXIT_INTERRUPTED;
    }
    if (stack_is_low()) {
        tty_fprintln(stderr, "ncsh: commands are nested too deeply");
        return exec_expansion_failed(ex); // nothing else runs, in a script it's the end
    }
    // redirections on compound commands apply to everything inside them (a subshell applies its own)
    bool redirected = n->redirs && n->type != N_CMD && n->type != N_SUBSHELL && n->type != N_FUNC;
    Redir_Save save = {0};
    if (redirected && !redirs_apply(ex, n->redirs, &scratch, &save)) {
        redirs_restore(&save);
        ex->sh->status = EXIT_FAILURE;
        return EXIT_FAILURE;
    }

    if (n->line) {
        ex->sh->lineno = n->line;
    }
    if (trap_any) {
        exec_traps_pending(ex, scratch);
    }
    size_t procsub_mark = ex->sh->procsub_count;
    int status = exec_node_inner(ex, n, scratch);
    if (ex->sh->procsub_count > procsub_mark) { // <(cmd) of this command: its pipes close now
        interpreter_process_substitutions_end(ex->sh, procsub_mark);
    }
    if (trap_any) {
        exec_traps_pending(ex, scratch);
    }

    if (redirected) {
        redirs_restore(&save);
    }
    if (n->type == N_CMD || n->type == N_SUBSHELL || n->type == N_ARITH || n->type == N_COND) {
        ex->sh->pipestatus[0] = exec_status_normalize(status); // $PIPESTATUS for a command that isn't a pipeline
        ex->sh->pipestatus_count = 1;
    }

    // $? is the status of the last command, also inside lists and loops
    if (!ex->sh->exit_requested) {
        ex->sh->status = exec_status_normalize(status);
    }

    // trap ... ERR, and set -e: a failing command (not a list or a compound command, whose failure came from one)
    if (status && !ex->sh->no_errexit && !exec_stopping(ex) &&
        (n->type == N_CMD || n->type == N_PIPE || n->type == N_SUBSHELL || n->type == N_ARITH || n->type == N_COND)) {
        if (ex->sh->traps[TRAP_ERR].value) {
            exec_trap_run(ex, TRAP_ERR, scratch);
        }
        if (ex->sh->opt.errexit) {
            ex->sh->exit_requested = true;
        }
    }
    return exec_status_normalize(status);
}

int exec_source_text(Exec* restrict ex, Str source, size_t line_base, Arena scratch)
{
    Lexemes lexemes = {0};
    lex(source, &lexemes, &scratch);
    if (lexemes.too_long) {
        tty_fprintln(stderr, "ncsh: input too long, the limit is %d characters", LEX_MAX_INPUT);
        return 2;
    }
    if (ex->sh->shopt[SHOPT_EXPAND_ALIASES]) {
        interpreter_expand_aliases(&lexemes, &scratch);
    }
    lexemes.line_base = line_base ? line_base : 1;
    Parser_Output parsed = parse(&lexemes, &scratch);
    if (parsed.parser_errno == PE_NOTHING) {
        return EXIT_SUCCESS;
    }
    if (parsed.parser_errno) {
        tty_fprintln(stderr, "ncsh: %s", parsed.msg);
        return 2;
    }
    return exec_node(ex, parsed.root, scratch);
}

/* exec_var_is_set
 * test -v and [[ -v ]]: NAME, NAME[i] for an array, NAME[key] for an associative array.
 */
static Shell* var_check_shell;

static bool exec_var_is_set(const char* name)
{
    Shell* sh = var_check_shell;
    if (!sh) {
        return false;
    }
    if (!strncmp(name, "FUNCNAME", 8) && (!name[8] || !strcmp(name + 8, "[0]"))) {
        return sh->frames_funcs;
    }
    const char* bracket = strchr(name, '[');
    size_t len = strlen(name);
    if (!bracket || name[len - 1] != ']') {
        Var* v = vars_get(sh->vars, Str_Get((char*)name));
        if (v && v->type == V_ARRAY) {
            return array_get(v->val.a, 0) != NULL;
        }
        if (v && v->type == V_ASSOC) {
            return assoc_get(v->val.m, Str_Lit("0")) != NULL;
        }
        return v || vars_env_get(sh->vars, Str_Get((char*)name));
    }
    size_t name_len = (size_t)(bracket - name);
    char key_name[256];
    if (name_len >= sizeof(key_name)) {
        return false;
    }
    memcpy(key_name, name, name_len);
    key_name[name_len] = 0;
    Str var_name = {.value = key_name, .length = name_len + 1};
    size_t sub_len = len - name_len - 2;
    char sub[512];
    if (sub_len >= sizeof(sub)) {
        return false;
    }
    memcpy(sub, bracket + 1, sub_len);
    sub[sub_len] = 0;
    Assoc* m = vars_assoc_get(sh->vars, var_name);
    if (m) {
        return assoc_get(m, (Str){.value = sub, .length = sub_len + 1}) != NULL;
    }
    // the start of the shell's scratch arena has the command that's running: use its end
    constexpr size_t size = (size_t)1 << 20;
    Arena scratch = {.start = sh->scratch.end - size, .end = sh->scratch.end};
    int64_t idx;
    if (!word_arith((Str){.value = sub, .length = sub_len + 1}, sh, &scratch, &idx)) {
        return false;
    }
    Array* arr = vars_array_get(sh->vars, var_name);
    if (arr) {
        if (idx < 0) {
            idx += array_max(arr) + 1;
        }
        return idx >= 0 && array_get(arr, idx) != NULL;
    }
    return idx == 0 && (vars_get(sh->vars, var_name) || vars_env_get(sh->vars, var_name));
}

int exec_run(Node* restrict root, Shell* restrict shell, Arena scratch)
{
    var_check_shell = shell;
    test_var_is_set = exec_var_is_set;
    assert(root); assert(shell);
    if (jobs_count(&shell->pcs)) { // Done notices for background jobs, at the prompt like bash
        jobs_notify(&shell->pcs, shell->interactive);
    }

    Exec ex = {.sh = shell};
    shell_interrupted = shell_terminating != 0;
    (void)exec_node(&ex, root, scratch);
    watch_stop();
    if (shell_terminating) {
        shell->exit_requested = true;
        return EXIT_SUCCESS_END;
    }
    if (shell_interrupted) {
        shell_interrupted = 0;
        shell->status = EXIT_INTERRUPTED;
        if (shell->interactive) {
            tty_print("\n"); // the next prompt goes on the line after ^C
        }
    }
    if (shell->exit_requested) {
        return EXIT_SUCCESS_END;
    }
    return EXIT_SUCCESS;
}
