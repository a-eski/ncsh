/* Copyright ncsh (C) by Alex Eski 2027 */
/* cond.c: [[ ]] */

#define _POSIX_C_SOURCE 200809L

#include <fnmatch.h>
#include <regex.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "../ttyio/ttyio.h"
#include "../vars.h"
#include "arith.h"
#include "exec.h"
#include "exec_internal.h"
#include "glob.h"
#include "stack.h"
#include "test.h"
#include "word.h"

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
                        m = estrndup(left.value + groups[g].rm_so, (size_t)(groups[g].rm_eo - groups[g].rm_so),
                                     c->scratch);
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

int exec_cond(Exec* restrict ex, Node* restrict n, Arena scratch)
{
    Cond c = {.ex = ex, .words = n->cond.words, .count = n->cond.count, .scratch = &scratch};
    int r = cond_or(&c, true);
    if (!c.error && c.pos < c.count) {
        tty_fprintln(stderr, "ncsh: [[: syntax error near `%s'", c.words[c.pos].value);
        return 2;
    }
    return c.error ? 2 : r;
}
