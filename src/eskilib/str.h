/* Copyright eskilib (C) by Alex Eski 2024 */
/* INFO: str.h: minimalist header only lib for dealing with strings */
/* WARN: currently all string functions incorporate null terminator in length and all Str are null-terminated. */

#pragma once

#include <assert.h>
#include <limits.h>
#include <stddef.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>

#include "edefines.h"
#include "../arena.h"

#define Str_Empty ((Str){.value = NULL, .length = 0})

#define Str_Lit(str)                                                                                           \
    (Str)                                                                                                              \
    {                                                                                                                  \
        .value = (str), .length = (sizeof(str))                                                                        \
    }
#define Str(str, len)                                                                                              \
    (Str)                                                                                                              \
    {                                                                                                                  \
        .value = (str), .length = (len)                                                                                \
    }
/* Str_Get
 * A Str of a char*. An array of one, so that it has an address: &Str_Get(text).
 */
#define Str_Get(str) (*(Str[1]){estrof(str)})

/* Str_Init
 * Str_Lit for the initializer of a static table of strings.
 */
#define Str_Init(str) {.length = sizeof(str), .value = (str)}

typedef struct {
    size_t length;
    char* value;
} Str;

/* estrof
 * Use Str_Get.
 */
enodiscard static inline Str estrof(char* v)
{
    return (Str){.length = strlen(v) + 1, .value = v};
}

/* estrcmp
 * A simple wrapper for memcmp that checks if lengths match before calling memcmp.
 * Nothing is equal to a Str without a value, not even another one.
 */
enodiscard static inline bool estrcmp(Str v, Str v2)
{
    if (v.length != v2.length || !v.length || !v.value || !v2.value) {
        return false;
    }

    return !memcmp(v.value, v2.value, v.length);
}

enodiscard static inline bool estrcmp_a(char* restrict str, size_t str_len, char* restrict str_two, size_t str_two_len)
{
    return estrcmp((Str){.value = str, .length = str_len}, (Str){.value = str_two, .length = str_two_len});
}

enodiscard static inline bool estrcmp_s(Str v, char* restrict v2, size_t v2_len)
{
    return estrcmp(v, (Str){.value = v2, .length = v2_len});
}

/* estrsplit
 * Split a string in the form of "str_one{splitter}str_two".
 * If the splitter is in last position, null is returned.
 * Returns: NULL if invalid input or splitter pos or an array of Strs length 2.
 */
enodiscard static inline Str* estrsplit(Str val, char splitter, Arena* restrict a)
{
    assert(a);
    if (val.length < 3 || !val.value) { // shortest splittable value is like "a=b", shorter would underflow below
        return NULL;
    }

    Str* strs = arena_malloc(a, 2, Str);
    size_t i;
    for (i = 0; i < val.length - 2; ++i) { // -1 for null terminator, -1 for not checking last place
        if (val.value[i] == splitter) {
            strs[1].length = val.length - i - 1;
            assert(strs[1].length > 0);
            strs[1].value = arena_malloc(a, strs[1].length, char);
            memcpy(strs[1].value, val.value + i + 1, strs[1].length - 1);
            break;
        }
    }
    if (i == 0 || !strs[1].length) {
        return NULL;
    }
    ++i;

    assert(i > 0);
    strs[0].value = arena_malloc(a, i, char);
    memcpy(strs[0].value, val.value, i - 1);
    strs[0].value[i - 1] = '\0'; // i bytes allocated
    strs[0].length = i;

    return strs;
}

/* estrjoin
 *  Join 2 strings into a new one allocated in the arena and separated by the joiner character.
 */
enodiscard static inline Str* estrjoin(Str* v, Str* v2, char joiner, Arena* restrict a)
{
    assert(v); assert(v2); assert(a);
    if (!v || !v2 || !v->length || !v2->length) {
        return NULL;
    }

    Str* str = arena_malloc(a, 1, Str);
    str->length = v->length + v2->length;
    str->value = arena_malloc(a, str->length, char);
    memcpy(str->value, v->value, v->length - 1);
    str->value[v->length - 1] = joiner;
    memcpy(str->value + v->length, v2->value, v2->length - 1);

    assert(strlen(str->value) + 1 == str->length);
    assert(str->value[str->length - 1] == '\0');

    return str;
}

/* estrcat
 * Allocate a new string in the arena and concatenate v2 to v.
*/
enodiscard static inline Str* estrcat(Str* restrict v, Str* restrict v2, Arena* restrict a)
{
    assert(v); assert(v2); assert(a);
    if (!v || !v2 || !v->length || !v2->length) {
        return NULL;
    }

    Str* str = arena_malloc(a, 1, Str);
    str->length = v->length + v2->length - 1;
    str->value = arena_malloc(a, str->length, char);
    memcpy(str->value, v->value, v->length - 1);
    memcpy(str->value + v->length - 1, v2->value, v2->length - 1);
    return str;
}

/* estridx
 *  Return the index of the first occurence of char c in Str v.
 */
enodiscard static inline ssize_t estridx(Str* v, char c)
{
    assert(v); assert(v->value);

    ssize_t idx;
    for (idx = 0; idx < (ssize_t)v->length; ++idx) {
        if (v->value[idx] == c)
            return idx;
    }
    return -1;
}

/* estrtoarr
 * Pass in an array of Str's with size n and get back a null terminated array of char*.
 */
enodiscard static inline char** estrtoarr(Str* strs, size_t n, Arena* restrict a)
{
    char** buffer = arena_malloc(a, n + 1, char*); // and the null
    size_t i;
    for (i = 0; i < n; ++i) {
        buffer[i] = strs[i].value;
    }
    buffer[i] = NULL;
    return buffer;
}

/* estrtrim
 * Remove the blanks at the end, in place.
 */
static inline void estrtrim(Str* v)
{
    while (v->length > 1 && v->value[v->length - 2] == ' ') {
        v->value[--v->length - 1] = '\0';
    }
}

/* estrndup
 * A null-terminated copy in the arena of n characters. For a part of a string: a Str always has its null terminator.
 */
enodiscard static inline Str estrndup(const char* restrict v, size_t n, Arena* restrict a)
{
    char* copy = arena_malloc(a, n + 1, char);
    if (n) {
        memcpy(copy, v, n);
    }
    return (Str){.value = copy, .length = n + 1};
}

enodiscard static inline Str* estrnew(char* v, Arena* restrict a)
{
    Str* rv = arena_malloc(a, 1, Str);
    *rv = estrndup(v, strlen(v), a);
    return rv;
}

/* estrdup
 * A copy in the arena. Of a Str without a value: an empty string.
 */
enodiscard static inline Str* estrdup(Str* v, Arena* restrict a)
{
    Str* rv = arena_malloc(a, 1, Str);
    *rv = estrndup(v->value, v->length ? v->length - 1 : 0, a);
    return rv;
}

/* estrquote
 * v in single quotes, a ' in it as '\'': the shell reads it back as it is.
 */
enodiscard static inline Str estrquote(Str v, Arena* restrict a)
{
    size_t len = v.length ? v.length - 1 : 0;
    size_t quotes = 0;
    for (size_t i = 0; i < len; ++i) {
        quotes += v.value[i] == '\'';
    }
    char* out = arena_malloc(a, len + quotes * 3 + 3, char);
    size_t n = 0;
    out[n++] = '\'';
    for (size_t i = 0; i < len; ++i) {
        if (v.value[i] == '\'') {
            memcpy(out + n, "'\\''", 4);
            n += 4;
        }
        else {
            out[n++] = v.value[i];
        }
    }
    out[n++] = '\'';
    out[n] = 0;
    return (Str){.value = out, .length = n + 1};
}

/* estrown
 * A copy on the heap, the caller frees its value.
 */
enodiscard static inline Str estrown(Str v)
{
    size_t n = v.length ? v.length - 1 : 0;
    char* copy = heap_malloc(n + 1, char);
    if (n) {
        memcpy(copy, v.value, n);
    }
    return (Str){.value = copy, .length = n + 1};
}

/* estrorder
 * For qsort of an array of Str: the order of strcmp.
 */
enodiscard static inline int estrorder(const void* v, const void* v2)
{
    assert(v); assert(v2);
    return strcmp(((const Str*)v)->value, ((const Str*)v2)->value);
}

static inline void estrset(Str* restrict out, Str* restrict in, Arena* restrict a)
{
    *out = estrndup(in->value, in->length ? in->length - 1 : 0, a);
}

typedef struct Str_Builder {
    size_t n;
    size_t c;
    Str* strs;
} Str_Builder;

#ifndef SB_START_N
#   define SB_START_N 10
#endif

enodiscard static inline Str_Builder* sb_new(Arena* restrict a)
{
    Str_Builder* sb = arena_malloc(a, 1, Str_Builder);
    sb->strs = arena_malloc(a, SB_START_N, Str);
    sb->n = 0;
    sb->c = SB_START_N;
    return sb;
}

[[maybe_unused]]
static void sb_add(Str* restrict v, Str_Builder* restrict sb, Arena* restrict a)
{
    if (!v->value || v->length < 2) { // nothing to add, an empty string would make the joins copy length - 1 bytes
        return;
    }
    assert(v->value); assert(v->length > 0); assert(*v->value); assert(strlen(v->value) + 1 == v->length);

    if (sb->n >= sb->c - 1) {
        size_t new_c = sb->c * 2;
        sb->strs = arena_realloc(a, new_c, Str, sb->strs, sb->c);
        sb->c = new_c;
    }

    sb->strs[sb->n++] = *v;
}

enodiscard static inline Str* sb_to_str(Str_Builder* restrict sb, Arena* restrict a)
{
    size_t n = 0;
    for (size_t i = 0; i < sb->n; ++i) {
        n += sb->strs[i].length - 1;
    }
    ++n;

    Str* rv = arena_malloc(a, 1, Str);
    rv->length = n;
    rv->value = arena_malloc(a, n, char);
    size_t pos = 0;
    for (size_t i = 0; i < sb->n; ++i) {
        memcpy(rv->value + pos, sb->strs[i].value, sb->strs[i].length - 1);
        pos += sb->strs[i].length - 1;
    }

    return rv;
}

/* estrsjoin
 * Join n strings into a new one allocated in the arena, with the joiner character between them. Like estrjoin for any
 * number of them, empty ones are joined as well.
 */
enodiscard static inline Str* estrsjoin(Str* v, size_t n, char joiner, Arena* restrict a)
{
    assert(v || !n); assert(a);

    size_t length = n ? n : 1; // the joiners and the null terminator
    for (size_t i = 0; i < n; ++i) {
        length += v[i].length ? v[i].length - 1 : 0;
    }

    Str* str = arena_malloc(a, 1, Str);
    *str = (Str){.value = arena_malloc(a, length, char), .length = length};
    char* end = str->value;
    for (size_t i = 0; i < n; ++i) {
        if (i) {
            *end++ = joiner;
        }
        if (v[i].length > 1) {
            memcpy(end, v[i].value, v[i].length - 1);
            end += v[i].length - 1;
        }
    }
    assert(end + 1 == str->value + length);

    return str;
}

enodiscard static inline Str* sb_to_joined_str(Str_Builder* restrict sb, char joiner, Arena* restrict a)
{
    return estrsjoin(sb->strs, sb->n, joiner, a);
}

/* Str_Buffer
 * Text that grows while it's added to: {.arena = arena} is an empty one.
 */
typedef struct {
    char* value; // NULL until something is added, then null-terminated
    size_t used; // without the null terminator, unlike the length of a Str
    size_t capacity;
    Arena* arena;
} Str_Buffer;

/* sbuf_reserve
 * Make room for n more characters and the null terminator.
 */
[[maybe_unused]]
static void sbuf_reserve(Str_Buffer* restrict b, size_t n)
{
    assert(b); assert(b->arena);
    size_t needed = b->used + n + 1;
    if (needed <= b->capacity) {
        return;
    }
    size_t capacity = b->capacity ? b->capacity * 2 : 128;
    while (capacity < needed) {
        capacity *= 2;
    }
    char* grown = arena_malloc(b->arena, capacity, char);
    if (b->used) {
        memcpy(grown, b->value, b->used);
    }
    b->value = grown;
    b->capacity = capacity;
}

/* sbuf_add
 * Add the n characters at s.
 */
[[maybe_unused]]
static void sbuf_add(Str_Buffer* restrict b, const char* restrict s, size_t n)
{
    sbuf_reserve(b, n);
    memcpy(b->value + b->used, s, n);
    b->used += n;
    b->value[b->used] = 0;
}

/* sbuf_read
 * Add the rest of file.
 * Returns: false when it can't be read, a directory for example, with the reason in errno.
 */
[[nodiscard]] [[maybe_unused]]
static bool sbuf_read(Str_Buffer* restrict b, FILE* restrict file)
{
    size_t n;
    do {
        sbuf_reserve(b, 4095);
        n = fread(b->value + b->used, 1, b->capacity - b->used - 1, file);
        b->used += n;
    } while (n);
    b->value[b->used] = 0;
    return !ferror(file);
}

/* sbuf_str
 * The text, not a copy: it's valid until something is added.
 */
enodiscard static inline Str sbuf_str(const Str_Buffer* restrict b)
{
    return b->value ? (Str){.value = b->value, .length = b->used + 1} : Str_Lit("");
}

// start with non decimal numbers
// TODO: work on a solution for parsing out integers
// TODO: work on a solution for checking then parsing out decimals

/* estrisnum
 * Digits only, they can have a - before them.
 */
enodiscard static inline bool estrisnum(Str s)
{
    if (s.length < 2) {
        return false;
    }

    size_t first = s.value[0] == '-' ? 1 : 0;
    if (first + 1 == s.length) { // only a -
        return false;
    }

    for (size_t i = first; i < s.length - 1; ++i) {
        if (!(s.value[i] >= '0' && s.value[i] <= '9')) {
            return false;
        }
    }

    return true;

    /*char* dot = strstr(s.value, ".");
    char* comma = strstr(s.value, ",");

    char* endptr;
    if (!dot && !comma) {
        if (s.length < 1 + floor(log10(INT_MAX))) {
            strtoimax(s.value, &endptr, 10);
        }
        else if (s.length < 1 + floor(log10(LONG_MAX))) {
            strtol(s.value, &endptr, 10);
        }
        else if (s.length < 1 + floor(log10(LLONG_MAX))) {
            strtoll(s.value, &endptr, 10);
        }
        else if (s.length < 1 + floor(log10(ULLONG_MAX))) {
            strtoull(s.value, &endptr, 10);
        }

        if (endptr == s.value || *endptr != 0 || errno == ERANGE)
            return false;

        return true;
    }

    return false;*/
}

typedef struct {
    enum {
        N_INT,
        N_DBL
    } type;
    union {
        int i;
        double d;
    } value;
} Num;

// 0 is ASCII 48, 9 is ASCII 57
enodiscard static inline int ctoi(char c)
{
    assert((int)c > 47 && (int)c < 58);
    return (int)c - 48;
}

/* estrtonum
 * Convert a string of digits (optionally starting with -) to a number.
 * Values outside of the range of int are clamped to INT_MAX/INT_MIN instead of overflowing.
 */
enodiscard static inline Num estrtonum(Str s)
{
    bool is_negative = s.value[0] == '-';
    long long limit = is_negative ? -(long long)INT_MIN : INT_MAX;
    long long rv = 0;

    for (size_t i = is_negative ? 1 : 0; i + 1 < s.length; ++i) {
        rv = rv * 10 + ctoi(s.value[i]);
        if (rv >= limit) {
            rv = limit;
            break;
        }
    }

    return (Num){.type = N_INT, .value.i = (int)(is_negative ? -rv : rv)};
}

/* estrnum
 * An integer as text.
 */
enodiscard static inline Str estrnum(long long n, Arena* restrict a)
{
    char text[32];
    return estrndup(text, (size_t)snprintf(text, sizeof(text), "%lld", n), a);
}

enodiscard static inline Str* numtostr(Num n, Arena* restrict arena)
{
    char s[320]; // a double can have 309 digits before the point
    if (n.type == N_DBL)
        snprintf(s, sizeof(s), "%f", n.value.d);
    else
        snprintf(s, sizeof(s), "%d", n.value.i);
    return estrnew(s, arena);
}

#define NUMCMP(n1, n2, op)                  \
    if (n1.type != n2.type)                 \
        return false;                       \
                                            \
    if (n1.type == N_DBL)                   \
        return n1.value.d op n2.value.d;    \
                                            \
    return n1.value.i op n2.value.i

enodiscard static inline bool numeq(Num n1, Num n2)
{
    NUMCMP(n1, n2, ==);
}

enodiscard static inline bool numlt(Num n1, Num n2)
{
    NUMCMP(n1, n2, <);
}

enodiscard static inline bool numle(Num n1, Num n2)
{
    NUMCMP(n1, n2, <=);
}

enodiscard static inline bool numgt(Num n1, Num n2)
{
    NUMCMP(n1, n2, >);
}

enodiscard static inline bool numge(Num n1, Num n2)
{
    NUMCMP(n1, n2, >=);
}

/* numpowi
 * base to the power of exp (exp <= 0 gives 1). Wraps around on overflow instead of being undefined behavior.
 * Exponentiation by squaring: a loop per exp would hang the shell on large exponents.
 */
enodiscard static inline int numpowi(Num base, Num exp)
{
    unsigned int rv = 1;
    unsigned int b = (unsigned int)base.value.i;
    for (int e = exp.value.i; e > 0; e >>= 1) {
        if (e & 1)
            rv *= b;
        b *= b;
    }
    return (int)rv;
}

/*enodiscard static inline Num estrtonum(Str s)
{
    bool is_negative = s.value[0] == '-';
    ssize_t has_commas = estridx(&s, ',');
    ssize_t is_dec = estridx(&s, '.');
    int rv = 0;

    if (is_dec == -1) {
        size_t multiplier = 1;
        for (size_t i = s.length - 1; i > 0; --i) {

        }

        if (rv > 0 && is_negative)
            rv *= -1;

        return (Num){.type = N_INT, .value.i = rv };
    }

    return (Num){.type = N_DBL, .value.d = 0};
}*/
