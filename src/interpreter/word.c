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
#include <ctype.h>
#include <fnmatch.h>
#include <langinfo.h>
#include <limits.h>
#include <locale.h>
#include <pwd.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>
#include <wchar.h>
#include <wctype.h>

#include "../ttyio/ttyio.h"
#include "../vars.h"
#include "arith.h"
#include "glob.h"
#include "interpreter.h"
#include "more.h"
#include "ps1.h"
#include "scan.h"
#include "word.h"

extern char** environ;

/* Mark
 * Where a character in the expansion buffer came from.
 */
enum Mark : uint8_t {
    M_LIT,        // the word's own unquoted text: a pattern character in it is matched, it's never split
    M_QUOTED,     // quoted text or the result of a quoted expansion: never split or matched
    M_EXP,        // the result of an unquoted expansion: split on IFS, and matched
    M_BREAK,      // no character: end the field here, even when it's empty ("$@")
    M_SOFT_BREAK, // end the field here when it isn't empty (unquoted $@ and $*). Its character joins them where a word
                  // isn't split (x=$*), 0 when there's none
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
    bool assign_value; // the word is an assignment's value
    bool heredoc;      // a here-document's body: like double quotes, but a " is just a "
    int depth;         // ${!name} indirections being expanded
    int status;        // exit status when failed, 1 unless set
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

static void expand_text(Wctx* restrict ctx, Wbuf* restrict out, const char* restrict w, size_t len, bool in_dq,
                        bool tilde);

[[nodiscard]]
static inline size_t word_str_len(Str s)
{
    return s.length ? s.length - 1 : 0;
}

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
    const char* env = vars_env_get(sh->vars, Str_Lit("IFS"));
    if (env) {
        return (Str){.value = (char*)env, .length = strlen(env) + 1};
    }
    return Str_Lit(" \t\n");
}

[[nodiscard]]
static Array* array_lookup(Wctx* restrict ctx, const char* restrict name, size_t n);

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
        case '-': { // the set options that are on
            char flags[16];
            size_t f = 0;
            // in bash's order: h (command hashing) and B (brace expansion) are always on in bash and ncsh
            if (sh->opt.allexport) flags[f++] = 'a';
            if (sh->opt.errexit) flags[f++] = 'e';
            if (sh->opt.noglob) flags[f++] = 'f';
            flags[f++] = 'h';
            if (sh->interactive) flags[f++] = 'i';
            if (sh->interactive && !sh->no_job_control) flags[f++] = 'm';
            if (sh->opt.nounset) flags[f++] = 'u';
            if (sh->opt.xtrace) flags[f++] = 'x';
            flags[f++] = 'B';
            if (sh->opt.noclobber) flags[f++] = 'C';
            if (sh->invocation) flags[f++] = sh->invocation;
            *value = word_str_dup_n(flags, f, ctx->scratch);
            return true;
        }
        default:
            break;
        }
    }

    // bash's dynamic variables
    if (n == 6 && !memcmp(name, "LINENO", 6)) {
        *value = word_str_num((long long)sh->lineno, ctx->scratch);
        return true;
    }
    if (n == 6 && !memcmp(name, "RANDOM", 6)) {
        static bool seeded;
        if (!seeded) {
            srand((unsigned)time(NULL) ^ (unsigned)getpid());
            seeded = true;
        }
        *value = word_str_num(rand() % 32768, ctx->scratch);
        return true;
    }
    if (n == 7 && !memcmp(name, "BASHPID", 7)) { // in a subshell: its own pid, $$ is the shell's
        *value = word_str_num(getpid(), ctx->scratch);
        return true;
    }
    if (n == 7 && !memcmp(name, "SECONDS", 7)) {
        long now = (long)time(NULL);
        *value = word_str_num(sh->start_time ? now - sh->start_time : 0, ctx->scratch);
        return true;
    }

    if (n == 8 && (!memcmp(name, "FUNCNAME", 8) || !memcmp(name, "DIRSTACK", 8))) {
        Array* a = array_lookup(ctx, name, n);
        if (a && a->count) {
            *value = a->vals[0];
        }
        return a && a->count;
    }

    Var* var = vars_get(sh->vars, (Str){.value = (char*)name, .length = n + 1});
    if (var && var->type == V_ASSOC) { // $m is ${m[0]}
        Str* v = assoc_get(var->val.m, Str_Lit("0"));
        if (v) {
            *value = *v;
        }
        return v != NULL;
    }
    if (var && var->type == V_ARRAY) { // $a is ${a[0]}
        Str* v = array_get(var->val.a, 0);
        if (v) {
            *value = *v;
        }
        return v != NULL;
    }
    if (var) {
        *value = var->val.s;
        return true;
    }

    const char* env = vars_env_get(sh->vars, (Str){.value = (char*)name, .length = n + 1});
    if (env) {
        *value = (Str){.value = (char*)env, .length = strlen(env) + 1};
        return true;
    }
    return false;
}

/* param_get_strict
 * param_get for a plain expansion like $X or ${#X}: with set -u, an unset parameter is an error.
 */
static bool param_get_strict(Wctx* restrict ctx, const char* restrict name, size_t n, Str* restrict value)
{
    bool set = param_get(ctx, name, n, value);
    if (!set && ctx->sh->opt.nounset && !ctx->failed) {
        tty_fprintln(stderr, "ncsh: %.*s: unbound variable", (int)n, name);
        ctx->failed = true;
        ctx->status = 127; // like bash
    }
    return set;
}

/* push_value
 * Add the result of an expansion: split later when it isn't quoted.
 */
static void push_value(Wbuf* restrict out, Str value, bool in_dq)
{
    wb_push_n(out, value.value, word_str_len(value), in_dq ? M_QUOTED : M_EXP);
}

/* push_param_list
 * $@ and $*: "$@" is one field per parameter, "$*" one field joined with the first character of IFS,
 * unquoted both are every parameter, each split again.
 */
static void push_param_list(Wctx* restrict ctx, Wbuf* restrict out, Str* restrict params, size_t count, char which,
                            bool in_dq, size_t dq_marker)
{
    if (in_dq && which == '@') {
        if (!count && dq_marker < out->len) {
            out->m[dq_marker] = M_NOP; // "$@" without parameters is no field at all, not an empty one
        }
        for (size_t i = 0; i < count; ++i) {
            if (i) {
                wb_push(out, 0, M_BREAK);
                wb_push(out, 0, M_EMPTY); // the next field is quoted too: it exists even when it's empty
            }
            push_value(out, params[i], true);
        }
        return;
    }

    if (in_dq) {
        Str ifs = ifs_get(ctx->sh);
        for (size_t i = 0; i < count; ++i) {
            if (i && word_str_len(ifs)) {
                wb_push(out, ifs.value[0], M_QUOTED);
            }
            push_value(out, params[i], true);
        }
        return;
    }

    Str ifs = ifs_get(ctx->sh);
    char separator = which == '@' ? ' ' : word_str_len(ifs) ? ifs.value[0] : 0;
    for (size_t i = 0; i < count; ++i) {
        if (i) {
            wb_push(out, separator, M_SOFT_BREAK);
        }
        push_value(out, params[i], false);
    }
}

static void push_params(Wctx* restrict ctx, Wbuf* restrict out, char which, bool in_dq, size_t dq_marker)
{
    push_param_list(ctx, out, ctx->sh->params, ctx->sh->params_count, which, in_dq, dq_marker);
}

/* wb_char
 * The character at i, also the one that joins the values of $* and $@. Returns: false for a marker without one.
 */
[[nodiscard]]
static bool wb_char(Wbuf* restrict b, size_t i, char* restrict c)
{
    *c = b->m[i] == M_BREAK ? ' ' : b->c[i];
    return b->m[i] <= M_BREAK || (b->m[i] == M_SOFT_BREAK && *c);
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
        if (wb_char(b, i, &v[n])) {
            ++n;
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
        char c;
        if (!wb_char(b, i, &c)) {
            continue;
        }
        if ((b->m[i] == M_QUOTED && strchr("*?[]()|@+!", c)) || c == '\\') {
            p[n++] = '\\';
        }
        p[n++] = c;
    }
    p[n] = 0;
    return p;
}

/* wb_to_regex
 * An expansion buffer as an extended regular expression: quoted characters match themselves, like in [[ x =~ "a.b" ]]
 * and \\. In a bracket expression nothing is escaped, a backslash is a character of the set there.
 */
[[nodiscard]]
static char* wb_to_regex(Wbuf* restrict b, Arena* restrict scratch)
{
    char* p = arena_malloc(scratch, b->len * 2 + 1, char);
    size_t n = 0;
    bool in_set = false;
    bool set_start = false; // right after the [ or [^: a ] is a character there
    char class = 0;         // in [:alpha:], [.x.] or [=x=]: its second character
    for (size_t i = 0; i < b->len; ++i) {
        char c;
        if (!wb_char(b, i, &c)) {
            continue;
        }
        bool quoted = b->m[i] == M_QUOTED;
        char next = i + 1 < b->len && b->m[i + 1] <= M_EXP ? b->c[i + 1] : 0;
        if (!in_set) {
            if (quoted && strchr("\\^$.[]|()*+?{}", c)) {
                p[n++] = '\\';
            }
            else if (!quoted && c == '\\' && next) { // from an unquoted $re: an escape of the regex itself
                p[n++] = c;
                p[n++] = next;
                ++i;
                continue;
            }
            in_set = set_start = !quoted && c == '[';
            p[n++] = c;
            continue;
        }
        p[n++] = c;
        if (class) {
            if (c == class && next == ']') {
                p[n++] = next;
                ++i;
                class = 0;
            }
        }
        else if (c == '[' && (next == ':' || next == '.' || next == '=')) {
            p[n++] = next;
            ++i;
            class = next;
        }
        else if (c == ']' && !set_start && !quoted) {
            in_set = false;
        }
        set_start = set_start && c == '^' && p[n - 2] == '[';
    }
    p[n] = 0;
    return p;
}

/* Characters
 * Lengths, offsets and patterns are in characters of the locale. LC_ALL, LC_CTYPE and LANG can be set at any time, like
 * any other variable.
 */

/* locale_name
 * The value of a locale variable, NULL when it's unset or empty.
 */
[[nodiscard]]
static const char* locale_name(Shell* restrict sh, Str name)
{
    Var* var = vars_get(sh->vars, name);
    const char* value = var ? (var->type == V_STR ? var->val.s.value : NULL) : vars_env_get(sh->vars, name);
    return value && *value ? value : NULL;
}

/* locale_utf8
 * Use the locale the variables name now, for fnmatch and the other functions that depend on it.
 * Returns: whether characters can have more than one byte (UTF-8, no other encoding with that is supported).
 */
static bool locale_utf8(Shell* restrict sh)
{
    static char current[128] = "C"; // what a program starts with
    static bool utf8 = false;
    const char* name = locale_name(sh, Str_Lit("LC_ALL"));
    name = name ? name : locale_name(sh, Str_Lit("LC_CTYPE"));
    name = name ? name : locale_name(sh, Str_Lit("LANG"));
    if (!name || strlen(name) >= sizeof(current)) {
        name = "C";
    }
    if (strcmp(name, current)) {
        memcpy(current, name, strlen(name) + 1);
        if (!setlocale(LC_CTYPE, name)) {
            (void)setlocale(LC_CTYPE, "C");
        }
        utf8 = !strcmp(nl_langinfo(CODESET), "UTF-8");
    }
    return utf8;
}

/* char_starts
 * Whether a character starts at c.
 */
[[nodiscard]]
static inline bool char_starts(char c, bool utf8)
{
    return !utf8 || ((unsigned char)c & 0xC0) != 0x80;
}

[[nodiscard]]
static size_t char_count(Str s, bool utf8)
{
    size_t count = 0;
    for (size_t i = 0; i < word_str_len(s); ++i) {
        count += char_starts(s.value[i], utf8);
    }
    return count;
}

/* char_offset
 * The index of character n, the end of s when it's shorter.
 */
[[nodiscard]]
static size_t char_offset(Str s, size_t n, bool utf8)
{
    size_t len = word_str_len(s);
    if (!utf8) {
        return n < len ? n : len;
    }
    size_t i = 0;
    for (; i < len; ++i) {
        if (char_starts(s.value[i], utf8) && !n--) {
            break;
        }
    }
    return i;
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

/* arith_text
 * Expand expr like in double quotes, then evaluate it. Returns false on an error (ctx->failed is set).
 */
[[nodiscard]]
static bool arith_text(Wctx* restrict ctx, const char* restrict expr, size_t n, int64_t* restrict v)
{
    Wbuf b;
    wb_init(&b, ctx->scratch, n + 1);
    expand_text(ctx, &b, expr, n, false, false);
    if (ctx->failed) {
        return false;
    }
    Str s = wb_to_str(&b, ctx->scratch);
    if (!arith_eval(s.value, word_str_len(s), ctx->sh, ctx->scratch, v)) {
        ctx->failed = true;
        return false;
    }
    return true;
}

/* arith_substitute
 * $(( expr ))
 */
static void arith_substitute(Wctx* restrict ctx, Wbuf* restrict out, const char* restrict expr, size_t n, bool in_dq)
{
    int64_t v;
    if (arith_text(ctx, expr, n, &v)) {
        push_value(out, word_str_num((long long)v, ctx->scratch), in_dq);
    }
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
static Str remove_pattern(Str value, const char* restrict pattern, int flags, bool suffix, bool longest, bool utf8,
                          Arena* restrict scratch)
{
    size_t len = word_str_len(value);
    char* buf = arena_malloc(scratch, len + 1, char);
    for (size_t step = 0; step <= len; ++step) {
        // prefixes: shortest tries lengths 0, 1, ... longest len, len - 1, ...
        // suffixes: the suffix starts at k: shortest tries k = len, len - 1, ... longest 0, 1, ...
        size_t k = suffix ? (longest ? step : len - step) : (longest ? len - step : step);
        if (!char_starts(value.value[k], utf8)) {
            continue;
        }
        const char* part = suffix ? value.value + k : buf;
        if (!suffix) {
            memcpy(buf, value.value, k);
            buf[k] = 0;
        }
        if (!fnmatch(pattern, part, flags)) {
            return suffix ? word_str_dup_n(value.value, k, scratch) : word_str_dup_n(value.value + k, len - k, scratch);
        }
    }
    return value;
}

enum Subst_Mode : uint8_t {
    SUB_FIRST,  // ${X/p/r}
    SUB_ALL,    // ${X//p/r}
    SUB_PREFIX, // ${X/#p/r}
    SUB_SUFFIX, // ${X/%p/r}
};

/* Transform
 * The ${} forms that change a value: applied to each parameter for $@ and $*.
 */
typedef struct {
    char op; // '#' '%' '/' '^' ','
    bool doubled;
    enum Subst_Mode mode;
    bool utf8;             // characters can have more than one byte
    const char* pattern;   // "" when there's none
    int flags;             // for fnmatch
    bool ampersand;        // an unquoted & in the replacement is what matched (shopt patsub_replacement)
    Wbuf* replacement;     // for /: marks tell an unquoted & (the matched text) from a quoted one
} Transform;

/* matches
 * Whether value[start, end) matches pattern. buf has room for value.
 */
[[nodiscard]]
static bool matches(Transform* restrict t, Str value, size_t start, size_t end, char* restrict buf)
{
    memcpy(buf, value.value + start, end - start);
    buf[end - start] = 0;
    return !fnmatch(t->pattern, buf, t->flags);
}

static void push_replacement(Wbuf* restrict out, Transform* restrict t, Str value, size_t start, size_t end)
{
    Wbuf* repl = t->replacement;
    for (size_t i = 0; i < repl->len; ++i) {
        char c;
        if (!wb_char(repl, i, &c)) {
            continue;
        }
        if (c == '&' && repl->m[i] == M_LIT && t->ampersand) {
            wb_push_n(out, value.value + start, end - start, M_QUOTED);
        }
        else {
            wb_push(out, c, M_QUOTED);
        }
    }
}

/* substitute
 * ${X/p/r}: replace the longest match of pattern, the first one or all of them, or one at the start or end.
 */
[[nodiscard]]
static Str substitute(Str value, Transform* restrict t, Arena* restrict scratch)
{
    size_t len = word_str_len(value);
    if (!*t->pattern && (t->mode == SUB_FIRST || t->mode == SUB_ALL)) {
        return value;
    }

    char* buf = arena_malloc(scratch, len + 1, char);
    // a match starts at s when pattern* matches from s: one fnmatch per position before looking for the end
    size_t plen = strlen(t->pattern);
    char* starts = arena_malloc(scratch, plen + 2, char);
    memcpy(starts, t->pattern, plen);
    starts[plen] = '*';
    starts[plen + 1] = 0;

    Wbuf out;
    wb_init(&out, scratch, len + 16);
    size_t pos = 0;
    bool replaced = false;
    while (pos <= len) {
        bool found = false;
        size_t s = pos, e = 0;
        if (t->mode == SUB_SUFFIX) {
            for (s = pos; s <= len && !found; ++s) {
                found = char_starts(value.value[s], t->utf8) && matches(t, value, s, len, buf);
            }
            --s;
            e = len;
        }
        else {
            size_t last_start = t->mode == SUB_PREFIX ? pos : len;
            for (s = pos; s <= last_start && !found; ++s) {
                if (!char_starts(value.value[s], t->utf8) || fnmatch(starts, value.value + s, t->flags)) {
                    continue;
                }
                for (e = len + 1; e-- > s;) {
                    if (char_starts(value.value[e], t->utf8) && matches(t, value, s, e, buf)) {
                        found = true;
                        break;
                    }
                }
            }
            if (found) {
                --s;
            }
        }
        if (!found) {
            break;
        }

        wb_push_n(&out, value.value + pos, s - pos, M_QUOTED);
        push_replacement(&out, t, value, s, e);
        replaced = true;
        pos = e;
        if (t->mode != SUB_ALL) {
            break;
        }
        if (e == s) { // an empty match: keep the next character and look after it
            do {
                if (pos < len) {
                    wb_push(&out, value.value[pos], M_QUOTED);
                }
                ++pos;
            } while (pos < len && !char_starts(value.value[pos], t->utf8));
        }
    }

    if (!replaced) {
        return value;
    }
    if (pos < len) {
        wb_push_n(&out, value.value + pos, len - pos, M_QUOTED);
    }
    return wb_to_str(&out, scratch);
}

/* change_case
 * ${X^} ${X^^} ${X,} ${X,,}: upper or lower case the first or every character that matches pattern (any by default).
 */
[[nodiscard]]
static Str change_case(Str value, Transform* restrict t, Arena* restrict scratch)
{
    size_t len = word_str_len(value);
    char* r = arena_malloc(scratch, len * MB_LEN_MAX + 1, char); // the other case can have more bytes
    size_t n = 0;
    for (size_t i = 0; i < len;) {
        size_t end = i + 1;
        while (end < len && !char_starts(value.value[end], t->utf8)) {
            ++end;
        }
        char one[MB_LEN_MAX + 1] = {0};
        size_t size = end - i < MB_LEN_MAX ? end - i : MB_LEN_MAX;
        memcpy(one, value.value + i, size);
        i += size;
        if ((n && !t->doubled) || (*t->pattern && fnmatch(t->pattern, one, t->flags))) {
            memcpy(r + n, one, size);
            n += size;
            continue;
        }
        wchar_t wide;
        mbstate_t state = {0};
        size_t used = t->utf8 ? mbrtowc(&wide, one, size, &state) : 1;
        if (!t->utf8 || size == 1 || used != size) {
            for (size_t k = 0; k < size; ++k) {
                unsigned char c = (unsigned char)one[k];
                r[n++] = (char)(t->op == '^' ? toupper(c) : tolower(c));
            }
            continue;
        }
        state = (mbstate_t){0};
        size_t written = wcrtomb(r + n, (wchar_t)(t->op == '^' ? towupper((wint_t)wide) : towlower((wint_t)wide)), &state);
        if (written == (size_t)-1) {
            memcpy(r + n, one, size);
            written = size;
        }
        n += written;
    }
    r[n] = 0;
    return (Str){.value = r, .length = n + 1};
}

[[nodiscard]]
static Str transform_apply(Str value, Transform* restrict t, Arena* restrict scratch)
{
    switch (t->op) {
    case '/':
        return substitute(value, t, scratch);
    case '^':
    case ',':
        return change_case(value, t, scratch);
    default:
        return remove_pattern(value, t->pattern, t->flags, t->op == '%', t->doubled, t->utf8, scratch);
    }
}

static int names_compare(const void* a, const void* b)
{
    return strcmp(((const Str*)a)->value, ((const Str*)b)->value);
}

/* find_unquoted
 * Index of the first c in b[i, n) that isn't quoted, escaped, or inside a nested expansion. n when there's none.
 */
[[nodiscard]]
static size_t find_unquoted(const char* restrict b, size_t n, size_t i, char c)
{
    for (; i < n; ++i) {
        if (b[i] == c) {
            return i;
        }
        switch (b[i]) {
        case '\\':
            ++i;
            break;
        case '\'':
            i = scan_single_quote_end(b, n, i);
            break;
        case '"':
            i = scan_double_quote_end(b, n, i);
            break;
        case '$':
            if (i + 1 < n && b[i + 1] == '(') {
                i = scan_substitution_end(b, n, i + 1);
            }
            else if (i + 1 < n && b[i + 1] == '{') {
                i = scan_brace_end(b, n, i + 1);
            }
            else if (i + 1 < n && b[i + 1] == '\'') {
                i = scan_ansi_quote_end(b, n, i + 1);
            }
            break;
        case '(':
            i = scan_paren_end(b, n, i);
            break;
        default:
            break;
        }
    }
    return n;
}

/* brace_skip_quote
 * In a ${a[...]} subscript: at a quote, the index of its end.
 */
[[nodiscard]]
static size_t brace_skip_quote(const char* restrict b, size_t n, size_t i)
{
    if (b[i] == '\'') {
        return scan_single_quote_end(b, n, i);
    }
    if (b[i] == '"') {
        return scan_double_quote_end(b, n, i);
    }
    if (b[i] == '\\') {
        return i + 1;
    }
    return i;
}

/* Param_Ref
 * What a ${ ... } refers to: a parameter, an element of an array (${a[i]}), or a list of values ($@, $*,
 * ${a[@]}, ${a[*]}).
 */
typedef struct {
    const char* name;
    size_t name_len;
    bool list;     // several values
    char which;    // '@' or '*' for a list
    Str* values;   // the list
    size_t count;
    int64_t* idx;  // the array's indices for ${a[@]}, NULL for $@
    Str* keys;     // an associative array's keys for ${m[@]}
    bool scalar;   // ${x[@]} of a variable that isn't an array: values is a copy of its value
    bool has_sub;  // ${a[i]}
    int64_t sub;
    bool has_key;  // ${m[key]}
    Str key;
} Param_Ref;

/* array_lookup
 * The array named name, PIPESTATUS made from the shell's statuses. NULL when it isn't an array.
 */
[[nodiscard]]
static Array* array_lookup(Wctx* restrict ctx, const char* restrict name, size_t n)
{
    Shell* sh = ctx->sh;
    if (n == 10 && !memcmp(name, "PIPESTATUS", 10)) {
        // temporary, in scratch: only read, array_set is for the shell's own arrays on the heap
        Array* a = arena_malloc(ctx->scratch, 1, Array);
        a->idx = arena_malloc(ctx->scratch, sh->pipestatus_count + 1, int64_t);
        a->vals = arena_malloc(ctx->scratch, sh->pipestatus_count + 1, Str);
        a->count = sh->pipestatus_count;
        for (size_t i = 0; i < a->count; ++i) {
            a->idx[i] = (int64_t)i;
            a->vals[i] = word_str_num(sh->pipestatus[i], ctx->scratch);
        }
        return a;
    }
    if (n == 8 && !memcmp(name, "FUNCNAME", 8)) { // the innermost one first
        Array* a = arena_malloc(ctx->scratch, 1, Array);
        size_t count = sh->frames_funcs ? sh->frames_count : 0;
        a->idx = arena_malloc(ctx->scratch, count + 1, int64_t);
        a->vals = arena_malloc(ctx->scratch, count + 1, Str);
        a->count = count;
        for (size_t i = 0; i < count; ++i) {
            a->idx[i] = (int64_t)i;
            a->vals[i] = Str_Get((char*)sh->frames[count - 1 - i]);
        }
        return a;
    }
    if (n == 8 && !memcmp(name, "DIRSTACK", 8)) {
        Array* a = arena_malloc(ctx->scratch, 1, Array);
        a->count = sh->dirs_count + 1;
        a->idx = arena_malloc(ctx->scratch, a->count, int64_t);
        a->vals = arena_malloc(ctx->scratch, a->count, Str);
        for (size_t i = 0; i < a->count; ++i) {
            a->idx[i] = (int64_t)i;
            a->vals[i] = dirs_get(sh, (long)i, ctx->scratch);
        }
        return a;
    }
    return vars_array_get(sh->vars, (Str){.value = (char*)name, .length = n + 1});
}

/* ref_get
 * The value of a reference that isn't a list. strict: set -u applies.
 * Returns: whether it's set.
 */
static bool ref_get(Wctx* restrict ctx, Param_Ref* restrict ref, Str* restrict value, bool strict)
{
    if (ref->has_key) {
        Str* v = assoc_get(vars_assoc_get(ctx->sh->vars, (Str){.value = (char*)ref->name, .length = ref->name_len + 1}),
                           ref->key);
        *value = v ? *v : Str_Lit("");
        if (!v && strict && ctx->sh->opt.nounset && !ctx->failed) {
            tty_fprintln(stderr, "ncsh: %.*s[%s]: unbound variable", (int)ref->name_len, ref->name, ref->key.value);
            ctx->failed = true;
            ctx->status = 127;
        }
        return v != NULL;
    }
    if (!ref->has_sub) {
        return strict ? param_get_strict(ctx, ref->name, ref->name_len, value)
                      : param_get(ctx, ref->name, ref->name_len, value);
    }
    *value = Str_Lit("");
    Array* a = array_lookup(ctx, ref->name, ref->name_len);
    bool set = false;
    if (a) {
        int64_t i = ref->sub < 0 ? ref->sub + array_max(a) + 1 : ref->sub;
        Str* v = i >= 0 ? array_get(a, i) : NULL;
        if (v) {
            *value = *v;
            set = true;
        }
    }
    else if (ref->sub == 0 || ref->sub == -1) { // a scalar is element 0
        set = param_get(ctx, ref->name, ref->name_len, value);
    }
    if (!set && strict && ctx->sh->opt.nounset && !ctx->failed) {
        tty_fprintln(stderr, "ncsh: %.*s[%lld]: unbound variable", (int)ref->name_len, ref->name, (long long)ref->sub);
        ctx->failed = true;
        ctx->status = 127;
    }
    return set;
}

/* ref_list_load
 * Point a list reference at the values the parameter or array has now. They're the variable's own: after anything that
 * can change it (expanding a pattern, evaluating an offset), load them again.
 */
static void ref_list_load(Wctx* restrict ctx, Param_Ref* restrict ref)
{
    if (ref->scalar) { // like the value of $x: taken first
        return;
    }
    ref->values = NULL;
    ref->count = 0;
    ref->idx = NULL;
    ref->keys = NULL;
    if (ref->name[0] == '@' || ref->name[0] == '*') {
        ref->values = ctx->sh->params;
        ref->count = ctx->sh->params_count;
        return;
    }
    Assoc* m = vars_assoc_get(ctx->sh->vars, (Str){.value = (char*)ref->name, .length = ref->name_len + 1});
    if (m) {
        ref->values = m->vals;
        ref->count = m->count;
        ref->keys = m->keys ? m->keys : arena_malloc(ctx->scratch, 1, Str);
        return;
    }
    Array* a = array_lookup(ctx, ref->name, ref->name_len);
    if (a) {
        ref->values = a->vals;
        ref->count = a->count;
        ref->idx = a->idx ? a->idx : arena_malloc(ctx->scratch, 1, int64_t); // an empty array is still one
        return;
    }
    ref->idx = arena_malloc(ctx->scratch, 1, int64_t);
    Str value;
    if (param_get(ctx, ref->name, ref->name_len, &value)) { // a scalar is an array of one element
        ref->values = arena_malloc(ctx->scratch, 1, Str);
        ref->values[0] = word_str_dup_n(value.value, word_str_len(value), ctx->scratch);
        ref->count = 1;
        ref->scalar = true;
    }
}

/* ref_get_copy
 * The value of a reference that isn't a list, in scratch: for operators that expand or evaluate something before they
 * use it. bash also takes the value first: x=ab; ${x/a/$((x=1))} is 1b.
 */
static void ref_get_copy(Wctx* restrict ctx, Param_Ref* restrict ref, Str* restrict value)
{
    (void)ref_get(ctx, ref, value, true);
    *value = word_str_dup_n(value->value, word_str_len(*value), ctx->scratch);
}

/* list_joined
 * A list as one string joined with spaces, for the ${} forms that test it.
 */
[[nodiscard]]
static Str list_joined(Wctx* restrict ctx, Param_Ref* restrict ref)
{
    Wbuf b;
    wb_init(&b, ctx->scratch, 64);
    for (size_t i = 0; i < ref->count; ++i) {
        if (i) {
            wb_push(&b, ' ', M_QUOTED);
        }
        push_value(&b, ref->values[i], true);
    }
    return word_str_dup_n(b.c, b.len, ctx->scratch);
}

/* substring
 * ${X:off} ${X:off:len}, ${@:off:len} for parameters, and ${a[@]:off:len} for arrays (elements from index off).
 * off and len are arithmetic expressions.
 */
static void substring(Wctx* restrict ctx, Wbuf* restrict out, Param_Ref* restrict ref, const char* restrict b,
                      size_t p, size_t n, bool in_dq, size_t dq_marker)
{
    Str value = Str_Lit("");
    if (!ref->list) {
        ref_get_copy(ctx, ref, &value);
        if (ctx->failed) {
            return;
        }
    }
    size_t colon = find_unquoted(b, n, p, ':');
    int64_t off, count = 0;
    if (!arith_text(ctx, b + p, colon - p, &off)) {
        return;
    }
    bool has_count = colon < n;
    if (has_count && !arith_text(ctx, b + colon + 1, n - colon - 1, &count)) {
        return;
    }
    if (ref->list) {
        ref_list_load(ctx, ref);
    }
    if (ref->list && has_count && count < 0) {
        tty_fprintln(stderr, "ncsh: %lld: substring expression < 0", (long long)count);
        ctx->failed = true;
        return;
    }

    if (ref->list && ref->keys) { // an associative array: by position
        int64_t total = (int64_t)ref->count;
        if (off < 0) {
            off += total;
        }
        if (off < 0 || off > total) {
            off = total;
        }
        size_t k = (size_t)(total - off);
        if (has_count && (size_t)count < k) {
            k = (size_t)count;
        }
        push_param_list(ctx, out, ref->values + off, k, ref->which, in_dq, dq_marker);
        return;
    }

    if (ref->list && ref->idx) { // an array: the elements whose index is at least off
        if (off < 0) {
            off += (ref->count ? ref->idx[ref->count - 1] : -1) + 1;
        }
        size_t first = 0;
        while (first < ref->count && ref->idx[first] < off) {
            ++first;
        }
        size_t k = ref->count - first;
        if (off < 0) {
            k = 0;
        }
        if (has_count && (size_t)count < k) {
            k = (size_t)count;
        }
        push_param_list(ctx, out, ref->values + first, k, ref->which, in_dq, dq_marker);
        return;
    }

    if (ref->list) {
        // offset 0 is $0, negative offsets count back from the last parameter
        int64_t total = (int64_t)ref->count + 1;
        if (off < 0) {
            off += total;
        }
        int64_t end = has_count && count < total ? off + count : total;
        if (off < 0 || off >= total) {
            off = end = 0;
        }
        end = end > total ? total : end;
        size_t k = end > off ? (size_t)(end - off) : 0;
        Str* list = arena_malloc(ctx->scratch, k + 1, Str);
        for (size_t i = 0; i < k; ++i) {
            size_t index = (size_t)off + i;
            list[i] = index ? ref->values[index - 1] : (ctx->sh->name.value ? ctx->sh->name : Str_Lit("ncsh"));
        }
        push_param_list(ctx, out, list, k, ref->which, in_dq, dq_marker);
        return;
    }

    bool utf8 = locale_utf8(ctx->sh);
    int64_t len = (int64_t)char_count(value, utf8);
    if (off < 0) {
        off += len;
    }
    if (off < 0 || off > len) {
        push_value(out, Str_Lit(""), in_dq);
        return;
    }
    int64_t end = len;
    if (has_count) {
        end = count < 0 ? len + count : (count < len - off ? off + count : len);
        if (end < off) {
            tty_fprintln(stderr, "ncsh: %lld: substring expression < 0", (long long)count);
            ctx->failed = true;
            return;
        }
    }
    size_t first = char_offset(value, (size_t)off, utf8);
    size_t last = char_offset(value, (size_t)end, utf8);
    push_value(out, word_str_dup_n(value.value + first, last - first, ctx->scratch), in_dq);
}

[[nodiscard]]
static size_t expand_ansi_quote(Wbuf* restrict out, const char* restrict w, size_t len, size_t i);

/* quote_value
 * ${x@Q}: in single quotes, or $' ' when it has control characters.
 */
static void quote_value(Wbuf* restrict out, Str value)
{
    size_t len = word_str_len(value);
    bool control = false;
    for (size_t i = 0; i < len; ++i) {
        control |= (unsigned char)value.value[i] < 0x20 || value.value[i] == 0x7f;
    }
    if (len == 1 && value.value[0] == '\'') {
        wb_push_n(out, "\\'", 2, M_QUOTED);
        return;
    }
    wb_push_n(out, "$'", 2, control ? M_QUOTED : M_NOP);
    if (!control) {
        wb_push(out, '\'', M_QUOTED);
    }
    for (size_t i = 0; i < len; ++i) {
        char c = value.value[i];
        static const char escaped[] = "\a\b\t\n\v\f\r\033", names[] = "abtnvfrE";
        const char* escape = strchr(escaped, c);
        if (!control) {
            wb_push_n(out, c == '\'' ? "'\\''" : &c, c == '\'' ? 4 : 1, M_QUOTED);
        }
        else if (escape || c == '\'' || c == '\\') {
            wb_push(out, '\\', M_QUOTED);
            wb_push(out, escape ? names[escape - escaped] : c, M_QUOTED);
        }
        else if ((unsigned char)c < 0x20 || c == 0x7f) {
            char octal[8];
            int n = snprintf(octal, sizeof(octal), "\\%03o", (unsigned char)c);
            wb_push_n(out, octal, (size_t)n, M_QUOTED);
        }
        else {
            wb_push(out, c, M_QUOTED);
        }
    }
    wb_push(out, '\'', M_QUOTED);
}

/* declared_value
 * A value in double quotes, with " \ $ ` escaped.
 */
static void declared_value(Wbuf* restrict out, const char* restrict v)
{
    wb_push(out, '"', M_QUOTED);
    for (; *v; ++v) {
        if (*v == '"' || *v == '\\' || *v == '$' || *v == '`') {
            wb_push(out, '\\', M_QUOTED);
        }
        wb_push(out, *v, M_QUOTED);
    }
    wb_push(out, '"', M_QUOTED);
}

/* declared_key
 * A key of an associative array, in quotes when it needs them.
 */
static void declared_key(Wbuf* restrict out, const char* restrict k)
{
    bool plain = *k;
    for (const char* c = k; *c && plain; ++c) {
        plain = word_is_name_char(*c) || *c == '-' || *c == '.';
    }
    if (plain) {
        wb_push_n(out, k, strlen(k), M_QUOTED);
    }
    else {
        declared_value(out, k);
    }
}

/* declared_flags
 * The letters of declare for what name is, ${x@a}. flags has room for 16. Returns: how many.
 */
static size_t declared_flags(Shell* restrict sh, Str name, Var* restrict v, char* restrict flags)
{
    size_t f = 0;
    bool exported = (vars_env_get(sh->vars, name) || (v && v->attrs.exported)) && !(v && v->attrs.nameref);
    if (v && v->type == V_ARRAY) flags[f++] = 'a';
    if (v && v->type == V_ASSOC) flags[f++] = 'A';
    if (v && v->attrs.integer) flags[f++] = 'i';
    if (v && v->attrs.nameref) flags[f++] = 'n';
    if (v && v->readonly) flags[f++] = 'r';
    if (exported) flags[f++] = 'x';
    if (v && v->attrs.lower) flags[f++] = 'l';
    if (v && v->attrs.upper) flags[f++] = 'u';
    flags[f] = 0;
    return f;
}

/* declared_elements
 * An array's elements: [0]="a" [1]="b" for declare, 0 "a" 1 "b" for ${a[@]@K}.
 */
static void declared_elements(Wbuf* restrict out, Var* restrict v, bool pairs)
{
    const char* open = pairs ? "" : "[";
    const char* close = pairs ? " " : "]=";
    if (v->type == V_ARRAY) {
        Array* a = v->val.a;
        for (size_t i = 0; i < a->count; ++i) {
            char index[48];
            int n = snprintf(index, sizeof(index), "%s%s%lld%s", i ? " " : "", open, (long long)a->idx[i], close);
            wb_push_n(out, index, (size_t)n, M_QUOTED);
            declared_value(out, a->vals[i].value);
        }
        return;
    }
    Assoc* m = v->val.m; // each one with a blank after it, like bash
    for (size_t i = 0; i < m->count; ++i) {
        wb_push_n(out, open, strlen(open), M_QUOTED);
        declared_key(out, m->keys[i].value);
        wb_push_n(out, close, strlen(close), M_QUOTED);
        declared_value(out, m->vals[i].value);
        wb_push(out, ' ', M_QUOTED);
    }
}

Str word_declaration(Str name, Var* restrict v, Shell* restrict shell, Arena* restrict scratch)
{
    Wbuf out;
    wb_init(&out, scratch, 64);
    char flags[16];
    if (!declared_flags(shell, name, v, flags)) {
        memcpy(flags, "-", 2);
    }
    wb_push_n(&out, "declare -", 9, M_QUOTED);
    wb_push_n(&out, flags, strlen(flags), M_QUOTED);
    wb_push(&out, ' ', M_QUOTED);
    wb_push_n(&out, name.value, word_str_len(name), M_QUOTED);
    const char* env = v && v->type != V_EMPTY ? NULL : vars_env_get(shell->vars, name);
    if (v && ((v->type == V_ARRAY && v->val.a->count) || v->type == V_ASSOC)) { // an empty array is declare -a NAME
        wb_push_n(&out, "=(", 2, M_QUOTED);
        declared_elements(&out, v, false);
        wb_push(&out, ')', M_QUOTED);
    }
    else if ((v && v->type == V_STR) || env) {
        wb_push(&out, '=', M_QUOTED);
        declared_value(&out, env ? env : v->val.s.value);
    }
    return wb_to_str(&out, scratch);
}

/* transform_value
 * ${x@U} and the others that change one value.
 */
[[nodiscard]]
static Str transform_value(Wctx* restrict ctx, Str value, char form)
{
    Wbuf w;
    wb_init(&w, ctx->scratch, value.length * 2);
    switch (form) {
    case 'U':
    case 'u':
    case 'L': {
        Transform t = {.op = form == 'L' ? ',' : '^', .doubled = form != 'u', .pattern = "", .utf8 = locale_utf8(ctx->sh)};
        return change_case(value, &t, ctx->scratch);
    }
    case 'E': { // like $'...': a ' in it doesn't end it
        size_t len = word_str_len(value);
        char* text = arena_malloc(ctx->scratch, len * 2 + 4, char);
        size_t n = 0;
        text[n++] = '\'';
        for (size_t i = 0; i < len; ++i) {
            if (value.value[i] == '\'' || (value.value[i] == '\\' && i + 1 == len)) {
                text[n++] = '\\';
            }
            text[n++] = value.value[i];
            if (value.value[i] == '\\' && i + 1 < len) {
                text[n++] = value.value[++i];
            }
        }
        text[n++] = '\'';
        (void)expand_ansi_quote(&w, text, n, 0);
        return wb_to_str(&w, ctx->scratch);
    }
    case 'P':
        return ps1_expand(word_str_dup_n(value.value, word_str_len(value), ctx->scratch), ctx->sh, ctx->scratch);
    default: // Q, and K and k for a value that isn't an array's
        quote_value(&w, value);
        return wb_to_str(&w, ctx->scratch);
    }
}

/* expand_transform
 * ${x@form}. bash: Q quoted, E escapes like $' ', P as a prompt, A the declaration, K and k the keys and values,
 * a the attributes, U u L the case.
 */
static void expand_transform(Wctx* restrict ctx, Wbuf* restrict out, Param_Ref* restrict ref, char form, bool in_dq,
                             size_t dq_marker)
{
    Shell* sh = ctx->sh;
    bool params = !word_is_name_start(ref->name[0]);
    Str name = word_str_dup_n(ref->name, ref->name_len, ctx->scratch);
    name = params ? name : vars_resolve(sh->vars, name);
    Var* var = params ? NULL : vars_slot(sh->vars, name);
    bool array = var && (var->type == V_ARRAY || var->type == V_ASSOC);
    Wbuf w;
    wb_init(&w, ctx->scratch, 64);

    if (form == 'a' && !params) {
        char flags[16];
        size_t n = declared_flags(sh, name, var, flags);
        Str text = word_str_dup_n(flags, n, ctx->scratch);
        if (!ref->list) {
            push_value(out, text, in_dq);
            return;
        }
        Str* list = arena_malloc(ctx->scratch, ref->count + 1, Str);
        for (size_t i = 0; i < ref->count; ++i) {
            list[i] = text;
        }
        push_param_list(ctx, out, list, ref->count, ref->which, in_dq, dq_marker);
        return;
    }
    if (ref->list && array && (form == 'A' || form == 'K')) {
        if (form == 'K') {
            declared_elements(&w, var, true);
        }
        push_value(out, form == 'A' ? word_declaration(name, var, sh, ctx->scratch) : wb_to_str(&w, ctx->scratch), in_dq);
        return;
    }
    if (ref->list && array && form == 'k') { // the keys and values, each one a field
        Str* list = arena_malloc(ctx->scratch, ref->count * 2 + 1, Str);
        for (size_t i = 0; i < ref->count; ++i) {
            list[2 * i] = ref->keys ? ref->keys[i] : word_str_num((long long)ref->idx[i], ctx->scratch);
            list[2 * i + 1] = ref->values[i];
        }
        push_param_list(ctx, out, list, ref->count * 2, ref->which, in_dq, dq_marker);
        return;
    }
    if (form == 'A') {
        Str value = Str_Lit("");
        bool set = !ref->list && ref_get(ctx, ref, &value, true);
        if (ctx->failed) {
            return;
        }
        if (params && ref->list) { // "$@": set -- 'a' 'b'
            wb_push_n(&w, "set --", 6, M_QUOTED);
            for (size_t i = 0; i < ref->count; ++i) {
                wb_push(&w, ' ', M_QUOTED);
                quote_value(&w, ref->values[i]);
            }
        }
        else if (!params && (set || array)) {
            char flags[16];
            if (declared_flags(sh, name, var, flags)) {
                wb_push_n(&w, "declare -", 9, M_QUOTED);
                wb_push_n(&w, flags, strlen(flags), M_QUOTED);
                wb_push(&w, ' ', M_QUOTED);
            }
            wb_push_n(&w, name.value, word_str_len(name), M_QUOTED);
            if (set) {
                wb_push(&w, '=', M_QUOTED);
                quote_value(&w, value);
            }
        }
        push_value(out, wb_to_str(&w, ctx->scratch), in_dq);
        return;
    }

    if (ref->list) {
        Str* list = arena_malloc(ctx->scratch, ref->count + 1, Str);
        for (size_t i = 0; i < ref->count; ++i) {
            list[i] = form == 'a' ? Str_Lit("") : transform_value(ctx, ref->values[i], form);
            ref_list_load(ctx, ref); // P runs commands, they can change it
            if (i >= ref->count) {
                break;
            }
        }
        push_param_list(ctx, out, list, ref->count, ref->which, in_dq, dq_marker);
        return;
    }
    Str value;
    if (ref_get(ctx, ref, &value, true) && form != 'a') {
        push_value(out, transform_value(ctx, value, form), in_dq);
    }
}

/* push_names
 * ${!prefix*} and ${!prefix@}: the names of the variables that start with prefix.
 */
static void push_names(Wctx* restrict ctx, Wbuf* restrict out, const char* restrict prefix, size_t n, char which,
                       bool in_dq, size_t dq_marker)
{
    Vars* vars = ctx->sh->vars;
    size_t capacity = vars->count + 1;
    for (char** e = environ; *e; ++e) {
        ++capacity;
    }
    Str* names = arena_malloc(ctx->scratch, capacity, Str);
    size_t count = 0;
    for (size_t i = 0; i < vars->capacity; ++i) {
        Var_Entry* entry = vars->slots[i];
        if (entry && entry->var.type != V_EMPTY && !strncmp(entry->name.value, prefix, n)) {
            names[count++] = entry->name;
        }
    }
    for (char** e = environ; *e; ++e) {
        size_t len = strcspn(*e, "=");
        if (len < n || memcmp(*e, prefix, n) || (*e)[strspn(*e, "abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789_")] != '=') {
            continue;
        }
        Str name = word_str_dup_n(*e, len, ctx->scratch);
        if (!vars_get(vars, name) && vars_env_get(vars, name)) {
            names[count++] = name;
        }
    }
    if (count) {
        qsort(names, count, sizeof(Str), names_compare);
    }
    push_param_list(ctx, out, names, count, which, in_dq, dq_marker);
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
    bool bang = false;
    size_t p = 0;
    if (b[0] == '#' && n > 1) { // ${#X}, but ${#} is $#
        length = true;
        p = 1;
    }
    else if (b[0] == '!' && n > 1) { // ${!name} indirection, ${!a[@]} the indices
        bang = true;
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

    Param_Ref ref = {.name = b + name_start, .name_len = p - name_start};
    if (ref.name_len == 1 && (ref.name[0] == '@' || ref.name[0] == '*')) {
        ref.list = true;
        ref.which = ref.name[0];
        ref_list_load(ctx, &ref);
    }
    else if (word_is_name_start(ref.name[0]) && p < n && b[p] == '[') { // ${a[...]}
        size_t close = p + 1;
        int depth = 0;
        for (; close < n; ++close) {
            if (b[close] == '[') {
                ++depth;
            }
            else if (b[close] == ']' && !depth--) {
                break;
            }
            else {
                close = brace_skip_quote(b, n, close);
            }
        }
        if (close >= n) {
            bad_substitution(ctx, b, n);
            return;
        }
        const char* sub = b + p + 1;
        size_t sub_len = close - p - 1;
        p = close + 1;
        if (sub_len == 1 && (sub[0] == '@' || sub[0] == '*')) { // ${a[@]}: the values, ${!a[@]} the indices or keys
            ref.list = true;
            ref.which = sub[0];
            ref_list_load(ctx, &ref);
        }
        else if (vars_assoc_get(ctx->sh->vars, (Str){.value = (char*)ref.name, .length = ref.name_len + 1})) {
            // ${m[key]}: the key is expanded like a word in double quotes, not evaluated
            Wbuf kb;
            wb_init(&kb, ctx->scratch, sub_len + 1);
            expand_text(ctx, &kb, sub, sub_len, false, true);
            if (ctx->failed) {
                return;
            }
            ref.has_key = true;
            ref.key = wb_to_str(&kb, ctx->scratch);
        }
        else {
            ref.has_sub = true;
            if (!arith_text(ctx, sub, sub_len, &ref.sub)) {
                return;
            }
        }
    }

    if (bang) {
        if (ref.list && ref.keys) { // ${!m[@]}: the keys
            if (p != n) {
                bad_substitution(ctx, b, n);
                return;
            }
            push_param_list(ctx, out, ref.keys, ref.count, ref.which, in_dq, dq_marker);
            return;
        }
        if (ref.list && ref.idx) { // ${!a[@]}: the indices
            if (p != n) {
                bad_substitution(ctx, b, n);
                return;
            }
            Str* keys = arena_malloc(ctx->scratch, ref.count + 1, Str);
            for (size_t i = 0; i < ref.count; ++i) {
                keys[i] = word_str_num((long long)ref.idx[i], ctx->scratch);
            }
            push_param_list(ctx, out, keys, ref.count, ref.which, in_dq, dq_marker);
            return;
        }
        if (p + 1 == n && (b[p] == '*' || b[p] == '@') && word_is_name_start(ref.name[0]) && !ref.list) {
            push_names(ctx, out, ref.name, ref.name_len, b[p], in_dq, dq_marker);
            return;
        }
        Str name = {.value = (char*)ref.name, .length = ref.name_len + 1};
        Var* slot = ref.list || ref.has_sub || p != n ? NULL : vars_slot(ctx->sh->vars, name);
        if (slot && slot->attrs.nameref && slot->type == V_STR) { // ${!ref}: the name it refers to
            push_value(out, slot->val.s, in_dq);
            return;
        }
        // ${!name}: the variable whose name is name's value, then the rest of the expansion on it
        Str target;
        if (ref.list || !ref_get(ctx, &ref, &target, true) || !word_str_len(target)) {
            if (!ctx->failed) {
                tty_fprintln(stderr, "ncsh: %.*s: invalid indirect expansion", (int)ref.name_len, ref.name);
                ctx->failed = true;
            }
            return;
        }
        if (++ctx->depth > 16) {
            bad_substitution(ctx, b, n);
            return;
        }
        size_t tlen = word_str_len(target);
        char* text = arena_malloc(ctx->scratch, tlen + (n - p) + 1, char);
        memcpy(text, target.value, tlen);
        memcpy(text + tlen, b + p, n - p);
        expand_brace(ctx, out, text, tlen + (n - p), in_dq, dq_marker);
        --ctx->depth;
        return;
    }

    if (length) {
        if (p != n) {
            bad_substitution(ctx, b, n);
            return;
        }
        if (ref.list) {
            push_value(out, word_str_num((long long)ref.count, ctx->scratch), in_dq);
            return;
        }
        Str value;
        (void)ref_get(ctx, &ref, &value, true);
        push_value(out, word_str_num((long long)char_count(value, locale_utf8(ctx->sh)), ctx->scratch), in_dq);
        return;
    }

    if (p == n) { // ${X}
        if (ref.list) {
            push_param_list(ctx, out, ref.values, ref.count, ref.which, in_dq, dq_marker);
            return;
        }
        Str value;
        (void)ref_get(ctx, &ref, &value, true);
        push_value(out, value, in_dq);
        return;
    }

    bool colon = b[p] == ':';
    if (colon) {
        ++p;
        if (p >= n || (b[p] != '-' && b[p] != '=' && b[p] != '?' && b[p] != '+')) {
            substring(ctx, out, &ref, b, p, n, in_dq, dq_marker);
            return;
        }
    }
    char op = b[p++];

    if (op == '@' && !colon && p + 1 == n && strchr("QEPAaKkUuL", b[p])) {
        expand_transform(ctx, out, &ref, b[p], in_dq, dq_marker);
        return;
    }

    if (op == '#' || op == '%' || op == '/' || op == '^' || op == ',') {
        Transform t = {.op = op, .pattern = "", .utf8 = locale_utf8(ctx->sh),
                       .flags = glob_flags(ctx->sh, false, op == '/'),
                       .ampersand = ctx->sh->shopt[SHOPT_PATSUB_REPLACEMENT]};
        if (op != '/' && p < n && b[p] == op) {
            t.doubled = true;
            ++p;
        }
        Str value = Str_Lit("");
        if (!ref.list) {
            ref_get_copy(ctx, &ref, &value);
            if (ctx->failed) {
                return;
            }
        }
        size_t pattern_end = n;
        Wbuf r;
        if (op == '/') {
            t.mode = SUB_FIRST;
            if (p < n && (b[p] == '/' || b[p] == '#' || b[p] == '%')) {
                t.mode = b[p] == '/' ? SUB_ALL : (b[p] == '#' ? SUB_PREFIX : SUB_SUFFIX);
                ++p;
            }
            pattern_end = find_unquoted(b, n, p, '/');
            wb_init(&r, ctx->scratch, 16);
            if (pattern_end < n) {
                // expanded like outside of quotes even in "${X/p/r}": quoting & keeps it from being the match
                expand_text(ctx, &r, b + pattern_end + 1, n - pattern_end - 1, false, true);
            }
            t.replacement = &r;
        }
        // a pattern even in "${X#p}": only quotes inside it make characters match themselves
        Wbuf w;
        wb_init(&w, ctx->scratch, pattern_end - p + 1);
        expand_text(ctx, &w, b + p, pattern_end - p, false, true);
        if (ctx->failed) {
            return;
        }
        t.pattern = wb_to_pattern(&w, 0, w.len, ctx->scratch);

        if (ref.list) {
            ref_list_load(ctx, &ref);
            Str* list = arena_malloc(ctx->scratch, ref.count + 1, Str);
            for (size_t i = 0; i < ref.count; ++i) {
                list[i] = transform_apply(ref.values[i], &t, ctx->scratch);
            }
            push_param_list(ctx, out, list, ref.count, ref.which, in_dq, dq_marker);
            return;
        }
        push_value(out, transform_apply(value, &t, ctx->scratch), in_dq);
        return;
    }

    if (op != '-' && op != '=' && op != '?' && op != '+') {
        bad_substitution(ctx, b, n);
        return;
    }

    Str value;
    bool set;
    if (ref.list) {
        set = ref.count > 0;
        value = list_joined(ctx, &ref);
    }
    else {
        set = ref_get(ctx, &ref, &value, false);
    }
    bool use_word = !set || (colon && !word_str_len(value)); // for - = ?, the opposite for +

    const char* word = b + p;
    size_t word_len = n - p;
    Wbuf w;
    wb_init(&w, ctx->scratch, word_len + 1);
    const char* name = ref.name;
    size_t name_len = ref.name_len;

    switch (op) {
    case '-':
    case '+': {
        if (op == '+' ? use_word : !use_word) {
            if (op == '-') {
                if (ref.list) {
                    push_param_list(ctx, out, ref.values, ref.count, ref.which, in_dq, dq_marker);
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
        if (!word_is_name_start(name[0]) || ref.list) {
            tty_fprintln(stderr, "ncsh: $%.*s: cannot assign in this way", (int)name_len, name);
            ctx->failed = true;
            return;
        }
        expand_text(ctx, &w, word, word_len, in_dq, true);
        Str assigned = wb_to_str(&w, ctx->scratch);
        Str key = {.value = (char*)name, .length = name_len + 1};
        if (!word_attributes(key, &assigned, ctx->sh, ctx->scratch)) {
            ctx->failed = true;
            return;
        }
        if (ref.has_key) {
            Assoc* m = vars_assoc(ctx->sh, key, false);
            if (m) {
                assoc_set(m, ref.key, assigned);
            }
        }
        else if (ref.has_sub) {
            Array* a = vars_array(ctx->sh, key, false);
            if (a) {
                array_set(a, ref.sub, assigned);
            }
        }
        else {
            vars_set_str(ctx->sh, key, assigned);
        }
        push_value(out, assigned, in_dq);
        return;
    }
    default: { // ?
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
    }
}

[[nodiscard]]
static int word_hex_value(char c)
{
    if (c >= '0' && c <= '9') {
        return c - '0';
    }
    if (c >= 'a' && c <= 'f') {
        return c - 'a' + 10;
    }
    if (c >= 'A' && c <= 'F') {
        return c - 'A' + 10;
    }
    return -1;
}

static void push_utf8(Wbuf* restrict out, uint32_t cp)
{
    if (cp < 0x80) {
        wb_push(out, (char)cp, M_QUOTED);
    }
    else if (cp < 0x800) {
        wb_push(out, (char)(0xC0 | (cp >> 6)), M_QUOTED);
        wb_push(out, (char)(0x80 | (cp & 0x3F)), M_QUOTED);
    }
    else if (cp < 0x10000) {
        wb_push(out, (char)(0xE0 | (cp >> 12)), M_QUOTED);
        wb_push(out, (char)(0x80 | ((cp >> 6) & 0x3F)), M_QUOTED);
        wb_push(out, (char)(0x80 | (cp & 0x3F)), M_QUOTED);
    }
    else if (cp < 0x110000) {
        wb_push(out, (char)(0xF0 | (cp >> 18)), M_QUOTED);
        wb_push(out, (char)(0x80 | ((cp >> 12) & 0x3F)), M_QUOTED);
        wb_push(out, (char)(0x80 | ((cp >> 6) & 0x3F)), M_QUOTED);
        wb_push(out, (char)(0x80 | (cp & 0x3F)), M_QUOTED);
    }
}

/* expand_ansi_quote
 * $'...' (bash): w[i] is the '. Backslash escapes like C: \n \t \xHH \nnn \uHHHH \cX ...
 * A NUL ends the string, like bash. Returns: index after the closing '.
 */
[[nodiscard]]
static size_t expand_ansi_quote(Wbuf* restrict out, const char* restrict w, size_t len, size_t i)
{
    size_t close = scan_ansi_quote_end(w, len, i);
    size_t end = close < len ? close : len;
    bool nul = false;
    wb_push(out, 0, M_EMPTY);
    for (size_t j = i + 1; j < end; ++j) {
        if (w[j] != '\\' || j + 1 >= end) {
            if (!nul) {
                wb_push(out, w[j], M_QUOTED);
            }
            continue;
        }
        char c = w[++j];
        uint32_t v = 0;
        bool code_point = false;
        switch (c) {
        case 'a': v = '\a'; break;
        case 'b': v = '\b'; break;
        case 'e':
        case 'E': v = 0x1b; break;
        case 'f': v = '\f'; break;
        case 'n': v = '\n'; break;
        case 'r': v = '\r'; break;
        case 't': v = '\t'; break;
        case 'v': v = '\v'; break;
        case '\\':
        case '\'':
        case '"':
        case '?': v = (uint32_t)c; break;
        case 'c':
            if (j + 1 < end) {
                char x = w[++j];
                v = x == '?' ? 0x7f : ((uint32_t)toupper((unsigned char)x) & 0x1f);
                break;
            }
            v = '\\';
            --j;
            break;
        case 'x':
        case 'u':
        case 'U': {
            int max = c == 'x' ? 2 : (c == 'u' ? 4 : 8);
            int digits = 0;
            int h;
            while (digits < max && j + 1 < end && (h = word_hex_value(w[j + 1])) >= 0) {
                v = v * 16 + (uint32_t)h;
                ++j;
                ++digits;
            }
            if (!digits) { // not an escape: kept as it is
                if (!nul) {
                    wb_push(out, '\\', M_QUOTED);
                    wb_push(out, c, M_QUOTED);
                }
                continue;
            }
            code_point = c != 'x';
            break;
        }
        default:
            if (c >= '0' && c <= '7') {
                v = (uint32_t)(c - '0');
                for (int k = 0; k < 2 && j + 1 < end && w[j + 1] >= '0' && w[j + 1] <= '7'; ++k) {
                    v = v * 8 + (uint32_t)(w[++j] - '0');
                }
                v &= 0xFF;
                break;
            }
            if (!nul) {
                wb_push(out, '\\', M_QUOTED);
                wb_push(out, c, M_QUOTED);
            }
            continue;
        }
        if (!v) {
            nul = true;
        }
        if (nul) {
            continue;
        }
        if (code_point) {
            push_utf8(out, v);
        }
        else {
            wb_push(out, (char)v, M_QUOTED);
        }
    }
    return close + 1;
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
    if (c == '\'' && !in_dq) {
        return expand_ansi_quote(out, w, len, j);
    }

    if (c == '(') {
        size_t arithmetic = scan_arithmetic_end(w, len, j);
        if (arithmetic < len) { // $(( expr ))
            arith_substitute(ctx, out, w + j + 2, arithmetic - j - 3, in_dq);
            return arithmetic + 1;
        }
        size_t end = scan_command_end(w, len, j);
        command_substitute(ctx, out, w + j + 1, end - j - 1, in_dq);
        return end + 1;
    }

    if (c == '{') {
        size_t close = scan_brace_end(w, len, j);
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
        (void)param_get_strict(ctx, w + j, k - j, &value);
        push_value(out, value, in_dq);
        return k;
    }

    if (c == '@' || c == '*') {
        push_params(ctx, out, c, in_dq, dq_marker);
        return j + 1;
    }

    if (word_is_digit(c) || word_is_special_param(c)) {
        Str value;
        (void)param_get_strict(ctx, w + j, 1, &value);
        push_value(out, value, in_dq);
        return j + 1;
    }

    wb_push(out, '$', in_dq ? M_QUOTED : M_LIT); // a $ that doesn't start an expansion is just a $
    return j;
}

/* expand_tilde
 * ~ or ~user at w[start], up to the first / (or : in an assignment).
 * Returns: index after the tilde prefix (0 when it isn't one).
 */
[[nodiscard]]
static size_t expand_tilde(Wctx* restrict ctx, Wbuf* restrict out, const char* restrict w, size_t len, size_t start,
                           bool in_assignment)
{
    size_t end = start + 1;
    if (end < len && (w[end] == '+' || w[end] == '-')) { // ~+ ~- ~+1 ~-1
        ++end;
    }
    while (end < len && w[end] != '/' && !(in_assignment && w[end] == ':')) {
        if (!word_is_name_char(w[end]) && w[end] != '.' && w[end] != '-') {
            return 0; // quoted or expanded characters in the prefix: not a tilde prefix
        }
        ++end;
    }

    const char* home = NULL;
    if (end == start + 1) {
        home = getenv("HOME");
        if (!home) {
            struct passwd* pw = getpwuid(getuid());
            home = pw ? pw->pw_dir : NULL;
        }
    }
    else if (end == start + 2 && (w[start + 1] == '+' || w[start + 1] == '-')) {
        home = getenv(w[start + 1] == '+' ? "PWD" : "OLDPWD");
    }
    else if (strspn(w + start + 1, "+-0123456789") >= end - start - 1) { // ~1: in the stack of pushd
        home = dirs_find(ctx->sh, word_str_dup_n(w + start + 1, end - start - 1, ctx->scratch).value, ctx->scratch);
    }
    else {
        Str user = word_str_dup_n(w + start + 1, end - start - 1, ctx->scratch);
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

    // in an assignment's value a ~ after each unquoted : is expanded too (PATH=~/bin:~/.local/bin). So is one after the
    // = in a word like an assignment (echo X=~/a), like bash.
    bool assignment = false;
    size_t assign_eq = SIZE_MAX;
    if (tilde && !in_dq) {
        if (ctx->assign_value) {
            ctx->assign_value = false; // only the value itself, not words inside it like ${X:-word}
            assignment = true;
        }
        else if (len && word_is_name_start(w[0])) {
            size_t k = 1;
            while (k < len && word_is_name_char(w[k])) {
                ++k;
            }
            if (k < len && w[k] == '=') {
                assign_eq = k;
            }
        }
    }

    if (tilde && !in_dq && len && w[0] == '~') {
        i = expand_tilde(ctx, out, w, len, 0, assignment);
        if (!i) {
            wb_push(out, '~', M_LIT);
            i = 1;
        }
    }

    while (i < len && !ctx->failed) {
        char c = w[i];

        if (c == '\'' && !dq) {
            wb_push(out, 0, M_EMPTY);
            size_t close = scan_single_quote_end(w, len, i);
            wb_push_n(out, w + i + 1, (close < len ? close : len) - i - 1, M_QUOTED);
            i = close + 1;
            continue;
        }

        if (c == '"') {
            if (ctx->heredoc) {
                wb_push(out, '"', M_QUOTED);
                ++i;
                continue;
            }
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
            if (dq && next != '$' && next != '`' && (next != '"' || ctx->heredoc) && next != '\\') {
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

        if ((c == '<' || c == '>') && !dq && i + 1 < len && w[i + 1] == '(') { // <(cmd), >(cmd)
            size_t end = scan_command_end(w, len, i + 1);
#ifdef NCSH_FUZZ_NO_EXEC
            push_value(out, Str_Lit("/dev/null"), true); // fuzzers never run their input
#else
            Str cmd = word_str_dup_n(w + i + 2, end - i - 2, ctx->scratch);
            push_value(out, interpreter_process_substitution(ctx->sh, cmd, c == '>', ctx->scratch), true);
#endif /* NCSH_FUZZ_NO_EXEC */
            i = end + 1;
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
        if (i - 1 == assign_eq) {
            assignment = true;
        }
        if (!dq && assignment && (c == ':' || i - 1 == assign_eq) && i < len && w[i] == '~') {
            size_t end = expand_tilde(ctx, out, w, len, i, true);
            if (end) {
                i = end;
            }
        }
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

/* field_end
 * A field from b[start, end): glob it when it has unquoted pattern characters, add the result to out.
 */
static void field_end(Wctx* restrict ctx, Wbuf* restrict b, size_t start, size_t end, bool split,
                      Fields* restrict out)
{
    Shell* sh = ctx->sh;
    Arena* scratch = ctx->scratch;
    bool pattern = false;
    if (split) {
        for (size_t i = start; i < end && !pattern; ++i) {
            if (b->m[i] != M_LIT && b->m[i] != M_EXP) {
                continue;
            }
            if (b->c[i] == '*' || b->c[i] == '?') {
                pattern = true;
            }
            else if (sh->shopt[SHOPT_EXTGLOB] && strchr("@+!", b->c[i]) && i + 1 < end && b->c[i + 1] == '(' &&
                     b->m[i + 1] <= M_EXP && b->m[i + 1] != M_QUOTED) {
                pattern = true;
            }
            else if (b->c[i] == '[') {
                // a bracket expression needs its ]: [ alone (the test command) isn't a pattern, and isn't globbed
                size_t k = i + 1;
                if (k < end && (b->c[k] == '!' || b->c[k] == '^')) {
                    ++k;
                }
                if (k < end && b->c[k] == ']') {
                    ++k; // a ] right after [ is part of the set
                }
                for (; k < end && !pattern; ++k) {
                    pattern = b->c[k] == ']' && b->m[k] <= M_EXP;
                }
            }
        }
    }

    if (pattern) {
        (void)locale_utf8(sh);
        char* p = wb_to_pattern(b, start, end, scratch);
        Str* files;
        size_t count = glob_expand(p, sh, scratch, &files);
        for (size_t i = 0; i < count; ++i) {
            fields_push(out, files[i], scratch);
        }
        if (count || (sh->shopt[SHOPT_NULLGLOB] && !sh->shopt[SHOPT_FAILGLOB])) {
            return;
        }
    }

    char* v = arena_malloc(scratch, end - start + 1, char);
    size_t n = 0;
    for (size_t i = start; i < end; ++i) {
        if (b->m[i] <= M_EXP) {
            v[n++] = b->c[i];
        }
    }
    v[n] = 0;
    if (pattern && sh->shopt[SHOPT_FAILGLOB]) {
        if (!ctx->failed) {
            tty_fprintln(stderr, "ncsh: no match: %s", v);
        }
        ctx->failed = true;
        sh->line_discarded = true;
        return;
    }
    fields_push(out, (Str){.value = v, .length = n + 1}, scratch);
}

/* fields_split
 * The second pass: split the buffer into fields on IFS (only characters from unquoted expansions) and glob them.
 */
static void fields_split(Wctx* restrict ctx, Wbuf* restrict b, bool split, Fields* restrict out)
{
    Str ifs = split ? ifs_get(ctx->sh) : Str_Lit("");
    bool glob_ok = split && !ctx->sh->opt.noglob; // set -f: fields aren't globbed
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
                field_end(ctx, b, start, i, glob_ok, out);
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
                    field_end(ctx, b, start, i, glob_ok, out);
                    ws_ended = true;
                }
            }
            else {
                if (exists || !ws_ended) {
                    field_end(ctx, b, start, i, glob_ok, out); // a: :b has an empty field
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
        field_end(ctx, b, start, b->len, glob_ok, out);
    }
}

bool word_expand(Str word, enum Word_Flags flags, Shell* restrict shell, Arena* restrict scratch, Fields* restrict out)
{
    assert(shell); assert(scratch); assert(out);
    if (!word.value || !word.length) {
        return true;
    }

    Wctx ctx = {.sh = shell, .scratch = scratch, .assign_value = flags & WF_ASSIGNMENT};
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
    if (ctx.failed) {
        shell->status = EXIT_FAILURE;
    }
    return !ctx.failed;
}

bool word_arith(Str expr, Shell* restrict shell, Arena* restrict scratch, int64_t* restrict out)
{
    assert(shell); assert(scratch); assert(out);
    Wctx ctx = {.sh = shell, .scratch = scratch};
    if (!arith_text(&ctx, expr.value ? expr.value : "", word_str_len(expr), out)) {
        shell->status = ctx.status ? ctx.status : EXIT_FAILURE;
        return false;
    }
    return true;
}

Str* word_expand_heredoc(Str body, Shell* restrict shell, Arena* restrict scratch)
{
    assert(shell); assert(scratch);
    Wctx ctx = {.sh = shell, .scratch = scratch, .heredoc = true};
    Wbuf b;
    wb_init(&b, scratch, body.length * 2);
    expand_text(&ctx, &b, body.value, word_str_len(body), true, false);
    if (ctx.failed) {
        shell->status = ctx.status ? ctx.status : EXIT_FAILURE;
        return NULL;
    }
    Str* s = arena_malloc(scratch, 1, Str);
    *s = wb_to_str(&b, scratch);
    return s;
}

Str* word_expand_pattern(Str word, Shell* restrict shell, Arena* restrict scratch)
{
    assert(shell); assert(scratch);
    Wctx ctx = {.sh = shell, .scratch = scratch};
    Wbuf b;
    wb_init(&b, scratch, word.length * 2);
    expand_text(&ctx, &b, word.value ? word.value : "", word_str_len(word), false, true);
    if (ctx.failed) {
        shell->status = ctx.status ? ctx.status : EXIT_FAILURE;
        return NULL;
    }
    (void)locale_utf8(shell); // for the fnmatch that uses it
    char* pattern = wb_to_pattern(&b, 0, b.len, scratch);
    Str* s = arena_malloc(scratch, 1, Str);
    *s = (Str){.value = pattern, .length = strlen(pattern) + 1};
    return s;
}

Str* word_expand_regex(Str word, Shell* restrict shell, Arena* restrict scratch)
{
    assert(shell); assert(scratch);
    Wctx ctx = {.sh = shell, .scratch = scratch};
    Wbuf b;
    wb_init(&b, scratch, word.length * 2);
    expand_text(&ctx, &b, word.value ? word.value : "", word_str_len(word), false, true);
    if (ctx.failed) {
        shell->status = ctx.status ? ctx.status : EXIT_FAILURE;
        return NULL;
    }
    (void)locale_utf8(shell); // for regcomp and regexec
    char* regex = wb_to_regex(&b, scratch);
    Str* s = arena_malloc(scratch, 1, Str);
    *s = (Str){.value = regex, .length = strlen(regex) + 1};
    return s;
}

bool word_is_utf8(Shell* restrict shell)
{
    return locale_utf8(shell);
}

bool word_attributes(Str name, Str* restrict value, Shell* restrict shell, Arena* restrict scratch)
{
    Var* var = vars_slot(shell->vars, vars_resolve(shell->vars, name));
    if (!var || (!var->attrs.integer && !var->attrs.lower && !var->attrs.upper)) {
        return true;
    }
    if (var->attrs.integer) {
        int64_t v;
        if (!arith_eval(value->value, word_str_len(*value), shell, scratch, &v)) {
            return false;
        }
        *value = word_str_num((long long)v, scratch);
    }
    if (var->attrs.lower || var->attrs.upper) {
        Transform t = {.op = var->attrs.upper ? '^' : ',', .doubled = true, .pattern = "", .utf8 = locale_utf8(shell)};
        *value = change_case(*value, &t, scratch);
    }
    return true;
}

Str* word_expand_str(Str word, enum Word_Flags flags, Shell* restrict shell, Arena* restrict scratch)
{
    Fields fields = {0};
    if (!word_expand(word, flags | WF_NO_SPLIT, shell, scratch, &fields) || !fields.count) {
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

/* Brace expansion
 * {a,b} and {1..5}, on the raw word before any other expansion, like bash. Quoted and escaped braces, and braces in
 * ${ }, $( ) and ` `, don't count. Each resulting word is then expanded on its own.
 */

#define BRACE_MAX_WORDS 100000

typedef struct {
    Str* v;
    size_t count;
    size_t cap;
    Arena* a;
} Brace_Words;

static void brace_push(Brace_Words* restrict out, const char* restrict s, size_t n)
{
    if (out->count >= BRACE_MAX_WORDS) {
        return;
    }
    if (out->count + 1 >= out->cap) {
        size_t capacity = out->cap ? out->cap * 2 : 8;
        Str* v = arena_malloc(out->a, capacity, Str);
        if (out->count) {
            memcpy(v, out->v, out->count * sizeof(Str));
        }
        out->v = v;
        out->cap = capacity;
    }
    out->v[out->count++] = word_str_dup_n(s, n, out->a);
}

/* brace_skip
 * At w[i]: when it starts a quote or an expansion braces don't count in, the index of its last character.
 */
[[nodiscard]]
static size_t brace_skip(const char* restrict w, size_t len, size_t i)
{
    char c = w[i];
    if (c == '\\') {
        return i + 1 < len ? i + 1 : i;
    }
    if (c == '\'') {
        return scan_single_quote_end(w, len, i);
    }
    if (c == '"') {
        return scan_double_quote_end(w, len, i);
    }
    if (c == '`') {
        for (++i; i < len && w[i] != '`'; ++i) {
            if (w[i] == '\\') {
                ++i;
            }
        }
        return i;
    }
    if (c == '$' && i + 1 < len) {
        if (w[i + 1] == '{') {
            return scan_brace_end(w, len, i + 1);
        }
        if (w[i + 1] == '(') {
            return scan_substitution_end(w, len, i + 1);
        }
        if (w[i + 1] == '\'') {
            return scan_ansi_quote_end(w, len, i + 1);
        }
    }
    return i;
}

[[nodiscard]]
static bool brace_integer(const char* restrict s, size_t n, long long* restrict out, size_t* restrict width)
{
    size_t i = 0;
    bool negative = false;
    if (i < n && (s[i] == '-' || s[i] == '+')) {
        negative = s[i] == '-';
        ++i;
    }
    if (i >= n || n - i > 18) {
        return false;
    }
    long long v = 0;
    for (size_t k = i; k < n; ++k) {
        if (s[k] < '0' || s[k] > '9') {
            return false;
        }
        v = v * 10 + (s[k] - '0');
    }
    *out = negative ? -v : v;
    // a leading zero pads every number to the same width: {05..10}
    bool padded = n - i > 1 && s[i] == '0';
    *width = padded ? n : 0;
    return true;
}

static void brace_expand_text(const char* restrict w, size_t len, Brace_Words* restrict out, int depth);

/* brace_sequence
 * {X..Y} and {X..Y..INCR} for numbers or single letters. Returns: false when body isn't a sequence.
 */
[[nodiscard]]
static bool brace_sequence(const char* restrict pre, size_t pre_len, const char* restrict body, size_t n,
                           const char* restrict post, size_t post_len, Brace_Words* restrict out, int depth)
{
    const char* dots = NULL;
    for (size_t i = 0; i + 1 < n; ++i) {
        if (body[i] == '.' && body[i + 1] == '.') {
            dots = body + i;
            break;
        }
    }
    if (!dots) {
        return false;
    }
    const char* x = body;
    size_t x_len = (size_t)(dots - body);
    const char* y = dots + 2;
    size_t y_len = n - x_len - 2;
    const char* z = NULL;
    size_t z_len = 0;
    for (size_t i = 0; i + 1 < y_len; ++i) {
        if (y[i] == '.' && y[i + 1] == '.') {
            z = y + i + 2;
            z_len = y_len - i - 2;
            y_len = i;
            break;
        }
    }

    long long incr = 1;
    size_t ignored;
    if (z) {
        if (!brace_integer(z, z_len, &incr, &ignored)) {
            return false;
        }
        if (!incr) {
            incr = 1; // {1..5..0} is {1..5}, like bash
        }
    }
    if (incr < 0) {
        incr = -incr;
    }

    long long a, b;
    size_t wa, wb;
    bool letters = false;
    if (brace_integer(x, x_len, &a, &wa) && brace_integer(y, y_len, &b, &wb)) {
    }
    else if (x_len == 1 && y_len == 1 &&
             ((x[0] >= 'a' && x[0] <= 'z') || (x[0] >= 'A' && x[0] <= 'Z')) &&
             ((y[0] >= 'a' && y[0] <= 'z') || (y[0] >= 'A' && y[0] <= 'Z'))) {
        letters = true;
        a = x[0];
        b = y[0];
        wa = wb = 0;
    }
    else {
        return false;
    }
    size_t width = wa > wb ? wa : wb;

    long long step = a <= b ? incr : -incr;
    char* buf = arena_malloc(out->a, pre_len + post_len + 32, char);
    for (long long v = a; (step > 0 ? v <= b : v >= b) && out->count < BRACE_MAX_WORDS; v += step) {
        memcpy(buf, pre, pre_len);
        int k;
        if (letters) {
            buf[pre_len] = (char)v;
            k = 1;
        }
        else if (width) {
            k = v < 0 ? snprintf(buf + pre_len, 32, "-%0*lld", (int)width - 1, -v)
                      : snprintf(buf + pre_len, 32, "%0*lld", (int)width, v);
        }
        else {
            k = snprintf(buf + pre_len, 32, "%lld", v);
        }
        memcpy(buf + pre_len + (size_t)k, post, post_len);
        brace_expand_text(buf, pre_len + (size_t)k + post_len, out, depth + 1);
    }
    return true;
}

static void brace_expand_text(const char* restrict w, size_t len, Brace_Words* restrict out, int depth)
{
    if (depth > 64) {
        brace_push(out, w, len);
        return;
    }
    for (size_t i = 0; i < len; ++i) {
        if (w[i] != '{') {
            i = brace_skip(w, len, i);
            continue;
        }
        // the matching }, and the commas at this level
        size_t commas[256];
        size_t ncommas = 0;
        int level = 0;
        size_t close = len;
        for (size_t k = i + 1; k < len; ++k) {
            char c = w[k];
            if (c == '{') {
                ++level;
            }
            else if (c == '}') {
                if (!level) {
                    close = k;
                    break;
                }
                --level;
            }
            else if (c == ',' && !level && ncommas < sizeof(commas) / sizeof(commas[0])) {
                commas[ncommas++] = k;
            }
            else {
                k = brace_skip(w, len, k);
            }
        }
        if (close == len) {
            brace_push(out, w, len); // no }: nothing to expand
            return;
        }

        const char* post = w + close + 1;
        size_t post_len = len - close - 1;
        if (!ncommas) {
            if (brace_sequence(w, i, w + i + 1, close - i - 1, post, post_len, out, depth)) {
                return;
            }
            continue; // {a} and {} stay as they are, a later brace can still expand
        }

        // pre + each alternative + post, expanded again: the alternatives and post can have braces too
        size_t start = i + 1;
        for (size_t c = 0; c <= ncommas && out->count < BRACE_MAX_WORDS; ++c) {
            size_t end = c < ncommas ? commas[c] : close;
            size_t n = i + (end - start) + post_len;
            char* buf = arena_malloc(out->a, n + 1, char);
            memcpy(buf, w, i);
            memcpy(buf + i, w + start, end - start);
            memcpy(buf + i + (end - start), post, post_len);
            brace_expand_text(buf, n, out, depth + 1);
            start = end + 1;
        }
        return;
    }
    brace_push(out, w, len);
}

size_t word_braces(Str word, Arena* restrict scratch, Str** restrict out)
{
    Brace_Words words = {.a = scratch};
    brace_expand_text(word.value, word_str_len(word), &words, 0);
    *out = words.v;
    return words.count;
}
