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
#include <limits.h>
#include <poll.h>
#include <regex.h>
#include <signal.h>
#include <stdio.h>
#include <stdio_ext.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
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
#include "builtins.h"
#include "exec.h"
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

/* Traps
 * A signal with a trap sets its pending flag, the trap runs between commands (like bash, after the foreground job).
 */
#define TRAP_EXIT 0
#define TRAP_ERR 65
static volatile sig_atomic_t trap_pending[65];
static volatile sig_atomic_t trap_any;

volatile sig_atomic_t shell_interrupted;
#define EXIT_INTERRUPTED (128 + SIGINT)

/* Signals that end the shell
 * With a trap for EXIT, these signals have to run it first. The handler stops what's running the way Ctrl-C does
 * (shell_interrupted), the shell then runs the trap, and ends with the signal (exec_end_by_signal).
 */
volatile sig_atomic_t shell_terminating;
static volatile sig_atomic_t sigint_during_job;
static const int terminating_signals[] = {SIGHUP,  SIGINT,  SIGQUIT, SIGPIPE, SIGALRM,   SIGTERM,
                                          SIGUSR1, SIGUSR2, SIGXCPU, SIGXFSZ, SIGVTALRM, SIGPROF};
constexpr size_t terminating_signals_count = sizeof(terminating_signals) / sizeof(terminating_signals[0]);

static void exec_terminate_handler(int sig)
{
    if (sig == SIGINT && vm_child_pid) {
        // Ctrl-C while a program runs: it's for the program, and the shell only if that ends by it
        sigint_during_job = 1;
        return;
    }
    shell_terminating = sig;
    shell_interrupted = 1;
}

static void exec_trap_handler(int sig)
{
    if (sig > 0 && sig < 65) {
        trap_pending[sig] = 1;
        trap_any = 1;
    }
}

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

/* Func_Table
 * The shell's functions. Each one is a block on the heap with its name and a copy of its body, freed when it's defined
 * again or unset. Not while it runs: a function can do that to itself.
 */
typedef struct {
    Str name;
    Node* body;
    int running;
    bool removed;  // freed when running gets to 0
    bool exported; // export -f: in the environment of programs, for shells that they start
} Func;

typedef struct Func_Table {
    Func** items;
    size_t count;
    size_t capacity;
} Func_Table;

/* Saved_Var
 * A variable's value before local or a NAME=value prefix changed it, restored afterwards. It owns the value: the
 * variable doesn't have it in the meantime. On the heap, local runs in a deeper call than the function it's for.
 */
typedef struct Saved_Var Saved_Var;
struct Saved_Var {
    Str name;
    Var value; // V_EMPTY when it wasn't set
    char* env; // the environment's value when the variable was exported, NULL when it wasn't
    Saved_Var* next;
};

typedef struct {
    Shell* sh;
    bool forked;      // in a child process (pipeline, subshell, background job): no job control
    int loop_depth;
    int breaks;       // break N: loops left to break out of
    int continues;    // continue N: > 0 while unwinding to the loop to continue
    bool returning;   // return: unwinding to the function call
    int return_status;
    int func_depth;
    bool aborted;     // an expansion error in interactive mode: the rest of the line doesn't run
    Saved_Var* locals; // local variables of the functions running, innermost first
} Exec;

#define EXEC_MAX_FUNC_DEPTH 1000

[[nodiscard]]
static inline bool exec_stopping(Exec* restrict ex)
{
    return shell_interrupted || ex->breaks || ex->continues || ex->returning || ex->aborted || ex->sh->exit_requested;
}

/* sigint_restart
 * Whether SIGINT restarts a blocking read or waitpid (the default). It's off while a builtin that blocks runs, so that
 * Ctrl-C ends it. Only for the shell's own handler (signals.h), a trap for INT keeps its settings.
 */
static void sigint_restart(bool restart)
{
    struct sigaction sa;
    if (sigaction(SIGINT, NULL, &sa) || !(sa.sa_flags & SA_SIGINFO)) {
        return;
    }
    sa.sa_flags = restart ? sa.sa_flags | SA_RESTART : sa.sa_flags & ~SA_RESTART;
    sigaction(SIGINT, &sa, NULL);
}

static int exec_node(Exec* restrict ex, Node* restrict n, Arena scratch);
static int exec_source_text(Exec* restrict ex, Str source, size_t line_base, Arena scratch);
static int exec_simple(Exec* restrict ex, Node* restrict n, Arena scratch, bool no_fork);

/* exec_trap_run
 * Run a trap's command. $? is the same afterwards, like bash.
 */
static void exec_trap_run(Exec* restrict ex, int index, Arena scratch)
{
    Shell* sh = ex->sh;
    Str cmd = sh->traps[index];
    if (!cmd.value || cmd.length < 2 || sh->in_trap) {
        return;
    }
    int status = sh->status;
    sh->in_trap = true;
    Str copy = *estrdup(&cmd, &scratch); // the trap can change itself while it runs
    (void)exec_source_text(ex, copy, sh->lineno, scratch);
    sh->in_trap = false;
    if (!sh->exit_requested) {
        sh->status = status;
    }
}

/* exec_traps_pending
 * Run the traps of signals that arrived.
 */
static void exec_traps_pending(Exec* restrict ex, Arena scratch)
{
    if (!trap_any || ex->sh->in_trap) {
        return;
    }
    trap_any = 0;
    for (int sig = 1; sig < 65; ++sig) {
        if (trap_pending[sig]) {
            trap_pending[sig] = 0;
            exec_trap_run(ex, sig, scratch);
        }
    }
}

/* trap_forget
 * Remove the trap for index from the table. "" isn't allocated.
 */
static void trap_forget(Shell* restrict sh, int index)
{
    if (sh->traps[index].length > 1) {
        free(sh->traps[index].value);
    }
    sh->traps[index] = (Str){0};
}

void exec_traps_child(Shell* restrict sh)
{
    for (size_t i = 0; i < terminating_signals_count; ++i) {
        struct sigaction sa;
        if (!sigaction(terminating_signals[i], NULL, &sa) && sa.sa_handler == exec_terminate_handler) {
            signal(terminating_signals[i], SIG_DFL);
        }
    }
    for (int sig = 1; sig < 65; ++sig) {
        trap_pending[sig] = 0;
        if (sh->traps[sig].length > 1) {
            signal(sig, SIG_DFL);
            trap_forget(sh, sig);
        }
        else if (sh->traps[sig].value) {
            signal(sig, SIG_IGN);
        }
    }
    trap_any = 0;
    shell_terminating = 0;
    watch.pid = 0; // the parent's
    trap_forget(sh, TRAP_EXIT);
    trap_forget(sh, TRAP_ERR);
}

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
        size_t n = word_braces(words[i], scratch, &braced);
        for (size_t k = 0; k < n; ++k) {
            if (!word_expand(braced[k], WF_NONE, sh, scratch, out)) {
                return false;
            }
        }
    }
    return true;
}

/* exec_fields_push
 * Add a word to fields as it is.
 */
static void exec_fields_push(Fields* restrict f, Str s, Arena* restrict scratch)
{
    if (f->count + 1 >= f->cap) {
        size_t capacity = f->cap ? f->cap * 2 : 8;
        Str* v = arena_malloc(scratch, capacity, Str);
        if (f->count) {
            memcpy(v, f->strs, f->count * sizeof(Str));
        }
        f->strs = v;
        f->cap = capacity;
    }
    f->strs[f->count++] = s;
    f->strs[f->count] = (Str){0};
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

/* var_save
 * Move a variable's value to list: the variable is unset until it's assigned, vars_restore_to moves the value back.
 */
static void var_save(Exec* restrict ex, Str name, Saved_Var** restrict list)
{
    Saved_Var* s = heap_malloc(1, Saved_Var);
    s->name = (Str){.value = heap_malloc(name.length, char), .length = name.length};
    memcpy(s->name.value, name.value, name.length - 1);
    Var* v = vars_slot(ex->sh->vars, name);
    if (v) {
        s->value = var_take(v);
    }
    const char* env = getenv(s->name.value);
    if (env) {
        size_t len = strlen(env);
        s->env = heap_malloc(len + 1, char);
        memcpy(s->env, env, len);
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

/* Assign
 * NAME=value, NAME+=value, NAME[sub]=value, NAME=(words), NAME+=(words), before expansion.
 */
typedef struct {
    Str name;
    Str sub;      // the subscript's text, when has_sub
    bool has_sub;
    bool append;  // +=
    bool compound; // the value is ( ... )
    Str value;
} Assign;

/* assign_parse
 * Split an assignment word (p_is_assignment checked its form).
 */
static void assign_parse(Str raw, Assign* restrict a, Arena* restrict scratch)
{
    *a = (Assign){0};
    size_t len = raw.length - 1;
    size_t i = 0;
    while (i < len && raw.value[i] != '[' && raw.value[i] != '=' && raw.value[i] != '+') {
        ++i;
    }
    char* name = arena_malloc(scratch, i + 1, char);
    memcpy(name, raw.value, i);
    a->name = (Str){.value = name, .length = i + 1};
    if (i < len && raw.value[i] == '[') {
        size_t start = ++i;
        int depth = 0;
        for (; i < len; ++i) {
            if (raw.value[i] == '[') {
                ++depth;
            }
            else if (raw.value[i] == ']' && !depth--) {
                break;
            }
        }
        char* sub = arena_malloc(scratch, i - start + 1, char);
        memcpy(sub, raw.value + start, i - start);
        a->sub = (Str){.value = sub, .length = i - start + 1};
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

/* Assign_Item
 * An element of NAME=(...), expanded.
 */
typedef struct {
    enum {
        ITEM_NEXT,  // word: the index after the previous element
        ITEM_INDEX, // [sub]=word: idx, negative counts back from the end of the array
        ITEM_KEY    // of an associative array
    } type;
    bool append; // [sub]+=word
    Str sub;     // the subscript's text
    int64_t idx;
    Str key;
    Str value;
} Assign_Item;

/* Expanded_Assign
 * An assignment whose names, subscripts and values are expanded: storing it evaluates nothing.
 */
typedef struct {
    Str name;
    enum {
        ASSIGN_SCALAR,  // NAME=value
        ASSIGN_ELEMENT, // NAME[sub]=value
        ASSIGN_LIST     // NAME=(...)
    } type;
    bool append; // +=
    bool assoc;  // NAME is an associative array
    bool fresh;  // a new local variable: += starts from nothing, not from the environment's value
    Assign_Item element;
    Assign_Item* items; // the list
    size_t count;
    size_t capacity;
    Str value; // of a scalar
    Str shown; // what set -x prints
} Expanded_Assign;

static void assign_item_push(Expanded_Assign* restrict e, Assign_Item item, Arena* restrict scratch)
{
    if (e->count == e->capacity) {
        size_t capacity = e->capacity ? e->capacity * 2 : 8;
        Assign_Item* items = arena_malloc(scratch, capacity, Assign_Item);
        if (e->count) {
            memcpy(items, e->items, e->count * sizeof(Assign_Item));
        }
        e->items = items;
        e->capacity = capacity;
    }
    e->items[e->count++] = item;
}

/* assign_expand_list
 * The words between the parentheses of NAME=(...): [sub]=value, or words expanded like arguments (split, globbed).
 * For an associative array [key]=value, or key value key value ... like bash 5.1.
 */
[[nodiscard]]
static bool assign_expand_list(Shell* restrict sh, Str text, Expanded_Assign* restrict e, Arena* restrict scratch)
{
    Str inner = {.value = arena_malloc(scratch, text.length - 2, char), .length = text.length - 2};
    memcpy(inner.value, text.value + 1, inner.length - 1);
    Lexemes lexemes = {0};
    lex(inner, &lexemes, scratch);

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
            size_t sub_len = (size_t)(close - w.value) - 1;
            Assign_Item item = {.type = e->assoc ? ITEM_KEY : ITEM_INDEX, .append = close[1] == '+'};
            item.sub = (Str){.value = arena_malloc(scratch, sub_len + 1, char), .length = sub_len + 1};
            memcpy(item.sub.value, w.value + 1, sub_len);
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
            pending_key = (Str){0};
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

/* assign_expand
 * The first half of an assignment: everything that can run code or change other variables ($( ), $((x=1)), ${x:=y}).
 * The variable itself isn't changed, and out has nothing that points to a variable's value.
 * assoc: the variable is an associative array, or will be one when it's stored.
 * Returns: false when expansion failed (printed).
 */
[[nodiscard]]
static bool assign_expand(Shell* restrict sh, Str raw, bool assoc, Expanded_Assign* restrict out,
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

/* assign_store
 * The second half of an assignment: change the variable. Nothing is expanded here.
 * Returns: false when the variable is readonly or a subscript is bad (printed).
 */
[[nodiscard]]
static bool assign_store(Shell* restrict sh, Expanded_Assign* restrict e, Arena* restrict scratch)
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

// the environment variable of an exported function f is BASH_FUNC_f%%, like bash's
#define FUNC_ENV_PREFIX "BASH_FUNC_"
#define FUNC_ENV_SUFFIX "%%"

static void func_unexport(Func* restrict func)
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

/* func_export
 * export -f: bash only takes a value that starts with () {.
 */
static void func_export(Func* restrict func, Arena scratch)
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

[[nodiscard]]
static Func* func_find(Shell* restrict sh, Str name)
{
    Func_Table* t = sh->funcs;
    for (size_t i = 0; t && i < t->count; ++i) {
        if (estrcmp(t->items[i]->name, name)) {
            return t->items[i];
        }
    }
    return NULL;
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
    Func_Table* t = shell->funcs;
    for (size_t i = 0; t && i < t->count; ++i) {
        if (estrcmp(t->items[i]->name, name)) {
            func_remove(t->items[i]);
            t->items[i] = t->items[--t->count];
            return;
        }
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
    if (shell->funcs) {
        for (size_t i = 0; i < shell->funcs->count; ++i) {
            free(shell->funcs->items[i]);
        }
        free(shell->funcs->items);
        free(shell->funcs);
        shell->funcs = NULL;
    }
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

    if (!sh->funcs) {
        sh->funcs = heap_malloc(1, Func_Table);
    }
    Func_Table* t = sh->funcs;
    for (size_t i = 0; i < t->count; ++i) {
        if (estrcmp(t->items[i]->name, name)) {
            bool exported = t->items[i]->exported;
            func_remove(t->items[i]);
            t->items[i] = func;
            if (exported) {
                func_export(func, scratch);
            }
            return;
        }
    }
    if (t->count == t->capacity) {
        size_t capacity = t->capacity ? t->capacity * 2 : 16;
        Func** items = heap_malloc(capacity, Func*);
        if (t->count) {
            memcpy(items, t->items, t->count * sizeof(Func*));
        }
        free(t->items);
        t->items = items;
        t->capacity = capacity;
    }
    t->items[t->count++] = func;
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
    char number[16];
    int n = snprintf(number, sizeof(number), "%d", high);
    if (!vars_set_str(ex->sh, name, (Str){.value = number, .length = (size_t)n + 1})) {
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
            Str with_newline = {.value = arena_malloc(scratch, target.length + 1, char), .length = target.length + 1};
            memcpy(with_newline.value, target.value, target.length - 1);
            with_newline.value[target.length - 1] = '\n';
            int fd = redir_content(with_newline);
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

/* Foreground jobs
 * With job control (the interactive shell, not in a child), a foreground job gets its own process group and the
 * terminal. SIGINT and SIGQUIT are blocked while forking and waiting. Ctrl-C then goes to the job, when it dies from it
 * the rest of the line doesn't run (exec_wait_job).
 */
typedef struct {
    bool active;
    sigset_t old_mask;
    bool has_modes; // the shell's terminal modes, restored after the job (it may leave the terminal raw)
    struct termios modes;
} Fg;

[[nodiscard]]
static inline bool exec_job_control(Exec* restrict ex)
{
    return ex->sh->interactive && !ex->sh->no_job_control && !ex->forked;
}

static void fg_begin(Exec* restrict ex, Fg* restrict fg)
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

static void fg_end(Exec* restrict ex, Fg* restrict fg)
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

/* Job_Source
 * What a foreground job runs, for its text when it's stopped (computed only then).
 */
typedef struct {
    Node* node;
    Str* argv;
    size_t argc;
} Job_Source;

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

/* exec_wait_job
 * Wait for the processes of a foreground job (resumed: a job from the table, continued by fg).
 * With job control, a job that's stopped (Ctrl-Z) goes in the job table and the shell gets the terminal back.
 * Returns: the status of the last process (with set -o pipefail of the last that failed), 128 + the signal when
 * the job was stopped.
 */
[[nodiscard]]
static int exec_wait_job(Exec* restrict ex, Fg* restrict fg, pid_t* restrict pids, size_t count,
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
    size_t i = 1;
    for (; i < argc && argv[i].value[0] == '-' && argv[i].value[1]; ++i) {
        if (estrcmp(argv[i], Str_Lit("--"))) {
            ++i;
            break;
        }
        for (const char* c = argv[i].value + 1; *c; ++c) {
            if (*c == 'c') {
                clear = true;
            }
            else if (*c == 'l') {
                login = true;
            }
            else if (*c == 'a' && (c[1] || i + 1 < argc)) {
                name = c[1] ? Str_Get((char*)c + 1) : argv[++i];
                break;
            }
            else {
                tty_fprintln(stderr, "ncsh: exec: -%c: %s", *c,
                             *c == 'a' ? "option requires an argument" : "invalid option");
                return 2;
            }
        }
    }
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
        char number[32];
        snprintf(number, sizeof(number), "%ld", strtol(old_level, NULL, 10) - 1);
        setenv("SHLVL", number, 1);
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
static int exec_builtin_suspend(Exec* restrict ex, Str* restrict argv, size_t argc)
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


/* Builtins that need the executor */

static int exec_source_text(Exec* restrict ex, Str source, size_t line_base, Arena scratch);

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
static int exec_builtin_loop_control(Exec* restrict ex, Str* restrict argv, size_t argc, bool is_break)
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
    if (is_break) {
        ex->breaks = n;
    }
    else {
        ex->continues = n;
    }
    return EXIT_SUCCESS;
}

[[nodiscard]]
static int exec_builtin_return(Exec* restrict ex, Str* restrict argv, size_t argc)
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
    size_t capacity = 4096, len = 0;
    char* buf = arena_malloc(scratch, capacity, char);
    size_t r;
    while ((r = fread(buf + len, 1, capacity - len - 1, f)) > 0) {
        len += r;
        if (len + 1 >= capacity) {
            char* grown = arena_malloc(scratch, capacity * 2, char);
            memcpy(grown, buf, len);
            buf = grown;
            capacity *= 2;
        }
    }
    fclose(f);
    buf[len] = 0;

    // arguments after the file are its positional parameters while it runs
    Params_Save saved = {0};
    if (argc > 2) {
        saved = params_replace(ex->sh, argv + 2, argc - 2);
    }
    ++ex->func_depth; // return works in a sourced file
    frames_push(ex->sh, "source", false);
    int status = exec_source_text(ex, (Str){.value = buf, .length = len + 1}, 1, *scratch);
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

static const Str exec_own_builtins[] = {
    Str_Init("break"), Str_Init("continue"), Str_Init("return"), Str_Init("local"), Str_Init("eval"), Str_Init("."),
    Str_Init("source"), Str_Init("exec"), Str_Init("command"), Str_Init("type"), Str_Init(":"), Str_Init("test"),
    Str_Init("["), Str_Init("wait"), Str_Init("export"), Str_Init("read"), Str_Init("readonly"), Str_Init("printf"),
    Str_Init("declare"), Str_Init("typeset"), Str_Init("jobs"), Str_Init("fg"), Str_Init("bg"), Str_Init("kill"),
    Str_Init("disown"), Str_Init("trap"), Str_Init("mapfile"), Str_Init("readarray"), Str_Init("builtin"),
    Str_Init("shopt"), Str_Init("fc"), Str_Init("logout"), Str_Init("suspend"),
};

const char* exec_name(Shell* restrict shell, size_t i)
{
    constexpr size_t reserved_count = sizeof(exec_reserved_words) / sizeof(exec_reserved_words[0]);
    constexpr size_t builtin_count = sizeof(exec_own_builtins) / sizeof(exec_own_builtins[0]);
    if (i < reserved_count) {
        return exec_reserved_words[i].value;
    }
    i -= reserved_count;
    if (i < builtin_count) {
        return exec_own_builtins[i].value;
    }
    i -= builtin_count;
    size_t more_count = 0;
    while (more_name(more_count).value) {
        ++more_count;
    }
    if (i < more_count) {
        return more_name(i).value;
    }
    i -= more_count;
    return shell->funcs && i < shell->funcs->count ? shell->funcs->items[i]->name.value : NULL;
}

[[nodiscard]]
static bool exec_is_own_builtin(Str name)
{
    for (size_t i = 0; i < sizeof(exec_own_builtins) / sizeof(exec_own_builtins[0]); ++i) {
        if (estrcmp(name, exec_own_builtins[i])) {
            return true;
        }
    }
    return more_is(name);
}

/* type_programs
 * The programs named name in $PATH: the first, or all of them. style: as type prints it, see exec_builtin_type.
 * Returns: how many.
 */
[[nodiscard]]
static size_t type_programs(Exec* restrict ex, Str name, char style, bool all, Arena* restrict scratch)
{
    const char* hashed = all ? NULL : hash_path(ex->sh, name);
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
    size_t i = 1;
    for (; i < argc && argv[i].value[0] == '-' && argv[i].value[1]; ++i) {
        if (estrcmp(argv[i], Str_Lit("--"))) {
            ++i;
            break;
        }
        for (const char* c = argv[i].value + 1; *c; ++c) {
            if (!strchr("afptP", *c)) {
                tty_fprintln(stderr, "ncsh: type: -%c: invalid option", *c);
                return 2;
            }
            all |= *c == 'a';
            functions &= *c != 'f';
            style = *c == 't' || *c == 'p' || *c == 'P' ? *c : style;
        }
    }

    int status = EXIT_SUCCESS;
    for (; i < argc; ++i) {
        Str name = argv[i];
        bool reserved = false;
        for (size_t k = 0; k < sizeof(exec_reserved_words) / sizeof(exec_reserved_words[0]); ++k) {
            reserved |= estrcmp(name, exec_reserved_words[k]);
        }
        Str alias = ex->sh->shopt[SHOPT_EXPAND_ALIASES] ? alias_check(name) : (Str){0};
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

/* exec_wait_background
 * Wait for a background job to finish (wait, not job control: a stopped job keeps it waiting). Returns: its status, or
 * 128 + the signal that interrupted it.
 */
static void exec_child_handler([[maybe_unused]] int sig)
{
}

/* trap_signal_pending
 * A signal with a trap that hasn't run yet. Not SIGCHLD: every job that ends would end wait.
 */
[[nodiscard]]
static int trap_signal_pending()
{
    for (int sig = 1; trap_any && sig < 65; ++sig) {
        if (trap_pending[sig] && sig != SIGCHLD) {
            return sig;
        }
    }
    return 0;
}

/* Wait_Signals
 * While a builtin waits for jobs, signals are blocked except in sigsuspend: one that arrives before it isn't missed.
 */
typedef struct {
    sigset_t old_mask;
    struct sigaction old_chld;
    bool default_chld;
} Wait_Signals;

static void wait_signals_begin(Wait_Signals* restrict w)
{
    sigset_t all;
    sigfillset(&all);
    sigprocmask(SIG_SETMASK, &all, &w->old_mask);
    struct sigaction chld = {.sa_handler = exec_child_handler};
    sigemptyset(&chld.sa_mask);
    sigaction(SIGCHLD, NULL, &w->old_chld);
    w->default_chld = !(w->old_chld.sa_flags & SA_SIGINFO) && w->old_chld.sa_handler == SIG_DFL;
    if (w->default_chld) { // without a handler it doesn't end sigsuspend
        sigaction(SIGCHLD, &chld, NULL);
    }
}

static void wait_signals_end(Wait_Signals* restrict w)
{
    if (w->default_chld) {
        sigaction(SIGCHLD, &w->old_chld, NULL);
    }
    sigprocmask(SIG_SETMASK, &w->old_mask, NULL);
}

[[nodiscard]]
static int exec_wait_background(Processes* restrict pcs, Job* restrict job, bool* restrict interrupted)
{
    Wait_Signals masked;
    wait_signals_begin(&masked);
    int status = 0;
    for (size_t i = 0; i < job->count && !*interrupted;) {
        int st;
        pid_t r = job->done[i] ? 0 : waitpid(job->pids[i], &st, WNOHANG);
        if (r > 0) {
            (void)jobs_update(pcs, r, st);
        }
        if (job->done[i] || r == -1) { // -1: reaped elsewhere
            job->done[i] = true;
            ++i;
            continue;
        }
        int sig = shell_interrupted ? SIGINT : trap_signal_pending();
        if (sig) { // Ctrl-C or a signal with a trap ends the wait, the job goes on
            *interrupted = true;
            status = 128 + sig;
            continue;
        }
        sigsuspend(&masked.old_mask);
    }
    wait_signals_end(&masked);
    if (*interrupted) {
        return status;
    }
    status = jobs_status(job);
    pid_t last = job->count ? job->pids[job->count - 1] : 0;
    jobs_finish(pcs, job);
    if (last) {
        jobs_waited(pcs, last);
    }
    return status;
}

/* exec_wait_next
 * wait -n: for the next one of the jobs in args to end, of all jobs without any. One that ended and that wait hasn't
 * returned yet counts too, like in bash 5.3. id is set to its process id, 0 when there's none to wait for.
 */
[[nodiscard]]
static int exec_wait_next(Exec* restrict ex, Str* restrict args, size_t count, pid_t* restrict id,
                          bool* restrict interrupted)
{
    Processes* pcs = &ex->sh->pcs;
    Wait_Signals masked;
    wait_signals_begin(&masked);
    int status = 127;
    while (true) {
        jobs_poll(pcs);
        bool running = false;
        Finished* ended = count ? NULL : jobs_unwaited(pcs, 0);
        Job* done = NULL;
        for (size_t i = 0; i < (count ? count : pcs->count) && !ended && !done; ++i) {
            Job* job;
            if (!count) {
                job = pcs->jobs[i];
            }
            else if (args[i].value[0] == '%') {
                job = jobs_find_spec(pcs, args[i].value, NULL);
            }
            else {
                pid_t pid = (pid_t)strtol(args[i].value, NULL, 10);
                job = jobs_find_pid(pcs, pid);
                ended = job || pid <= 0 ? NULL : jobs_unwaited(pcs, pid);
            }
            if (job && job->state == JOB_DONE) {
                done = job;
            }
            running |= job != NULL;
        }
        if (done) {
            *id = done->pids[done->count - 1];
            status = jobs_status(done);
            jobs_finish(pcs, done);
            jobs_waited(pcs, *id);
            break;
        }
        if (ended) {
            *id = ended->pid;
            status = jobs_exit_status(ended->status);
            ended->unwaited = false;
            break;
        }
        int sig = shell_interrupted ? SIGINT : trap_signal_pending();
        if (sig || !running) {
            *interrupted = sig;
            status = sig ? 128 + sig : 127;
            break;
        }
        sigsuspend(&masked.old_mask);
    }
    wait_signals_end(&masked);
    return status;
}

/* exec_wait_pid
 * wait PID: for a job, or a process that ended before.
 */
[[nodiscard]]
static int exec_wait_pid(Exec* restrict ex, pid_t pid, bool* restrict interrupted)
{
    Processes* pcs = &ex->sh->pcs;
    int status;
    Job* job = jobs_find_pid(pcs, pid);
    if (!job && jobs_recall(pcs, pid, &status)) {
        jobs_waited(pcs, pid);
        return status;
    }
    int st;
    pid_t child = job ? 0 : waitpid(pid, &st, WNOHANG);
    if (child > 0) { // a process substitution that ended
        jobs_remember(pcs, child, st);
        return jobs_exit_status(st);
    }
    if (!job && !child) { // one that runs
        job = jobs_add(pcs, 0, &pid, 1, "", JOB_RUNNING);
    }
    if (!job) {
        tty_fprintln(stderr, "ncsh: wait: pid %ld is not a child of this shell", (long)pid);
        return 127;
    }
    return exec_wait_background(pcs, job, interrupted);
}

/* exec_builtin_wait
 * wait [-fn] [-p VAR] [%JOB | PID]...: wait for background jobs, all of them without arguments. The status is the last
 * one's. -n: only for the next one to end. -p: store its process id in VAR.
 */
[[nodiscard]]
static int exec_builtin_wait(Exec* restrict ex, Str* restrict argv, size_t argc)
{
    Processes* pcs = &ex->sh->pcs;
    bool interrupted = false, next = false;
    Str var = {0};
    size_t i = 1;
    for (; i < argc && argv[i].value[0] == '-' && argv[i].value[1]; ++i) {
        if (estrcmp(argv[i], Str_Lit("--"))) {
            ++i;
            break;
        }
        for (const char* c = argv[i].value + 1; *c; ++c) {
            if (*c == 'n') {
                next = true;
            }
            else if (*c == 'p' && (c[1] || i + 1 < argc)) {
                var = c[1] ? Str_Get((char*)c + 1) : argv[++i];
                break;
            }
            else if (*c != 'f') { // without it, a job that changes state would also end bash's wait
                tty_fprintln(stderr, "ncsh: wait: -%c: %s", *c,
                             *c == 'p' ? "option requires an argument" : "invalid option");
                return 2;
            }
        }
    }
    if (var.value && (!scan_is_name(var) || !vars_unset(ex->sh, var))) {
        tty_fprintln(stderr, "ncsh: wait: `%s': not a valid identifier", var.value);
        return EXIT_FAILURE;
    }

    int status = EXIT_SUCCESS;
    pid_t id = 0;
    if (next) {
        status = exec_wait_next(ex, argv + i, argc - i, &id, &interrupted);
    }
    else if (i >= argc) {
        while (jobs_count(pcs)) {
            int rv = exec_wait_background(pcs, pcs->jobs[0], &interrupted);
            if (interrupted) {
                return rv;
            }
        }
        jobs_waited(pcs, 0);
    }
    for (; !next && i < argc && !interrupted; ++i) {
        const char* arg = argv[i].value;
        if (arg[0] == '%') {
            Job* job = jobs_find_spec(pcs, arg, "wait");
            id = job && job->count ? job->pids[job->count - 1] : 0;
            status = job ? exec_wait_background(pcs, job, &interrupted) : 127;
            continue;
        }
        char* end;
        long pid = strtol(arg, &end, 10);
        if (*end || pid <= 0) {
            tty_fprintln(stderr, "ncsh: wait: `%s': not a pid or valid job spec", arg);
            status = EXIT_FAILURE;
            continue;
        }
        id = (pid_t)pid;
        status = exec_wait_pid(ex, id, &interrupted);
    }
    if (var.value && id) {
        char number[32];
        int n = snprintf(number, sizeof(number), "%ld", (long)id);
        if (!vars_set_str(ex->sh, var, (Str){.value = number, .length = (size_t)n + 1})) {
            return EXIT_FAILURE;
        }
    }
    return status;
}

/* exec_builtin_jobs
 * jobs [-lp] [%JOB...]: the jobs, then the ones that finished are forgotten.
 */
[[nodiscard]]
static int exec_builtin_jobs(Exec* restrict ex, Str* restrict argv, size_t argc)
{
    Processes* pcs = &ex->sh->pcs;
    bool long_format = false, pids_only = false;
    size_t i = 1;
    for (; i < argc && argv[i].value[0] == '-' && argv[i].value[1]; ++i) {
        for (const char* c = argv[i].value + 1; *c; ++c) {
            if (*c == 'l') {
                long_format = true;
            }
            else if (*c == 'p') {
                pids_only = true;
            }
            else if (*c != 'r' && *c != 's') {
                tty_fprintln(stderr, "ncsh: jobs: -%c: invalid option", *c);
                return 2;
            }
        }
    }
    fflush(stdout);
    jobs_poll(pcs);
    int status = EXIT_SUCCESS;
    for (size_t k = 0; k < pcs->count; ++k) {
        Job* job = pcs->jobs[k];
        if (i < argc) {
            bool listed = false;
            for (size_t a = i; a < argc; ++a) {
                Job* wanted = jobs_find_spec(pcs, argv[a].value, "jobs");
                listed |= wanted == job;
            }
            if (!listed) {
                continue;
            }
        }
        if (pids_only) {
            tty_println("%d", job->pgid ? job->pgid : job->pids[0]);
        }
        else {
            jobs_print(pcs, job, stdout, long_format);
        }
    }
    jobs_notify(pcs, false); // shown as Done above, now gone
    return status;
}

[[nodiscard]]
static Job* exec_job_arg(Exec* restrict ex, Str* restrict argv, size_t argc, const char* restrict builtin)
{
    return jobs_find_spec(&ex->sh->pcs, argc > 1 ? argv[1].value : NULL, builtin);
}

/* job_signal
 * Send sig to a job: its process group with job control, otherwise each process.
 */
static int job_signal(Job* restrict job, int sig)
{
    if (job->pgid) {
        return kill(-job->pgid, sig);
    }
    int rv = 0;
    for (size_t i = 0; i < job->count; ++i) {
        if (!job->done[i] && kill(job->pids[i], sig)) {
            rv = -1;
        }
    }
    return rv;
}

/* exec_builtin_fg
 * fg [%JOB]: continue the job in the foreground, with the terminal.
 */
[[nodiscard]]
static int exec_builtin_fg(Exec* restrict ex, Str* restrict argv, size_t argc, Arena scratch)
{
    if (!exec_job_control(ex)) {
        tty_fprintln(stderr, "ncsh: fg: no job control");
        return EXIT_FAILURE;
    }
    jobs_poll(&ex->sh->pcs);
    Job* job = exec_job_arg(ex, argv, argc, "fg");
    if (!job) {
        return EXIT_FAILURE;
    }
    tty_println("%s", job->text);
    Fg fg = {0};
    fg_begin(ex, &fg);
    if (job->has_tmodes) {
        tcsetattr(STDIN_FILENO, TCSADRAIN, &job->tmodes);
    }
    for (size_t i = 0; i < job->count; ++i) {
        job->stopped[i] = false;
    }
    job->state = JOB_RUNNING;
    if (job->pgid) {
        tcsetpgrp(STDIN_FILENO, job->pgid);
    }
    (void)job_signal(job, SIGCONT);
    Job_Source src = {0};
    pid_t pids[JOB_MAX_PROCS]; // copied: the job is freed when it ends
    memcpy(pids, job->pids, sizeof(pids));
    int status = exec_wait_job(ex, &fg, pids, job->count, &src, job, scratch);
    fg_end(ex, &fg);
    return status;
}

/* exec_builtin_bg
 * bg [%JOB...]: continue stopped jobs in the background.
 */
[[nodiscard]]
static int exec_builtin_bg(Exec* restrict ex, Str* restrict argv, size_t argc)
{
    if (!exec_job_control(ex)) {
        tty_fprintln(stderr, "ncsh: bg: no job control");
        return EXIT_FAILURE;
    }
    Processes* pcs = &ex->sh->pcs;
    jobs_poll(pcs);
    int status = EXIT_SUCCESS;
    size_t i = 1;
    do {
        Job* job = jobs_find_spec(pcs, i < argc ? argv[i].value : NULL, "bg");
        if (!job) {
            status = EXIT_FAILURE;
            continue;
        }
        for (size_t p = 0; p < job->count; ++p) {
            job->stopped[p] = false;
        }
        job->state = JOB_RUNNING;
        (void)job_signal(job, SIGCONT);
        char mark = job->number == pcs->current ? '+' : job->number == pcs->previous ? '-' : ' ';
        tty_println("[%d]%c %s &", job->number, mark, job->text);
    } while (++i < argc);
    return status;
}

/* exec_builtin_disown
 * disown [-a] [%JOB...]: forget jobs, they keep running.
 */
[[nodiscard]]
static int exec_builtin_disown(Exec* restrict ex, Str* restrict argv, size_t argc)
{
    Processes* pcs = &ex->sh->pcs;
    if (argc > 1 && estrcmp(argv[1], Str_Lit("-a"))) {
        jobs_clear(pcs);
        return EXIT_SUCCESS;
    }
    int status = EXIT_SUCCESS;
    size_t i = 1;
    do {
        Job* job = jobs_find_spec(pcs, i < argc ? argv[i].value : NULL, "disown");
        if (!job) {
            status = EXIT_FAILURE;
            continue;
        }
        jobs_remove(pcs, job);
    } while (++i < argc);
    return status;
}

/* shell_quote
 * v in single quotes, so that the shell reads it back as it is.
 */
[[nodiscard]]
static Str shell_quote(Str v, Arena* restrict scratch)
{
    char* out = arena_malloc(scratch, v.length * 4 + 2, char); // a ' is 4 characters
    size_t n = 0;
    out[n++] = '\'';
    for (const char* c = v.value; *c; ++c) {
        if (*c == '\'') {
            memcpy(out + n, "'\\''", 4);
            n += 4;
        }
        else {
            out[n++] = *c;
        }
    }
    out[n++] = '\'';
    return (Str){.value = out, .length = n + 1};
}

/* trap_index
 * The trap a condition names: a signal (INT, SIGINT, 2), EXIT (or 0), or ERR. -1 when it isn't one.
 */
[[nodiscard]]
static int trap_index(Str name)
{
    const char* spec = name.value;
    if (!strcasecmp(spec, "EXIT") || estrcmp(name, Str_Lit("0"))) {
        return TRAP_EXIT;
    }
    if (!strcasecmp(spec, "ERR")) {
        return TRAP_ERR;
    }
    if (!strcasecmp(spec, "DEBUG") || !strcasecmp(spec, "RETURN")) {
        return -2; // accepted, never run
    }
    int sig = signal_number(spec);
    return sig > 0 && sig < 65 ? sig : -1;
}

static void trap_print(Shell* restrict sh, int index, Arena scratch)
{
    Str cmd = sh->traps[index];
    if (!cmd.value) {
        return;
    }
    const char* name = index == TRAP_EXIT ? "EXIT" : index == TRAP_ERR ? "ERR" : signal_name(index);
    tty_println("trap -- %s %s%s", shell_quote(cmd, &scratch).value,
                index == TRAP_EXIT || index == TRAP_ERR ? "" : "SIG", name ? name : "?");
}

/* trap_set
 * Set the trap for index: NULL resets it, "" ignores the signal, anything else runs on the signal.
 */
static void trap_set(Exec* restrict ex, int index, const char* restrict cmd)
{
    Shell* sh = ex->sh;
    if (index > 0 && index < 64 && (sh->trap_locked & ((uint64_t)1 << index))) {
        return; // ignored when the script started: like bash, it can't be trapped or reset
    }
    trap_forget(sh, index);
    if (cmd && *cmd) {
        size_t size = strlen(cmd) + 1;
        sh->traps[index] = (Str){.value = heap_malloc(size, char), .length = size};
        memcpy(sh->traps[index].value, cmd, size);
    }
    else if (cmd) {
        sh->traps[index] = Str_Lit("");
    }
    if (index == TRAP_EXIT && cmd && *cmd) {
        struct sigaction sa = {.sa_handler = exec_terminate_handler}; // not SA_RESTART: what waits ends
        sigemptyset(&sa.sa_mask);
        for (size_t i = 0; i < terminating_signals_count; ++i) {
            struct sigaction current;
            if (!sigaction(terminating_signals[i], NULL, &current) && !(current.sa_flags & SA_SIGINFO) &&
                current.sa_handler == SIG_DFL) {
                sigaction(terminating_signals[i], &sa, NULL);
            }
        }
    }
    if (index == TRAP_EXIT || index == TRAP_ERR) {
        return;
    }

    struct sigaction sa = {0};
    sigemptyset(&sa.sa_mask);
    if (!cmd) { // back to how the shell handles it
        bool shell_handles = sh->interactive && (index == SIGINT || index == SIGQUIT || index == SIGTERM);
        bool shell_ignores = sh->interactive && (index == SIGTSTP || index == SIGTTIN || index == SIGTTOU);
        if (shell_handles) {
            sa.sa_sigaction = signal_handler;
            sa.sa_flags = SA_SIGINFO | SA_RESTART;
        }
        else {
            sa.sa_handler = shell_ignores ? SIG_IGN : SIG_DFL;
            for (size_t i = 0; i < terminating_signals_count; ++i) {
                if (terminating_signals[i] == index && sh->traps[TRAP_EXIT].length > 1) {
                    sa.sa_handler = exec_terminate_handler;
                }
            }
        }
    }
    else if (!*cmd) {
        sa.sa_handler = SIG_IGN;
    }
    else {
        sa.sa_handler = exec_trap_handler;
        sa.sa_flags = SA_RESTART;
    }
    sigaction(index, &sa, NULL);
}

/* exec_builtin_trap
 * trap [-lp] [[COMMAND] CONDITION...]: run COMMAND when a signal arrives, at EXIT, or after a command fails (ERR).
 * trap - SIG resets, trap '' SIG ignores the signal, trap and trap -p list them.
 */
[[nodiscard]]
static int exec_builtin_trap(Exec* restrict ex, Str* restrict argv, size_t argc, Arena* restrict scratch)
{
    Shell* sh = ex->sh;
    size_t i = 1;
    if (i < argc && estrcmp(argv[i], Str_Lit("-l"))) {
        signal_list(stdout);
        return EXIT_SUCCESS;
    }
    bool print = false;
    if (i < argc && estrcmp(argv[i], Str_Lit("-p"))) {
        print = true;
        ++i;
    }
    if (i < argc && estrcmp(argv[i], Str_Lit("--"))) {
        ++i;
    }
    if (i >= argc || print) {
        if (i >= argc) {
            for (int k = 0; k < 66; ++k) {
                trap_print(sh, k, *scratch);
            }
        }
        for (; i < argc; ++i) {
            int index = trap_index(argv[i]);
            if (index >= 0) {
                trap_print(sh, index, *scratch);
            }
        }
        return EXIT_SUCCESS;
    }

    // trap SIG..., trap N...: reset them (the first argument is a condition, not a command)
    const char* cmd = argv[i].value;
    bool is_reset = estrcmp(argv[i], Str_Lit("-"));
    bool reset = is_reset;
    bool first_is_number = cmd[0] >= '0' && cmd[0] <= '9' && signal_number(cmd) >= 0;
    if (argc - i == 1 || first_is_number) {
        reset = true;
    }
    else {
        ++i;
    }
    if (reset && !is_reset && !first_is_number && argc - i != 1) {
        reset = false;
    }

    int status = EXIT_SUCCESS;
    for (; i < argc; ++i) {
        int index = trap_index(argv[i]);
        if (index == -2) {
            continue;
        }
        if (index < 0) {
            tty_fprintln(stderr, "ncsh: trap: %s: invalid signal specification", argv[i].value);
            status = EXIT_FAILURE;
            continue;
        }
        if (index == SIGKILL || index == SIGSTOP) {
            continue; // they can't be caught: accepted and ignored, like bash
        }
        trap_set(ex, index, reset ? NULL : cmd);
    }
    return status;
}

/* exec_builtin_kill
 * kill [-s SIG | -n NUM | -SIG] PID|%JOB..., kill -l [NUM]: send a signal (TERM by default).
 */
[[nodiscard]]
static int exec_builtin_kill(Exec* restrict ex, Str* restrict argv, size_t argc)
{
    int sig = SIGTERM;
    size_t i = 1;
    if (i < argc && (estrcmp(argv[i], Str_Lit("-l")) || estrcmp(argv[i], Str_Lit("-L")))) {
        if (i + 1 < argc) { // kill -l 15: TERM, kill -l TERM: 15
            for (size_t k = i + 1; k < argc; ++k) {
                bool numeric = argv[k].value[0] >= '0' && argv[k].value[0] <= '9';
                int n = numeric ? atoi(argv[k].value) : signal_number(argv[k].value);
                if (numeric && n > 128) {
                    n -= 128; // an exit status, 128 + the signal
                }
                if (numeric && !signal_name(n)) {
                    n = -1;
                }
                if (n < 0) {
                    tty_fprintln(stderr, "ncsh: kill: %s: invalid signal specification", argv[k].value);
                    return EXIT_FAILURE;
                }
                if (numeric) {
                    tty_println("%s", signal_name(n));
                }
                else {
                    tty_println("%d", n);
                }
            }
        }
        else {
            signal_list(stdout);
        }
        return EXIT_SUCCESS;
    }
    if (i < argc && (estrcmp(argv[i], Str_Lit("-s")) || estrcmp(argv[i], Str_Lit("-n")))) {
        if (i + 1 >= argc || (sig = signal_number(argv[i + 1].value)) < 0) {
            tty_fprintln(stderr, "ncsh: kill: %s: invalid signal specification", i + 1 < argc ? argv[i + 1].value : "");
            return EXIT_FAILURE;
        }
        i += 2;
    }
    else if (i < argc && argv[i].value[0] == '-' && argv[i].value[1] && !estrcmp(argv[i], Str_Lit("--"))) {
        if ((sig = signal_number(argv[i].value + 1)) < 0) {
            tty_fprintln(stderr, "ncsh: kill: %s: invalid signal specification", argv[i].value + 1);
            return EXIT_FAILURE;
        }
        ++i;
    }
    if (i < argc && estrcmp(argv[i], Str_Lit("--"))) {
        ++i;
    }
    if (i >= argc) {
        tty_fprintln(stderr,
                     "kill: usage: kill [-s sigspec | -n signum | -sigspec] pid | jobspec ... or kill -l [sigspec]");
        return 2;
    }

    int status = EXIT_SUCCESS;
    for (; i < argc; ++i) {
        const char* target = argv[i].value;
        if (target[0] == '%') {
            Job* job = jobs_find_spec(&ex->sh->pcs, target, "kill");
            if (!job || job_signal(job, sig)) {
                if (job) {
                    tty_fprintln(stderr, "ncsh: kill: %s: %s", target, strerror(errno));
                }
                status = EXIT_FAILURE;
            }
            else if (job->state == JOB_STOPPED && sig != SIGSTOP && sig != SIGTSTP && sig != SIGTTIN &&
                     sig != SIGTTOU) {
                (void)job_signal(job, SIGCONT); // like bash: a stopped job gets the signal when it continues
                job->state = JOB_RUNNING;
            }
            continue;
        }
        char* end;
        long pid = strtol(target, &end, 10);
        if (*end || end == target) {
            tty_fprintln(stderr, "ncsh: kill: %s: arguments must be process or job IDs", target);
            status = EXIT_FAILURE;
            continue;
        }
        if (kill((pid_t)pid, sig)) {
            tty_fprintln(stderr, "ncsh: kill: (%ld) - %s", pid, strerror(errno));
            status = EXIT_FAILURE;
        }
    }
    return status;
}



/* exec_is_assignment_word
 * NAME=..., NAME+=..., NAME[sub]=...: an argument of local, declare, export and readonly that's an assignment.
 */
[[nodiscard]]
static bool exec_is_assignment_word(Str w)
{
    size_t len = w.length ? w.length - 1 : 0;
    const char* s = w.value;
    if (!len || !scan_is_name_start(s[0])) {
        return false;
    }
    size_t i = 1;
    while (i < len && scan_is_name_char(s[i])) {
        ++i;
    }
    if (i < len && s[i] == '[') {
        const char* close = strchr(s + i, ']');
        if (!close) {
            return false;
        }
        i = (size_t)(close - s) + 1;
    }
    if (i < len && s[i] == '+') {
        ++i;
    }
    return i < len && s[i] == '=';
}

[[nodiscard]]
static bool exec_is_declaration(Str name)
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
    if (all && sh->funcs && sh->funcs->count) {
        count = sh->funcs->count;
        names = arena_malloc(scratch, count, Str);
        for (size_t i = 0; i < count; ++i) {
            names[i] = sh->funcs->items[i]->name;
        }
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
    for (size_t i = 0; !count && sh->funcs && i < sh->funcs->count; ++i) {
        Func* func = sh->funcs->items[i];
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

/* exec_builtin_declare
 * local, declare (typeset), readonly and export: [-aAgilnprux] NAME[=VALUE]... and NAME=(words) for arrays.
 * Assignment arguments arrive unexpanded and are expanded as assignments (no field splitting), like bash.
 * In a function, local and declare (without -g) make the variables local.
 */
[[nodiscard]]
static int exec_builtin_declare(Exec* restrict ex, Str* restrict argv, size_t argc, Arena* restrict scratch,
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
        for (size_t k = 0; k < sh->vars->capacity; ++k) { // without a value they aren't in the environment
            Var_Entry* entry = sh->vars->slots[k];
            if (entry && entry->var.type == V_EMPTY && entry->var.attrs.exported &&
                !vars_env_get(sh->vars, entry->name)) {
                tty_println("declare -x %s", entry->name.value);
            }
        }
        fflush(stdout);
        return EXIT_SUCCESS;
    }
    if (i >= argc || (opt_p && kind != DECL_EXPORT && i >= argc)) {
        for (size_t k = 0; k < sh->vars->capacity; ++k) {
            Var_Entry* entry = sh->vars->slots[k];
            if (!entry || (entry->var.type == V_EMPTY && !entry->var.readonly)) {
                continue;
            }
            Var* v = &entry->var;
            if (kind == DECL_READONLY && !v->readonly) {
                continue;
            }
            tty_println("%s", word_declaration(entry->name, v, sh, scratch).value);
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
        bool assign = exec_is_assignment_word(arg);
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

/* exec_builtin_mapfile
 * mapfile [-d DELIM] [-n COUNT] [-O ORIGIN] [-s COUNT] [-t] [-u FD] [ARRAY], readarray: the lines of the input into
 * ARRAY (MAPFILE by default). -t removes the delimiter, -s skips lines, -n reads at most COUNT, -O starts at ORIGIN
 * (and keeps the array's other elements).
 */
[[nodiscard]]
static int exec_builtin_mapfile(Exec* restrict ex, Str* restrict argv, size_t argc, Arena* restrict scratch)
{
    const char* cmd = argv[0].value;
    char delim = '\n';
    long long max = 0, origin = 0, skip = 0, quantum = 5000;
    const char* callback = NULL;
    bool strip = false, has_origin = false;
    int fd = STDIN_FILENO;
    size_t i = 1;
    for (; i < argc && argv[i].value[0] == '-' && argv[i].value[1]; ++i) {
        const char* opt = argv[i].value;
        if (estrcmp(argv[i], Str_Lit("--"))) {
            ++i;
            break;
        }
        for (const char* c = opt + 1; *c; ++c) {
            if (*c == 't') {
                strip = true;
                continue;
            }
            if (!strchr("dnOsuCc", *c)) {
                tty_fprintln(stderr, "ncsh: %s: -%c: invalid option", cmd, *c);
                return 2;
            }
            if (!c[1] && i + 1 >= argc) {
                tty_fprintln(stderr, "ncsh: %s: -%c: option requires an argument", cmd, *c);
                return 2;
            }
            const char* value = c[1] ? c + 1 : argv[++i].value;
            char* end;
            switch (*c) {
            case 'd': delim = value[0]; break; // -d '': NUL
            case 'n': max = atoll(value); break;
            case 'O':
                origin = atoll(value);
                has_origin = true;
                break;
            case 's': skip = atoll(value); break;
            case 'u': fd = atoi(value); break;
            case 'C': callback = value; break;
            case 'c':
                quantum = strtoll(value, &end, 10);
                if (*end || quantum < 1) {
                    tty_fprintln(stderr, "ncsh: %s: %s: invalid callback quantum", cmd, value);
                    return EXIT_FAILURE;
                }
                break;
            }
            break;
        }
    }
    Str name = i < argc ? argv[i] : Str_Lit("MAPFILE");
    if (!scan_is_name(name)) {
        tty_fprintln(stderr, "ncsh: %s: `%s': not a valid identifier", cmd, name.value);
        return EXIT_FAILURE;
    }
    Array* arr = vars_array(ex->sh, name, !has_origin);
    if (!arr) {
        return EXIT_FAILURE;
    }

    // with -n a byte at a time, so the rest of the input is left for the commands after it
    size_t capacity = 256, len = 0;
    char* line = arena_malloc(scratch, capacity, char);
    long long lines = 0, stored = 0;
    char buf[4096];
    ssize_t have = 0, at = 0;
    bool eof = false;
    while (!eof && (!max || stored < max)) {
        if (shell_interrupted) {
            return EXIT_INTERRUPTED;
        }
        char c;
        if (max) {
            ssize_t r = read(fd, &c, 1);
            if (r < 0 && errno == EINTR) {
                continue;
            }
            if (r <= 0) {
                eof = true;
            }
        }
        else {
            if (at >= have) {
                have = read(fd, buf, sizeof(buf));
                at = 0;
                if (have < 0 && errno == EINTR) {
                    have = 0;
                    continue;
                }
                if (have <= 0) {
                    eof = true;
                }
            }
            if (!eof) {
                c = buf[at++];
            }
        }
        if (!eof) {
            if (len + 2 >= capacity) {
                char* grown = arena_malloc(scratch, capacity * 2, char);
                memcpy(grown, line, len);
                line = grown;
                capacity *= 2;
            }
            line[len++] = c;
        }
        if ((!eof && c == delim) || (eof && len)) {
            if (lines++ >= skip) {
                size_t n = strip && !eof && line[len - 1] == delim ? len - 1 : len;
                if (strip && eof && len && line[len - 1] == delim) {
                    --n;
                }
                line[n] = 0;
                Str value = {.value = line, .length = n + 1};
                int64_t index = origin + stored++;
                if (callback && stored % quantum == 0) { // before the element is set, like bash
                    Arena memory = *scratch; // for each call
                    Str quoted = shell_quote(value, &memory);
                    size_t size = strlen(callback) + quoted.length + 32;
                    char* text = arena_malloc(&memory, size, char);
                    int text_len = snprintf(text, size, "%s %lld %s", callback, (long long)index, quoted.value);
                    (void)exec_source_text(ex, (Str){.value = text, .length = (size_t)text_len + 1}, ex->sh->lineno,
                                           memory);
                    arr = vars_array(ex->sh, name, false); // it can have unset or changed it
                    if (!arr || exec_stopping(ex)) {
                        return EXIT_FAILURE;
                    }
                }
                array_set(arr, index, value);
            }
            len = 0;
        }
    }
    return EXIT_SUCCESS;
}

/* Read_Options
 * What read was asked to do.
 */
typedef struct {
    bool raw;        // -r: a backslash is a character like any other
    bool silent;     // -s: what's typed isn't shown
    bool exact;      // -N: the delimiter doesn't end the input, it isn't split
    char delim;      // -d
    long long max;   // -n and -N: characters to read at most, -1 for a line
    long long timeout_ms; // -t, -1 for none
    int fd;          // -u
    Str array;       // -a
    const char* prompt; // -p
} Read_Options;

/* read_options_parse
 * Options can be combined, and have their argument right after them: -rp PROMPT, -n1. i is where the names start.
 * Returns: 0, or the exit status for an error (printed).
 */
[[nodiscard]]
static int read_options_parse(Str* restrict argv, size_t argc, Read_Options* restrict o, size_t* restrict names)
{
    *o = (Read_Options){.delim = '\n', .max = -1, .timeout_ms = -1, .fd = STDIN_FILENO};
    size_t i = 1;
    for (; i < argc && argv[i].value[0] == '-' && argv[i].value[1]; ++i) {
        if (estrcmp(argv[i], Str_Lit("--"))) {
            ++i;
            break;
        }
        for (const char* c = argv[i].value + 1; *c; ++c) {
            if (*c == 'r') {
                o->raw = true;
                continue;
            }
            if (*c == 's') {
                o->silent = true;
                continue;
            }
            if (*c == 'e') {
                continue; // bash: read the line with its line editor
            }
            if (!strchr("adnNptu", *c)) {
                tty_fprintln(stderr, "ncsh: read: -%c: invalid option", *c);
                return 2;
            }
            char option = *c;
            if (!c[1] && i + 1 >= argc) {
                tty_fprintln(stderr, "ncsh: read: -%c: option requires an argument", option);
                return 2;
            }
            Str arg = c[1] ? Str_Get((char*)c + 1) : argv[++i];
            char* end = arg.value;
            switch (option) {
            case 'a': o->array = arg; break;
            case 'd': o->delim = arg.value[0]; break; // -d '': NUL
            case 'p': o->prompt = arg.value; break;
            case 'n':
            case 'N':
                o->exact = option == 'N';
                o->max = strtoll(arg.value, &end, 10);
                if (*end || end == arg.value || o->max < 0) {
                    tty_fprintln(stderr, "ncsh: read: %s: invalid number", arg.value);
                    return EXIT_FAILURE;
                }
                break;
            case 't': {
                double seconds = strtod(arg.value, &end);
                if (*end || end == arg.value || !(seconds >= 0 && seconds < 1e9)) {
                    tty_fprintln(stderr, "ncsh: read: %s: invalid timeout specification", arg.value);
                    return EXIT_FAILURE;
                }
                o->timeout_ms = (long long)(seconds * 1000);
                if (seconds > 0 && !o->timeout_ms) {
                    o->timeout_ms = 1; // 0 only looks whether there's input
                }
                break;
            }
            default: // u
                o->fd = (int)strtol(arg.value, &end, 10);
                if (*end || end == arg.value || fcntl(o->fd, F_GETFD) < 0) {
                    tty_fprintln(stderr, "ncsh: read: %s: invalid file descriptor", arg.value);
                    return EXIT_FAILURE;
                }
                break;
            }
            break; // the argument was the rest of this word, or the next one
        }
    }
    *names = i;
    return 0;
}

/* Read_Terminal
 * The terminal while read uses it without echo, or a character at a time. Static for the signal handler: when a signal
 * ends a script in the middle of read -s, the terminal has to show what's typed again.
 */
static struct {
    bool changed;
    int fd;
    struct termios modes; // from before
    struct sigaction actions[3];
} read_terminal;
static const int read_terminal_signals[] = {SIGINT, SIGTERM, SIGHUP};

static void read_terminal_signal(int sig)
{
    tcsetattr(read_terminal.fd, TCSANOW, &read_terminal.modes);
    signal(sig, SIG_DFL);
    raise(sig);
}

static void read_terminal_begin(const Read_Options* restrict o)
{
    bool by_character = o->max >= 0 || o->delim != '\n';
    if ((!o->silent && !by_character) || !isatty(o->fd) || tcgetattr(o->fd, &read_terminal.modes)) {
        return;
    }
    read_terminal.changed = true;
    read_terminal.fd = o->fd;
    struct sigaction sa = {.sa_handler = read_terminal_signal};
    sigemptyset(&sa.sa_mask);
    for (size_t i = 0; i < 3; ++i) {
        sigaction(read_terminal_signals[i], NULL, &read_terminal.actions[i]);
        if (read_terminal.actions[i].sa_handler == SIG_DFL) { // the signal ends the shell
            sigaction(read_terminal_signals[i], &sa, NULL);
        }
    }
    struct termios modes = read_terminal.modes;
    if (o->silent) {
        modes.c_lflag &= ~(tcflag_t)ECHO;
    }
    if (by_character) {
        modes.c_lflag &= ~(tcflag_t)ICANON;
        modes.c_cc[VMIN] = 1;
        modes.c_cc[VTIME] = 0;
    }
    tcsetattr(o->fd, TCSADRAIN, &modes);
}

static void read_terminal_end()
{
    if (!read_terminal.changed) {
        return;
    }
    read_terminal.changed = false;
    tcsetattr(read_terminal.fd, TCSADRAIN, &read_terminal.modes);
    for (size_t i = 0; i < 3; ++i) {
        sigaction(read_terminal_signals[i], &read_terminal.actions[i], NULL);
    }
}

[[nodiscard]]
static long long read_clock_ms()
{
    struct timespec now;
    clock_gettime(CLOCK_MONOTONIC, &now);
    return (long long)now.tv_sec * 1000 + now.tv_nsec / 1000000;
}

/* read_character
 * The next byte of the input. deadline_ms: when to stop waiting for it, -1 for never.
 * Returns: READ_BYTE, or why there is none.
 */
enum Read_Result { READ_BYTE, READ_EOF, READ_TIMEOUT, READ_INTERRUPTED };

[[nodiscard]]
static enum Read_Result read_character(const Read_Options* restrict o, long long deadline_ms, char* restrict c)
{
    while (true) {
        if (shell_interrupted) {
            return READ_INTERRUPTED;
        }
        if (deadline_ms >= 0) {
            long long left = deadline_ms - read_clock_ms();
            struct pollfd fd = {.fd = o->fd, .events = POLLIN};
            int ready = poll(&fd, 1, left < 0 ? 0 : left > INT_MAX ? INT_MAX : (int)left);
            if (ready < 0 && errno == EINTR) {
                continue;
            }
            if (!ready && left <= INT_MAX) {
                return READ_TIMEOUT;
            }
        }
        ssize_t r = read(o->fd, c, 1);
        if (r < 0 && errno == EINTR) {
            continue;
        }
        if (r <= 0) {
            return READ_EOF;
        }
        if (read_terminal.changed && !o->exact && *c == (char)read_terminal.modes.c_cc[VEOF] &&
            (o->max >= 0 || o->delim != '\n')) { // Ctrl-D, the terminal doesn't handle it a character at a time
            return READ_EOF;
        }
        return READ_BYTE;
    }
}

/* read_set
 * Assign one of read's values. Returns: false when the variable can't have it (printed).
 */
[[nodiscard]]
static bool read_set(Shell* restrict sh, Str name, Str value, Arena* restrict scratch)
{
    return word_attributes(name, &value, sh, scratch) && vars_set_str(sh, name, value);
}

/* exec_builtin_read
 * read [-ers] [-a ARRAY] [-d DELIM] [-n COUNT] [-N COUNT] [-p PROMPT] [-t SECONDS] [-u FD] [NAME...]: read a line, or
 * up to DELIM or COUNT characters, and split it on IFS into the names (the last one gets the rest), REPLY without
 * names. A backslash escapes the next character unless -r. 1 when the input ends first, more than 128 after SECONDS
 * (the names are still set), like bash. Reads a byte at a time, so the rest of the input is left for the commands after
 * it.
 */
[[nodiscard]]
static int exec_builtin_read(Exec* restrict ex, Str* restrict argv, size_t argc, Arena* restrict scratch)
{
    Read_Options o;
    size_t i;
    int error = read_options_parse(argv, argc, &o, &i);
    if (error) {
        return error;
    }
    if (!o.timeout_ms) { // -t 0: only whether there's something to read
        struct pollfd fd = {.fd = o.fd, .events = POLLIN};
        return poll(&fd, 1, 0) > 0 ? EXIT_SUCCESS : EXIT_FAILURE;
    }
    if (o.prompt && isatty(o.fd)) {
        tty_fprint(stderr, "%s", o.prompt);
        fflush(stderr);
    }

    long long deadline_ms = o.timeout_ms > 0 ? read_clock_ms() + o.timeout_ms : -1;
    bool utf8 = o.max > 0 && word_is_utf8(ex->sh);
    size_t capacity = 128, len = 0;
    char* line = arena_malloc(scratch, capacity, char);
    bool* escaped = arena_malloc(scratch, capacity, bool); // escaped characters aren't split on
    int status = o.max ? EXIT_FAILURE : EXIT_SUCCESS;
    long long characters = 0;
    int more_bytes = 0; // of a UTF-8 character
    bool esc = false;
    read_terminal_begin(&o);
    while (o.max) {
        char c;
        enum Read_Result result = read_character(&o, deadline_ms, &c);
        if (result != READ_BYTE) {
            status = result == READ_TIMEOUT ? 128 + SIGALRM : result == READ_INTERRUPTED ? EXIT_INTERRUPTED : status;
            break;
        }
        if (!esc && c == o.delim && !o.exact) {
            status = EXIT_SUCCESS;
            break;
        }
        if (!esc && c == '\\' && !o.raw) {
            esc = true;
            continue;
        }
        if (!c || (esc && c == '\n')) { // a value can't have NULs, and a line continuation
            esc = false;
            continue;
        }
        if (len + 1 >= capacity) {
            char* grown = arena_malloc(scratch, capacity * 2, char);
            bool* grown_esc = arena_malloc(scratch, capacity * 2, bool);
            memcpy(grown, line, len);
            memcpy(grown_esc, escaped, len * sizeof(bool));
            line = grown;
            escaped = grown_esc;
            capacity *= 2;
        }
        escaped[len] = esc;
        line[len++] = c;
        esc = false;
        if (more_bytes) {
            --more_bytes;
        }
        else if (utf8 && (c & 0xC0) == 0xC0) {
            more_bytes = (c & 0xF8) == 0xF0 ? 3 : (c & 0xF0) == 0xE0 ? 2 : 1;
        }
        if (!more_bytes && ++characters == o.max) {
            status = EXIT_SUCCESS;
            break;
        }
    }
    read_terminal_end();
    if (status == EXIT_INTERRUPTED) {
        return status;
    }
    line[len] = 0;

    Str ifs = word_ifs(ex->sh);
    ifs = *estrdup(&ifs, scratch); // IFS can be one of the names
    size_t ifs_len = ifs.length && !o.exact ? ifs.length - 1 : 0; // -N: the first name gets everything
#define READ_IS_IFS(k) (!escaped[k] && ifs_len && memchr(ifs.value, line[k], ifs_len))
#define READ_IS_IFS_WS(k) (READ_IS_IFS(k) && (line[k] == ' ' || line[k] == '\t' || line[k] == '\n'))

    if (o.array.value) {
        if (!scan_is_name(o.array)) {
            tty_fprintln(stderr, "ncsh: read: `%s': not a valid identifier", o.array.value);
            return EXIT_FAILURE;
        }
        Array* arr = vars_array(ex->sh, o.array, true);
        if (!arr) {
            return EXIT_FAILURE;
        }
        size_t pos = 0;
        int64_t idx = 0;
        while (pos < len) {
            while (pos < len && READ_IS_IFS_WS(pos)) {
                ++pos;
            }
            if (pos >= len) {
                break;
            }
            size_t start = pos;
            while (pos < len && !READ_IS_IFS(pos)) {
                ++pos;
            }
            size_t end = pos;
            while (pos < len && READ_IS_IFS_WS(pos)) {
                ++pos;
            }
            if (pos < len && READ_IS_IFS(pos)) { // one non-whitespace separator
                ++pos;
            }
            Str value = {.value = arena_malloc(scratch, end - start + 1, char), .length = end - start + 1};
            memcpy(value.value, line + start, end - start);
            if (!word_attributes(o.array, &value, ex->sh, scratch)) {
                return EXIT_FAILURE;
            }
            array_set(arr, idx++, value);
        }
        return status;
    }

    size_t names = argc > i ? argc - i : 0;
    if (!names) { // REPLY gets the line as it is
        return read_set(ex->sh, Str_Lit("REPLY"), (Str){.value = line, .length = len + 1}, scratch) ? status
                                                                                                    : EXIT_FAILURE;
    }

    size_t pos = 0;
    while (pos < len && READ_IS_IFS_WS(pos)) {
        ++pos;
    }
    for (size_t n = 0; n < names; ++n) {
        Str name = argv[i + n];
        size_t start = pos;
        size_t end = pos;
        while (end < len && !READ_IS_IFS(end)) {
            ++end;
        }
        pos = end;
        while (pos < len && READ_IS_IFS_WS(pos)) {
            ++pos;
        }
        if (pos < len && READ_IS_IFS(pos)) { // one non-whitespace separator
            ++pos;
            while (pos < len && READ_IS_IFS_WS(pos)) {
                ++pos;
            }
        }
        if (n + 1 == names && pos < len) { // more words than names: the last one gets the rest, separators too
            end = len;
            while (end > start && READ_IS_IFS_WS(end - 1)) {
                --end;
            }
        }
        char* v = arena_malloc(scratch, end - start + 1, char);
        memcpy(v, line + start, end - start);
        v[end - start] = 0;
        int set = exec_assign_to(ex->sh, name, (Str){.value = v, .length = end - start + 1}, scratch);
        if (set) {
            if (set == 2) {
                tty_fprintln(stderr, "ncsh: read: `%s': not a valid identifier", name.value);
            }
            return EXIT_FAILURE;
        }
    }
#undef READ_IS_IFS
#undef READ_IS_IFS_WS
    return status;
}

/* exec_fc_run
 * For fc: run commands from the history.
 */
static int exec_fc_run(void* ex, Str text, Arena scratch)
{
    return exec_source_text(ex, text, ((Exec*)ex)->sh->lineno, scratch);
}

/* exec_own_builtin
 * The builtins that need the executor. Returns false when argv[0] isn't one of them.
 */
[[nodiscard]]
static bool exec_own_builtin(Exec* restrict ex, Str* restrict argv, size_t argc, Arena* restrict scratch,
                             int* restrict status)
{
    Str name = argv[0];
    if (estrcmp(name, Str_Lit(":"))) {
        *status = EXIT_SUCCESS;
    }
    else if (estrcmp(name, Str_Lit("test")) || estrcmp(name, Str_Lit("["))) {
        *status = test_builtin(argv, argc);
    }
    else if (estrcmp(name, Str_Lit("break")) || estrcmp(name, Str_Lit("continue"))) {
        *status = exec_builtin_loop_control(ex, argv, argc, name.value[0] == 'b');
    }
    else if (estrcmp(name, Str_Lit("return"))) {
        *status = exec_builtin_return(ex, argv, argc);
    }
    else if (estrcmp(name, Str_Lit("local"))) {
        *status = exec_builtin_declare(ex, argv, argc, scratch, DECL_LOCAL);
    }
    else if (estrcmp(name, Str_Lit("declare")) || estrcmp(name, Str_Lit("typeset"))) {
        *status = exec_builtin_declare(ex, argv, argc, scratch, DECL_DECLARE);
    }
    else if (estrcmp(name, Str_Lit("eval"))) {
        *status = exec_builtin_eval(ex, argv, argc, scratch);
    }
    else if (estrcmp(name, Str_Lit(".")) || estrcmp(name, Str_Lit("source"))) {
        *status = exec_builtin_source(ex, argv, argc, scratch);
    }
    else if (estrcmp(name, Str_Lit("type"))) {
        *status = exec_builtin_type(ex, argv, argc, scratch);
    }
    else if (estrcmp(name, Str_Lit("command"))) { // command NAME ARGS: skip functions (and aliases, already expanded)
        size_t skip = 1;
        bool describe = false;
        while (skip < argc && argv[skip].value[0] == '-' && argv[skip].value[1]) {
            if (estrcmp(argv[skip], Str_Lit("--"))) {
                ++skip;
                break;
            }
            describe |= strchr(argv[skip].value, 'v') || strchr(argv[skip].value, 'V');
            ++skip;
        }
        if (skip >= argc) {
            *status = EXIT_SUCCESS;
        }
        else if (describe) {
            Str name_str = argv[skip];
            if (exec_is_own_builtin(name_str) || builtins_is(name_str) || func_find(ex->sh, name_str)) {
                tty_println("%s", name_str.value);
                *status = EXIT_SUCCESS;
            }
            else {
                char* path = find_in_path(name_str.value, scratch);
                if (path) {
                    tty_println("%s", path);
                }
                *status = path ? EXIT_SUCCESS : EXIT_FAILURE;
            }
            fflush(stdout);
        }
        else {
            *status = exec_command(ex, argv + skip, argc - skip, NULL, NULL, 0, NULL, *scratch, false, true);
        }
    }
    else if (estrcmp(name, Str_Lit("mapfile")) || estrcmp(name, Str_Lit("readarray"))) {
        *status = exec_builtin_mapfile(ex, argv, argc, scratch);
    }
    else if (estrcmp(name, Str_Lit("trap"))) {
        *status = exec_builtin_trap(ex, argv, argc, scratch);
    }
    else if (estrcmp(name, Str_Lit("jobs"))) {
        *status = exec_builtin_jobs(ex, argv, argc);
    }
    else if (estrcmp(name, Str_Lit("fg"))) {
        *status = exec_builtin_fg(ex, argv, argc, *scratch);
    }
    else if (estrcmp(name, Str_Lit("bg"))) {
        *status = exec_builtin_bg(ex, argv, argc);
    }
    else if (estrcmp(name, Str_Lit("disown"))) {
        *status = exec_builtin_disown(ex, argv, argc);
    }
    else if (estrcmp(name, Str_Lit("kill"))) {
        *status = exec_builtin_kill(ex, argv, argc);
    }
    else if (estrcmp(name, Str_Lit("wait"))) {
        *status = exec_builtin_wait(ex, argv, argc);
    }
    else if (estrcmp(name, Str_Lit("export"))) {
        *status = exec_builtin_declare(ex, argv, argc, scratch, DECL_EXPORT);
    }
    else if (estrcmp(name, Str_Lit("printf"))) {
        fflush(stdout);
        *status = printf_builtin(argv, argc, ex->sh, scratch);
    }
    else if (estrcmp(name, Str_Lit("readonly"))) {
        *status = exec_builtin_declare(ex, argv, argc, scratch, DECL_READONLY);
    }
    else if (estrcmp(name, Str_Lit("read"))) {
        *status = exec_builtin_read(ex, argv, argc, scratch);
    }
    else if (estrcmp(name, Str_Lit("exec"))) {
        *status = exec_builtin_exec(ex, argv, argc, scratch);
    }
    else if (estrcmp(name, Str_Lit("builtin"))) { // builtin NAME ARGS: also when there's a function with that name
        size_t skip = argc > 1 && estrcmp(argv[1], Str_Lit("--")) ? 2 : 1;
        if (skip >= argc) {
            *status = EXIT_SUCCESS;
        }
        else if (!exec_is_own_builtin(argv[skip]) && !builtins_is(argv[skip])) {
            tty_fprintln(stderr, "ncsh: builtin: %s: not a shell builtin", argv[skip].value);
            *status = EXIT_FAILURE;
        }
        else {
            *status = exec_command(ex, argv + skip, argc - skip, NULL, NULL, 0, NULL, *scratch, false, true);
        }
    }
    else if (estrcmp(name, Str_Lit("shopt"))) {
        *status = shopt_builtin(argv, argc, ex->sh);
    }
    else if (estrcmp(name, Str_Lit("fc"))) {
        *status = fc_builtin(argv, argc, ex->sh, exec_fc_run, ex, scratch);
    }
    else if (estrcmp(name, Str_Lit("logout"))) {
        if (!ex->sh->shopt[SHOPT_LOGIN_SHELL]) {
            tty_fprintln(stderr, "ncsh: logout: not login shell: use `exit'");
            *status = EXIT_FAILURE;
        }
        else {
            argv[0] = Str_Lit("exit");
            (void)builtins_run(argv, argc, ex->sh, scratch, status);
        }
    }
    else if (estrcmp(name, Str_Lit("suspend"))) {
        *status = exec_builtin_suspend(ex, argv, argc);
    }
    else {
        return more_run(argv, argc, ex->sh, scratch, status);
    }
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
    sh->traps[TRAP_ERR] = (Str){0};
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
            names[i] = (Str){0};
            continue;
        }
        own_path |= estrcmp(names[i], Str_Lit("PATH"));
    }
    const char* path = own_path ? NULL : hash_lookup(ex->sh, argv[0], &scratch);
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
    return plain ? word : shell_quote(word, scratch);
}

/* xtrace
 * set -x: print what's about to run to stderr, after PS4 (+ by default).
 */
static void xtrace(Exec* restrict ex, const char* restrict prefix, Str* restrict names, Str* restrict values,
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
            if (i && exec_is_assignment_word(n->cmd.words[i])) {
                exec_fields_push(&f, n->cmd.words[i], &scratch);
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
            exec_fields_push(&words, *estrdup(&sh->params[i], &scratch), &scratch);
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
            exec_fields_push(&words, *estrdup(&sh->params[i], &scratch), &scratch);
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

/* [[ ]] */

typedef struct {
    Exec* ex;
    Str* words;
    size_t count;
    size_t pos;
    Arena* scratch;
    bool error;
} Cond;

[[nodiscard]]
static bool cond_at(Cond* restrict c, Str op)
{
    return c->pos < c->count && estrcmp(c->words[c->pos], op);
}

[[nodiscard]]
static Str cond_expand(Cond* restrict c, Str word)
{
    Str* s = word_expand_str(word, WF_NONE, c->ex->sh, c->scratch);
    if (!s) {
        c->error = true;
        return Str_Lit("");
    }
    return *s;
}

/* cond_trace
 * set -x: a test with its operands expanded, as it's evaluated. quote: show the right side as a string, not a pattern.
 */
static void cond_trace(Cond* restrict c, const char* restrict left, const char* restrict op, Str right, bool quote)
{
    if (!c->ex->sh->opt.xtrace) {
        return;
    }
    Arena scratch = *c->scratch;
    Str shown[3];
    size_t n = 0;
    if (left) {
        shown[n++] = Str_Get((char*)left);
    }
    if (quote) {
        shown[n++] = Str_Get((char*)op);
        shown[n++] = right;
        xtrace(c->ex, "[[", NULL, NULL, 0, shown, n, " ]]", scratch);
        return;
    }
    size_t size = strlen(op) + right.length + 8;
    char* suffix = arena_malloc(&scratch, size, char);
    snprintf(suffix, size, " %s %s ]]", op, right.value);
    xtrace(c->ex, "[[", NULL, NULL, 0, shown, n, suffix, scratch);
}

static int cond_or(Cond* restrict c, bool eval);

/* cond_primary
 * eval is false in a branch that isn't evaluated (false && ...): words aren't expanded, nothing runs.
 */
[[nodiscard]]
static int cond_primary(Cond* restrict c, bool eval)
{
    if (c->pos >= c->count) {
        tty_fprintln(stderr, "ncsh: [[: unexpected end of the expression");
        c->error = true;
        return 2;
    }
    if (cond_at(c, Str_Lit("("))) {
        ++c->pos;
        int r = cond_or(c, eval);
        if (!cond_at(c, Str_Lit(")"))) {
            tty_fprintln(stderr, "ncsh: [[: expected `)'");
            c->error = true;
            return 2;
        }
        ++c->pos;
        return r;
    }

    Str first = c->words[c->pos];
    if (c->pos + 1 < c->count && test_is_unary(first.value) && !(c->pos + 2 < c->count &&
                                                                 test_is_binary(c->words[c->pos + 1].value))) {
        Str arg = c->words[c->pos + 1];
        c->pos += 2;
        if (!eval) {
            return 1;
        }
        Str value = cond_expand(c, arg);
        cond_trace(c, NULL, first.value, value, true);
        return test_unary(first.value, value.value);
    }

    if (c->pos + 2 < c->count + 0 && (test_is_binary(c->words[c->pos + 1].value) ||
                                      estrcmp(c->words[c->pos + 1], Str_Lit("=~")))) {
        Str op = c->words[c->pos + 1];
        Str rhs = c->words[c->pos + 2];
        c->pos += 3;
        if (!eval) {
            return 1;
        }
        Str left = cond_expand(c, first);
        if (estrcmp(op, Str_Lit("==")) || estrcmp(op, Str_Lit("=")) || estrcmp(op, Str_Lit("!="))) {
            Str* pattern = word_expand_pattern(rhs, c->ex->sh, c->scratch);
            if (!pattern) {
                c->error = true;
                return 2;
            }
            cond_trace(c, left.value, op.value, *pattern, false);
            bool match = !fnmatch(pattern->value, left.value, glob_flags(c->ex->sh, true, true));
            return (op.value[0] == '!') == match ? 1 : 0;
        }
        if (estrcmp(op, Str_Lit("=~"))) {
            Str* regex = word_expand_regex(rhs, c->ex->sh, c->scratch);
            if (!regex) {
                c->error = true;
                return 2;
            }
            Str re_text = *regex;
            cond_trace(c, left.value, op.value, re_text, false);
            regex_t re;
            if (regcomp(&re, re_text.value, REG_EXTENDED | (c->ex->sh->shopt[SHOPT_NOCASEMATCH] ? REG_ICASE : 0))) {
                tty_fprintln(stderr, "ncsh: [[: %s: invalid regular expression", re_text.value);
                return 2;
            }
            // BASH_REMATCH: the match, then each group's match (empty when it didn't match)
            regmatch_t groups[32];
            size_t ngroups = re.re_nsub + 1 < 32 ? re.re_nsub + 1 : 32;
            int r = regexec(&re, left.value, ngroups, groups, 0) ? 1 : 0;
            regfree(&re);
            Array* rematch = vars_array(c->ex->sh, Str_Lit("BASH_REMATCH"), true);
            if (rematch && !r) {
                for (size_t g = 0; g < ngroups; ++g) {
                    Str m = Str_Lit("");
                    if (groups[g].rm_so >= 0) {
                        size_t mlen = (size_t)(groups[g].rm_eo - groups[g].rm_so);
                        char* mv = arena_malloc(c->scratch, mlen + 1, char);
                        memcpy(mv, left.value + groups[g].rm_so, mlen);
                        mv[mlen] = 0;
                        m = (Str){.value = mv, .length = mlen + 1};
                    }
                    array_set(rematch, (int64_t)g, m);
                }
            }
            return r;
        }
        if (op.value[0] == '-' && !estrcmp(op, Str_Lit("-nt")) && !estrcmp(op, Str_Lit("-ot")) &&
            !estrcmp(op, Str_Lit("-ef"))) {
            // -eq and the others: the operands are arithmetic expressions in [[ ]]
            Str right = cond_expand(c, rhs);
            if (c->error) {
                return 2;
            }
            cond_trace(c, left.value, op.value, right, true);
            int64_t a, b;
            if (!arith_eval(left.value, left.length - 1, c->ex->sh, c->scratch, &a) ||
                !arith_eval(right.value, right.length - 1, c->ex->sh, c->scratch, &b)) {
                c->error = true;
                return 2;
            }
            char sa[32], sb[32];
            snprintf(sa, sizeof(sa), "%lld", (long long)a);
            snprintf(sb, sizeof(sb), "%lld", (long long)b);
            return test_binary(op.value, sa, sb);
        }
        Str right = cond_expand(c, rhs);
        cond_trace(c, left.value, op.value, right, true);
        return test_binary(op.value, left.value, right.value);
    }

    ++c->pos;
    if (!eval) {
        return 1;
    }
    Str value = cond_expand(c, first);
    cond_trace(c, NULL, "-n", value, true); // a word on its own, shown like bash does
    return *value.value ? 0 : 1;
}

[[nodiscard]]
static int cond_not(Cond* restrict c, bool eval)
{
    if (stack_is_low()) {
        tty_fprintln(stderr, "ncsh: [[: nested too deeply");
        c->error = true;
        return 2;
    }
    if (cond_at(c, Str_Lit("!"))) {
        ++c->pos;
        int r = cond_not(c, eval);
        return r == 2 ? 2 : !r;
    }
    return cond_primary(c, eval);
}

[[nodiscard]]
static int cond_and(Cond* restrict c, bool eval)
{
    int r = cond_not(c, eval);
    while (!c->error && cond_at(c, Str_Lit("&&"))) {
        ++c->pos;
        int r2 = cond_not(c, eval && r == 0);
        if (eval && r == 0) {
            r = r2;
        }
    }
    return r;
}

static int cond_or(Cond* restrict c, bool eval)
{
    int r = cond_and(c, eval);
    while (!c->error && cond_at(c, Str_Lit("||"))) {
        ++c->pos;
        int r2 = cond_and(c, eval && r != 0);
        if (eval && r != 0) {
            r = r2;
        }
    }
    return r;
}

[[nodiscard]]
static int exec_cond(Exec* restrict ex, Node* restrict n, Arena scratch)
{
    Cond c = {.ex = ex, .words = n->cond.words, .count = n->cond.count, .scratch = &scratch};
    int r = cond_or(&c, true);
    if (!c.error && c.pos < c.count) {
        tty_fprintln(stderr, "ncsh: [[: syntax error near `%s'", c.words[c.pos].value);
        return 2;
    }
    return c.error ? 2 : r;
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

/* exec_source_text
 * eval and .: parse and run text in this shell.
 */
static int exec_source_text(Exec* restrict ex, Str source, size_t line_base, Arena scratch)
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

void exec_end_by_signal()
{
    int sig = shell_terminating;
    if (sig) {
        fflush(stdout);
        fflush(stderr);
        signal(sig, SIG_DFL);
        raise(sig);
    }
}

void exec_exit_trap(Shell* restrict shell, Arena scratch)
{
    if (!shell->traps[TRAP_EXIT].value) {
        return;
    }
    shell_interrupted = 0; // a signal that ends the shell set it
    // the shell's status stays, unless the trap runs exit N
    Exec ex = {.sh = shell};
    bool exiting = shell->exit_requested;
    shell->exit_requested = false;
    exec_trap_run(&ex, TRAP_EXIT, scratch);
    trap_forget(shell, TRAP_EXIT); // once
    shell->exit_requested = exiting || shell->exit_requested;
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
