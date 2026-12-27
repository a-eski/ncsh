/* Copyright ncsh (C) by Alex Eski 2025 */
/* word.c: word expansion. See word.h for the steps.
 *
 * A word is expanded in two passes. The first reads the word, does tilde, parameter, command and arithmetic
 * expansion and quote removal, and builds a buffer where every character is marked with where it came from:
 * quoted (never split or matched), the word's own unquoted text (matched as a pattern), or the result of an unquoted
 * expansion (split on IFS and matched). The second pass splits the buffer into fields and globs them.
 */

#define _POSIX_C_SOURCE 200809L

#include <assert.h>
#include <fnmatch.h>
#include <glob.h>
#include <pwd.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "../ttyio/ttyio.h"
#include "../vars.h"
#include "arith.h"
#include "interpreter.h"
#include "word.h"

/* Mark
 * Where a character in the expansion buffer came from.
 */
enum Mark : uint8_t {
    M_LIT,        // the word's own unquoted text: a pattern character in it is matched, it's never split
    M_QUOTED,     // quoted text or the result of a quoted expansion: never split or matched
    M_EXP,        // the result of an unquoted expansion: split on IFS, and matched
    M_BREAK,      // no character: end the field here, even when it's empty ("$@")
    M_SOFT_BREAK, // no character: end the field here when it isn't empty (unquoted $@)
    M_EMPTY,      // no character: the field exists even if it stays empty ("" and '')
    M_NOP,        // no character, ignored
};

typedef struct {
    char* c;
    uint8_t* m;
    size_t len;
    size_t cap;
    Arena* scratch;
} Wbuf;

typedef struct {
    Shell* sh;
    Arena* scratch;
    bool failed;
    int status; // exit status when failed, 1 unless set
} Wctx;

static void wb_init(Wbuf* restrict b, Arena* restrict scratch, size_t capacity)
{
    b->cap = capacity < 16 ? 16 : capacity;
    b->len = 0;
    b->scratch = scratch;
    b->c = arena_malloc(scratch, b->cap, char);
    b->m = arena_malloc(scratch, b->cap, uint8_t);
}

static void wb_push(Wbuf* restrict b, char c, uint8_t m)
{
    if (b->len + 1 >= b->cap) {
        size_t new_cap = b->cap * 2;
        b->c = arena_realloc(b->scratch, new_cap, char, b->c, b->cap);
        b->m = arena_realloc(b->scratch, new_cap, uint8_t, b->m, b->cap);
        b->cap = new_cap;
    }
    b->c[b->len] = c;
    b->m[b->len] = m;
    ++b->len;
}

static void wb_push_n(Wbuf* restrict b, const char* restrict s, size_t n, uint8_t m)
{
    for (size_t i = 0; i < n; ++i) {
        wb_push(b, s[i], m);
    }
}

[[nodiscard]]
static inline bool word_is_name_start(char c)
{
    return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || c == '_';
}

[[nodiscard]]
static inline bool word_is_name_char(char c)
{
    return word_is_name_start(c) || (c >= '0' && c <= '9');
}

[[nodiscard]]
static inline bool word_is_digit(char c)
{
    return c >= '0' && c <= '9';
}

[[nodiscard]]
static inline bool word_is_special_param(char c)
{
    return c == '@' || c == '*' || c == '#' || c == '?' || c == '$' || c == '!' || c == '-' || c == '0';
}

[[nodiscard]]
static Str word_str_dup_n(const char* restrict s, size_t n, Arena* restrict scratch)
{
    char* v = arena_malloc(scratch, n + 1, char);
    if (n) {
        memcpy(v, s, n);
    }
    return (Str){.value = v, .length = n + 1};
}

[[nodiscard]]
static Str word_str_num(long long n, Arena* restrict scratch)
{
    char buf[32];
    int len = snprintf(buf, sizeof(buf), "%lld", n);
    return word_str_dup_n(buf, (size_t)len, scratch);
}

/* skip_single_quote, skip_double_quote, match_close
 * Find the end of a quote or of a $( ) / ${ } in the raw word, skipping over quotes inside.
 * Return the index of the closing character, or len when it's missing.
 */
[[nodiscard]]
static size_t skip_single_quote(const char* restrict w, size_t len, size_t i)
{
    for (++i; i < len && w[i] != '\''; ++i)
        ;
    return i;
}

[[nodiscard]]
static size_t match_close(const char* restrict w, size_t len, size_t i, char open, char close);

[[nodiscard]]
static size_t skip_double_quote(const char* restrict w, size_t len, size_t i)
{
    for (++i; i < len && w[i] != '"'; ++i) {
        if (w[i] == '\\') {
            ++i;
        }
        else if (w[i] == '$' && i + 1 < len && (w[i + 1] == '(' || w[i + 1] == '{')) {
            i = match_close(w, len, i + 1, w[i + 1], w[i + 1] == '(' ? ')' : '}');
        }
        else if (w[i] == '`') {
            for (++i; i < len && w[i] != '`'; ++i) {
                if (w[i] == '\\') {
                    ++i;
                }
            }
        }
    }
    return i;
}

static size_t match_close(const char* restrict w, size_t len, size_t i, char open, char close)
{
    int depth = 0;
    for (; i < len; ++i) {
        char c = w[i];
        if (c == '\\') {
            ++i;
        }
        else if (c == '\'') {
            i = skip_single_quote(w, len, i);
        }
        else if (c == '"') {
            i = skip_double_quote(w, len, i);
        }
        else if (c == open) {
            ++depth;
        }
        else if (c == close && !--depth) {
            return i;
        }
    }
    return len;
}

static void expand_text(Wctx* restrict ctx, Wbuf* restrict out, const char* restrict w, size_t len, bool in_dq,
                        bool tilde);

/* ifs_get
 * IFS, " \t\n" when it isn't set.
 */
[[nodiscard]]
static Str ifs_get(Shell* restrict sh)
{
    Var* var = vars_get(sh->vars, Str_Lit("IFS"));
    if (var && var->type == V_STR) {
        return var->val.s;
    }
    const char* env = getenv("IFS");
    if (env) {
        return (Str){.value = (char*)env, .length = strlen(env) + 1};
    }
    return Str_Lit(" \t\n");
}

/* param_get
 * Value of the parameter name (a variable, a positional parameter, or a special parameter other than @ and *).
 * Returns: whether it's set. value is empty when it isn't.
 */
[[nodiscard]]
static bool param_get(Wctx* restrict ctx, const char* restrict name, size_t n, Str* restrict value)
{
    Shell* sh = ctx->sh;
    *value = Str_Lit("");
    if (!n) {
        return false;
    }

    if (word_is_digit(name[0])) {
        size_t index = 0;
        for (size_t i = 0; i < n && index < 1000000; ++i) {
            index = index * 10 + (size_t)(name[i] - '0');
        }
        if (index == 0) {
            *value = sh->name.value ? sh->name : Str_Lit("ncsh");
            return true;
        }
        if (index > sh->params_count) {
            return false;
        }
        *value = sh->params[index - 1];
        return true;
    }

    if (n == 1) {
        switch (name[0]) {
        case '#':
            *value = word_str_num((long long)sh->params_count, ctx->scratch);
            return true;
        case '?':
            *value = word_str_num(sh->status, ctx->scratch);
            return true;
        case '$':
            *value = word_str_num(sh->pid ? sh->pid : getpid(), ctx->scratch);
            return true;
        case '!':
            if (!sh->last_bg_pid) {
                return false;
            }
            *value = word_str_num(sh->last_bg_pid, ctx->scratch);
            return true;
        case '-':
            *value = sh->interactive ? Str_Lit("i") : Str_Lit("");
            return true;
        default:
            break;
        }
    }

    Var* var = vars_get(sh->vars, (Str){.value = (char*)name, .length = n + 1});
    if (var) {
        if (var->type == V_NUM) {
            *value = *numtostr(var->val.n, ctx->scratch);
        }
        else {
            *value = var->val.s;
        }
        return true;
    }

    Str key = word_str_dup_n(name, n, ctx->scratch);
    const char* env = getenv(key.value);
    if (env) {
        *value = (Str){.value = (char*)env, .length = strlen(env) + 1};
        return true;
    }
    return false;
}

[[nodiscard]]
static inline size_t word_str_len(Str s)
{
    return s.length ? s.length - 1 : 0;
}

/* push_value
 * Add the result of an expansion: split later when it isn't quoted.
 */
static void push_value(Wbuf* restrict out, Str value, bool in_dq)
{
    wb_push_n(out, value.value, word_str_len(value), in_dq ? M_QUOTED : M_EXP);
}

/* push_params
 * $@ and $*: "$@" is one field per parameter, "$*" one field joined with the first character of IFS,
 * unquoted both are every parameter, each split again.
 */
static void push_params(Wctx* restrict ctx, Wbuf* restrict out, char which, bool in_dq, size_t dq_marker)
{
    Shell* sh = ctx->sh;
    if (in_dq && which == '@') {
        if (!sh->params_count && dq_marker < out->len) {
            out->m[dq_marker] = M_NOP; // "$@" without parameters is no field at all, not an empty one
        }
        for (size_t i = 0; i < sh->params_count; ++i) {
            if (i) {
                wb_push(out, 0, M_BREAK);
                wb_push(out, 0, M_EMPTY); // the next field is quoted too: it exists even when it's empty
            }
            push_value(out, sh->params[i], true);
        }
        return;
    }

    if (in_dq) {
        Str ifs = ifs_get(sh);
        for (size_t i = 0; i < sh->params_count; ++i) {
            if (i && word_str_len(ifs)) {
                wb_push(out, ifs.value[0], M_QUOTED);
            }
            push_value(out, sh->params[i], true);
        }
        return;
    }

    for (size_t i = 0; i < sh->params_count; ++i) {
        if (i) {
            wb_push(out, 0, M_SOFT_BREAK);
        }
        push_value(out, sh->params[i], false);
    }
}

/* params_joined
 * $@ and $* as one string, for the ${} forms.
 */
[[nodiscard]]
static Str params_joined(Wctx* restrict ctx)
{
    Wbuf b;
    wb_init(&b, ctx->scratch, 64);
    for (size_t i = 0; i < ctx->sh->params_count; ++i) {
        if (i) {
            wb_push(&b, ' ', M_QUOTED);
        }
        push_value(&b, ctx->sh->params[i], true);
    }
    return word_str_dup_n(b.c, b.len, ctx->scratch);
}

/* wb_to_str
 * The characters of an expansion buffer, without the markers.
 */
[[nodiscard]]
static Str wb_to_str(Wbuf* restrict b, Arena* restrict scratch)
{
    char* v = arena_malloc(scratch, b->len + 1, char);
    size_t n = 0;
    for (size_t i = 0; i < b->len; ++i) {
        if (b->m[i] == M_BREAK) {
            v[n++] = ' ';
        }
        else if (b->m[i] <= M_EXP) {
            v[n++] = b->c[i];
        }
    }
    v[n] = 0;
    return (Str){.value = v, .length = n + 1};
}

/* wb_to_pattern
 * An expansion buffer as an fnmatch/glob pattern: quoted characters are escaped so they match themselves.
 */
[[nodiscard]]
static char* wb_to_pattern(Wbuf* restrict b, size_t start, size_t end, Arena* restrict scratch)
{
    char* p = arena_malloc(scratch, (end - start) * 2 + 1, char);
    size_t n = 0;
    for (size_t i = start; i < end; ++i) {
        if (b->m[i] > M_EXP) {
            continue;
        }
        char c = b->c[i];
        if ((b->m[i] == M_QUOTED && (c == '*' || c == '?' || c == '[' || c == ']')) || c == '\\') {
            p[n++] = '\\';
        }
        p[n++] = c;
    }
    p[n] = 0;
    return p;
}

/* command_substitute
 * $(cmd) and `cmd`: run cmd in a copy of the shell, the result is its output without trailing newlines.
 */
static void command_substitute(Wctx* restrict ctx, Wbuf* restrict out, const char* restrict cmd, size_t n, bool in_dq)
{
#ifdef NCSH_FUZZ_NO_EXEC
    // fuzzers expand words from their input: running it as commands could do anything
    (void)out; (void)cmd; (void)n; (void)in_dq;
    ctx->sh->cmdsub_status = 0;
    ctx->sh->cmdsub_ran = true;
#else
    int status = 0;
    Str result = interpreter_command_substitution(ctx->sh, word_str_dup_n(cmd, n, ctx->scratch), ctx->scratch, &status);
    ctx->sh->cmdsub_status = status;
    ctx->sh->cmdsub_ran = true;
    push_value(out, result, in_dq);
#endif /* NCSH_FUZZ_NO_EXEC */
}

/* arith_substitute
 * $(( expr )): expr is expanded first, like in double quotes.
 */
static void arith_substitute(Wctx* restrict ctx, Wbuf* restrict out, const char* restrict expr, size_t n, bool in_dq)
{
    Wbuf b;
    wb_init(&b, ctx->scratch, n + 1);
    expand_text(ctx, &b, expr, n, false, false);
    if (ctx->failed) {
        return;
    }
    Str s = wb_to_str(&b, ctx->scratch);
    int64_t v;
    if (!arith_eval(s.value, word_str_len(s), ctx->sh, ctx->scratch, &v)) {
        ctx->failed = true;
        return;
    }
    push_value(out, word_str_num((long long)v, ctx->scratch), in_dq);
}

static void bad_substitution(Wctx* restrict ctx, const char* restrict b, size_t n)
{
    tty_fprintln(stderr, "ncsh: ${%.*s}: bad substitution", (int)n, b);
    ctx->failed = true;
}

/* remove_pattern
 * ${X#p} ${X##p} ${X%p} ${X%%p}: remove the shortest/longest prefix/suffix of value that matches pattern.
 */
[[nodiscard]]
static Str remove_pattern(Str value, const char* restrict pattern, bool suffix, bool longest, Arena* restrict scratch)
{
    size_t len = word_str_len(value);
    char* buf = arena_malloc(scratch, len + 1, char);
    for (size_t step = 0; step <= len; ++step) {
        // prefixes: shortest tries lengths 0, 1, ... longest len, len - 1, ...
        // suffixes: the suffix starts at k: shortest tries k = len, len - 1, ... longest 0, 1, ...
        size_t k = suffix ? (longest ? step : len - step) : (longest ? len - step : step);
        const char* part = suffix ? value.value + k : buf;
        if (!suffix) {
            memcpy(buf, value.value, k);
            buf[k] = 0;
        }
        if (!fnmatch(pattern, part, 0)) {
            return suffix ? word_str_dup_n(value.value, k, scratch) : word_str_dup_n(value.value + k, len - k, scratch);
        }
    }
    return value;
}

/* expand_brace
 * ${ ... }: b is what's between the braces.
 */
static void expand_brace(Wctx* restrict ctx, Wbuf* restrict out, const char* restrict b, size_t n, bool in_dq,
                         size_t dq_marker)
{
    if (!n) {
        bad_substitution(ctx, b, n);
        return;
    }

    bool length = false;
    size_t p = 0;
    if (b[0] == '#' && n > 1) { // ${#X}, but ${#} is $#
        length = true;
        p = 1;
    }

    size_t name_start = p;
    if (word_is_name_start(b[p])) {
        while (p < n && word_is_name_char(b[p])) {
            ++p;
        }
    }
    else if (word_is_digit(b[p])) {
        while (p < n && word_is_digit(b[p])) {
            ++p;
        }
    }
    else if (word_is_special_param(b[p])) {
        ++p;
    }
    else {
        bad_substitution(ctx, b, n);
        return;
    }
    const char* name = b + name_start;
    size_t name_len = p - name_start;
    bool all_params = name_len == 1 && (name[0] == '@' || name[0] == '*');

    if (length) {
        if (p != n) {
            bad_substitution(ctx, b, n);
            return;
        }
        if (all_params) {
            push_value(out, word_str_num((long long)ctx->sh->params_count, ctx->scratch), in_dq);
            return;
        }
        Str value;
        (void)param_get(ctx, name, name_len, &value);
        push_value(out, word_str_num((long long)word_str_len(value), ctx->scratch), in_dq);
        return;
    }

    if (p == n) { // ${X}
        if (all_params) {
            push_params(ctx, out, name[0], in_dq, dq_marker);
            return;
        }
        Str value;
        (void)param_get(ctx, name, name_len, &value);
        push_value(out, value, in_dq);
        return;
    }

    bool colon = b[p] == ':';
    if (colon) {
        ++p;
    }
    if (p >= n) {
        bad_substitution(ctx, b, n);
        return;
    }
    char op = b[p++];
    bool doubled = false;
    if (op == '#' || op == '%') {
        if (colon) {
            bad_substitution(ctx, b, n); // ${X:1:2} substrings aren't supported yet
            return;
        }
        if (p < n && b[p] == op) {
            doubled = true;
            ++p;
        }
    }
    else if (op != '-' && op != '=' && op != '?' && op != '+') {
        bad_substitution(ctx, b, n);
        return;
    }

    Str value;
    bool set;
    if (all_params) {
        set = ctx->sh->params_count > 0;
        value = params_joined(ctx);
    }
    else {
        set = param_get(ctx, name, name_len, &value);
    }
    bool use_word = !set || (colon && !word_str_len(value)); // for - = ?, the opposite for +

    const char* word = b + p;
    size_t word_len = n - p;
    Wbuf w;
    wb_init(&w, ctx->scratch, word_len + 1);

    switch (op) {
    case '-':
    case '+': {
        if (op == '+' ? use_word : !use_word) {
            if (op == '-') {
                if (all_params) {
                    push_params(ctx, out, name[0], in_dq, dq_marker);
                }
                else {
                    push_value(out, value, in_dq);
                }
            }
            return;
        }
        expand_text(ctx, &w, word, word_len, in_dq, true);
        for (size_t i = 0; i < w.len; ++i) {
            // the word's own unquoted text is the result of an expansion now: it gets split
            wb_push(out, w.c[i], !in_dq && w.m[i] == M_LIT ? M_EXP : w.m[i]);
        }
        return;
    }
    case '=': {
        if (!use_word) {
            push_value(out, value, in_dq);
            return;
        }
        if (!word_is_name_start(name[0])) {
            tty_fprintln(stderr, "ncsh: $%.*s: cannot assign in this way", (int)name_len, name);
            ctx->failed = true;
            return;
        }
        expand_text(ctx, &w, word, word_len, in_dq, true);
        Str assigned = wb_to_str(&w, ctx->scratch);
        vars_set_str(ctx->sh, (Str){.value = (char*)name, .length = name_len + 1}, assigned);
        push_value(out, assigned, in_dq);
        return;
    }
    case '?': {
        if (!use_word) {
            push_value(out, value, in_dq);
            return;
        }
        expand_text(ctx, &w, word, word_len, in_dq, true);
        Str msg = wb_to_str(&w, ctx->scratch);
        tty_fprintln(stderr, "ncsh: %.*s: %s", (int)name_len, name,
                     word_str_len(msg) ? msg.value : (colon ? "parameter null or not set" : "parameter not set"));
        ctx->failed = true;
        ctx->status = 127; // like bash
        return;
    }
    default: { // # ## % %%
        expand_text(ctx, &w, word, word_len, in_dq, true);
        char* pattern = wb_to_pattern(&w, 0, w.len, ctx->scratch);
        push_value(out, remove_pattern(value, pattern, op == '%', doubled, ctx->scratch), in_dq);
        return;
    }
    }
}

/* expand_dollar
 * At a $ in w. Returns: index after the expansion.
 */
[[nodiscard]]
static size_t expand_dollar(Wctx* restrict ctx, Wbuf* restrict out, const char* restrict w, size_t len, size_t i,
                            bool in_dq, size_t dq_marker)
{
    size_t j = i + 1;
    if (j >= len) {
        wb_push(out, '$', in_dq ? M_QUOTED : M_LIT);
        return j;
    }

    char c = w[j];
    if (c == '(') {
        size_t close = match_close(w, len, j, '(', ')');
        // $(( expr )): the inner ( closes right before the outer one
        if (j + 1 < len && w[j + 1] == '(' && close < len) {
            size_t inner_close = match_close(w, len, j + 1, '(', ')');
            if (inner_close + 1 == close) {
                arith_substitute(ctx, out, w + j + 2, inner_close - j - 2, in_dq);
                return close + 1;
            }
        }
        size_t end = close < len ? close : len;
        command_substitute(ctx, out, w + j + 1, end - j - 1, in_dq);
        return end + 1;
    }

    if (c == '{') {
        size_t close = match_close(w, len, j, '{', '}');
        if (close >= len) {
            bad_substitution(ctx, w + j + 1, len - j - 1);
            return len;
        }
        expand_brace(ctx, out, w + j + 1, close - j - 1, in_dq, dq_marker);
        return close + 1;
    }

    if (word_is_name_start(c)) {
        size_t k = j;
        while (k < len && word_is_name_char(w[k])) {
            ++k;
        }
        Str value;
        (void)param_get(ctx, w + j, k - j, &value);
        push_value(out, value, in_dq);
        return k;
    }

    if (c == '@' || c == '*') {
        push_params(ctx, out, c, in_dq, dq_marker);
        return j + 1;
    }

    if (word_is_digit(c) || word_is_special_param(c)) {
        Str value;
        (void)param_get(ctx, w + j, 1, &value);
        push_value(out, value, in_dq);
        return j + 1;
    }

    wb_push(out, '$', in_dq ? M_QUOTED : M_LIT); // a $ that doesn't start an expansion is just a $
    return j;
}

/* expand_tilde
 * ~ or ~user at the start of the word, up to the first /. Returns: index after the tilde prefix (0 when it isn't one).
 */
[[nodiscard]]
static size_t expand_tilde(Wctx* restrict ctx, Wbuf* restrict out, const char* restrict w, size_t len)
{
    size_t end = 1;
    while (end < len && w[end] != '/') {
        if (!word_is_name_char(w[end]) && w[end] != '.' && w[end] != '-') {
            return 0; // quoted or expanded characters in the prefix: not a tilde prefix
        }
        ++end;
    }

    const char* home = NULL;
    if (end == 1) {
        home = getenv("HOME");
        if (!home) {
            struct passwd* pw = getpwuid(getuid());
            home = pw ? pw->pw_dir : NULL;
        }
    }
    else {
        Str user = word_str_dup_n(w + 1, end - 1, ctx->scratch);
        struct passwd* pw = getpwnam(user.value);
        home = pw ? pw->pw_dir : NULL;
    }
    if (!home) {
        return 0;
    }

    wb_push_n(out, home, strlen(home), M_QUOTED);
    return end;
}

/* expand_text
 * The first pass over a word (or the word part of ${X:-word}): everything but field splitting and globbing.
 */
static void expand_text(Wctx* restrict ctx, Wbuf* restrict out, const char* restrict w, size_t len, bool in_dq,
                        bool tilde)
{
    size_t i = 0;
    bool dq = in_dq;
    size_t dq_marker = SIZE_MAX;

    if (tilde && !in_dq && len && w[0] == '~') {
        i = expand_tilde(ctx, out, w, len);
        if (!i) {
            wb_push(out, '~', M_LIT);
            i = 1;
        }
    }

    while (i < len && !ctx->failed) {
        char c = w[i];

        if (c == '\'' && !dq) {
            wb_push(out, 0, M_EMPTY);
            size_t close = skip_single_quote(w, len, i);
            wb_push_n(out, w + i + 1, (close < len ? close : len) - i - 1, M_QUOTED);
            i = close + 1;
            continue;
        }

        if (c == '"') {
            if (in_dq) { // quotes inside "${X:-"a"}": already quoted
                ++i;
                continue;
            }
            dq = !dq;
            if (dq) {
                dq_marker = out->len;
                wb_push(out, 0, M_EMPTY);
            }
            ++i;
            continue;
        }

        if (c == '\\') {
            if (i + 1 >= len) {
                wb_push(out, '\\', dq ? M_QUOTED : M_LIT);
                ++i;
                continue;
            }
            char next = w[i + 1];
            if (next == '\n') { // line continuation
                i += 2;
                continue;
            }
            if (dq && next != '$' && next != '`' && next != '"' && next != '\\') {
                wb_push(out, '\\', M_QUOTED); // in double quotes a backslash only escapes $ ` " and itself
                ++i;
                continue;
            }
            wb_push(out, next, M_QUOTED);
            i += 2;
            continue;
        }

        if (c == '$') {
            i = expand_dollar(ctx, out, w, len, i, dq, dq_marker);
            continue;
        }

        if (c == '`') {
            // backslashes escape $ ` and \ inside backticks
            Wbuf cmd;
            wb_init(&cmd, ctx->scratch, 64);
            size_t j = i + 1;
            for (; j < len && w[j] != '`'; ++j) {
                if (w[j] == '\\' && j + 1 < len && (w[j + 1] == '$' || w[j + 1] == '`' || w[j + 1] == '\\')) {
                    ++j;
                }
                wb_push(&cmd, w[j], M_QUOTED);
            }
            command_substitute(ctx, out, cmd.c, cmd.len, dq);
            i = j + 1;
            continue;
        }

        wb_push(out, c, dq ? M_QUOTED : M_LIT);
        ++i;
    }
}

static void fields_push(Fields* restrict out, Str s, Arena* restrict scratch)
{
    if (out->count + 1 >= out->cap) {
        size_t new_cap = out->cap ? out->cap * 2 : 8;
        if (out->strs) {
            out->strs = arena_realloc(scratch, new_cap, Str, out->strs, out->cap);
        }
        else {
            out->strs = arena_malloc(scratch, new_cap, Str);
        }
        out->cap = new_cap;
    }
    out->strs[out->count++] = s;
    out->strs[out->count] = (Str){0};
}

static int glob_compare(const void* a, const void* b)
{
    return strcmp(*(const char* const*)a, *(const char* const*)b);
}

/* field_end
 * A field from b[start, end): glob it when it has unquoted pattern characters, add the result to out.
 */
static void field_end(Wbuf* restrict b, size_t start, size_t end, bool split, Fields* restrict out,
                      Arena* restrict scratch)
{
    bool pattern = false;
    if (split) {
        for (size_t i = start; i < end; ++i) {
            if ((b->m[i] == M_LIT || b->m[i] == M_EXP) && (b->c[i] == '*' || b->c[i] == '?' || b->c[i] == '[')) {
                pattern = true;
                break;
            }
        }
    }

    if (pattern) {
        char* p = wb_to_pattern(b, start, end, scratch);
        glob_t g = {0};
        if (!glob(p, 0, NULL, &g) && g.gl_pathc) {
            // sort bytewise like bash in the C locale, glob sorts by the current locale
            qsort(g.gl_pathv, g.gl_pathc, sizeof(char*), glob_compare);
            for (size_t i = 0; i < g.gl_pathc; ++i) {
                fields_push(out, word_str_dup_n(g.gl_pathv[i], strlen(g.gl_pathv[i]), scratch), scratch);
            }
            globfree(&g);
            return;
        }
        globfree(&g);
    }

    char* v = arena_malloc(scratch, end - start + 1, char);
    size_t n = 0;
    for (size_t i = start; i < end; ++i) {
        if (b->m[i] <= M_EXP) {
            v[n++] = b->c[i];
        }
    }
    v[n] = 0;
    fields_push(out, (Str){.value = v, .length = n + 1}, scratch);
}

/* fields_split
 * The second pass: split the buffer into fields on IFS (only characters from unquoted expansions) and glob them.
 */
static void fields_split(Wctx* restrict ctx, Wbuf* restrict b, bool split, Fields* restrict out)
{
    Str ifs = split ? ifs_get(ctx->sh) : Str_Lit("");
    size_t ifs_len = word_str_len(ifs);

    size_t start = 0;
    bool exists = false;    // the field has characters, or quotes that make it exist while empty
    bool ws_ended = false;  // the last field was ended by IFS whitespace
    for (size_t i = 0; i < b->len; ++i) {
        uint8_t m = b->m[i];
        char c = b->c[i];

        if (m == M_EMPTY) {
            exists = true;
            continue;
        }
        if (m == M_BREAK || m == M_SOFT_BREAK) {
            if (!split) {
                continue; // "$@" in an assignment: joined with spaces by wb_to_str
            }
            if (exists || m == M_BREAK) {
                field_end(b, start, i, split, out, ctx->scratch);
            }
            start = i + 1;
            exists = false;
            ws_ended = false;
            continue;
        }
        if (m == M_NOP) {
            continue;
        }

        if (m == M_EXP && ifs_len && memchr(ifs.value, c, ifs_len)) {
            bool ws = c == ' ' || c == '\t' || c == '\n';
            if (ws) {
                if (exists) {
                    field_end(b, start, i, split, out, ctx->scratch);
                    ws_ended = true;
                }
            }
            else {
                if (exists || !ws_ended) {
                    field_end(b, start, i, split, out, ctx->scratch); // a: :b has an empty field
                }
                ws_ended = false;
            }
            start = i + 1;
            exists = false;
            continue;
        }

        exists = true;
        ws_ended = false;
    }

    if (exists || !split) {
        field_end(b, start, b->len, split, out, ctx->scratch);
    }
}

bool word_expand(Str word, enum Word_Flags flags, Shell* restrict shell, Arena* restrict scratch, Fields* restrict out)
{
    assert(shell); assert(scratch); assert(out);
    if (!word.value || !word.length) {
        return true;
    }

    Wctx ctx = {.sh = shell, .scratch = scratch};
    Wbuf b;
    wb_init(&b, scratch, word.length * 2);
    expand_text(&ctx, &b, word.value, word_str_len(word), false, true);
    if (ctx.failed) {
        shell->status = ctx.status ? ctx.status : EXIT_FAILURE;
        return false;
    }

    if (flags & WF_NO_SPLIT) {
        fields_push(out, wb_to_str(&b, scratch), scratch);
        return true;
    }

    fields_split(&ctx, &b, true, out);
    return true;
}

Str* word_expand_str(Str word, Shell* restrict shell, Arena* restrict scratch)
{
    Fields fields = {0};
    if (!word_expand(word, WF_NO_SPLIT, shell, scratch, &fields) || !fields.count) {
        return NULL;
    }
    Str* s = arena_malloc(scratch, 1, Str);
    *s = fields.strs[0];
    return s;
}

bool word_needs_expansion(Str s)
{
    for (size_t i = 0; i < word_str_len(s); ++i) {
        switch (s.value[i]) {
        case '\'':
        case '"':
        case '\\':
        case '$':
        case '`':
        case '~':
        case '*':
        case '?':
        case '[':
            return true;
        default:
            break;
        }
    }
    return false;
}
