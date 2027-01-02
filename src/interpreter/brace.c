/* Copyright ncsh (C) by Alex Eski 2027 */
/* brace.c: brace expansion, {a,b} and {1..5} */

#include <stdio.h>
#include <string.h>

#include "brace.h"
#include "scan.h"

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
    arena_grow(out->a, out->v, out->count + 1, out->cap);
    out->v[out->count++] = estrndup(s, n, out->a);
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

size_t brace_expand(Str word, Arena* restrict scratch, Str** restrict out)
{
    Brace_Words words = {.a = scratch};
    brace_expand_text(word.value, word.length ? word.length - 1 : 0, &words, 0);
    *out = words.v;
    return words.count;
}
