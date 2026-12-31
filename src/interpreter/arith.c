/* Copyright ncsh (C) by Alex Eski 2025 */
/* arith.c: shell arithmetic, $(( )). A recursive descent parser that evaluates as it parses.
 * Operators and precedence follow bash (expr.c), lowest first:
 *   ,   = *= /= %= += -= <<= >>= &= ^= |=   ?:   ||   &&   |   ^   &   == !=   < <= > >=   << >>   + -   * / %
 *   **   ! ~   unary - +   ++id --id   id++ id--
 */

#define _POSIX_C_SOURCE 200809L

#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "../ttyio/ttyio.h"
#include "../vars.h"
#include "arith.h"

#define ARITH_MAX_DEPTH 64 // nested parentheses and variables whose values are expressions

typedef struct {
    const char* s;
    size_t len;
    size_t pos;
    Shell* sh;
    Arena* scratch;
    int skip;          // > 0 in a branch that isn't evaluated (false && x++): no assignments, no division errors
    int depth;
    const char* error; // the first error, NULL when there wasn't one
    size_t error_pos;  // where the error token starts
    size_t operand;    // where the right operand of the last / or % started: the error token for division by 0
    size_t last_op;    // where the last operator started: the error token when its operand is missing
    Str keys[32];      // m[key] of associative arrays: the keys, the subscript is INT64_MIN + their position
    size_t nkeys;
} Arith;

static int64_t arith_comma(Arith* restrict a);
static int64_t arith_assign(Arith* restrict a);

static void arith_ws(Arith* restrict a);

static void arith_error(Arith* restrict a, const char* restrict msg)
{
    if (!a->error) {
        a->error = msg;
        a->error_pos = a->pos;
    }
}

/* arith_operand
 * Before the right operand of / and %: remember where it starts.
 */
static void arith_operand(Arith* restrict a)
{
    arith_ws(a);
    a->operand = a->pos;
}

static void arith_ws(Arith* restrict a)
{
    while (a->pos < a->len && (a->s[a->pos] == ' ' || a->s[a->pos] == '\t' || a->s[a->pos] == '\n')) {
        ++a->pos;
    }
}

[[nodiscard]]
static inline bool arith_is_name_start(char c)
{
    return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || c == '_';
}

[[nodiscard]]
static inline bool arith_is_name_char(char c)
{
    return arith_is_name_start(c) || (c >= '0' && c <= '9');
}

/* arith_at
 * Whether op is next (after whitespace), and isn't the start of a longer operator: not_followed_by lists the
 * characters that can't come after it (< is not << or <=).
 */
[[nodiscard]]
static bool arith_at(Arith* restrict a, const char* restrict op, const char* restrict not_followed_by)
{
    arith_ws(a);
    size_t n = strlen(op);
    if (a->pos + n > a->len || memcmp(a->s + a->pos, op, n)) {
        return false;
    }
    if (not_followed_by && a->pos + n < a->len && strchr(not_followed_by, a->s[a->pos + n])) {
        return false;
    }
    return true;
}

[[nodiscard]]
static bool arith_eat(Arith* restrict a, const char* restrict op, const char* restrict not_followed_by)
{
    if (!arith_at(a, op, not_followed_by)) {
        return false;
    }
    a->last_op = a->pos;
    a->pos += strlen(op);
    return true;
}

/* arith_var_get
 * Value of the variable named name. A value that isn't a number is evaluated as an expression, like bash.
 */
static void arith_subscript(Arith* restrict a, bool* restrict has_sub, int64_t* restrict idx);

/* arith_subscript
 * At [ after a name: the index (a[i + 1]). Negative indices are resolved by the caller.
 */
static void arith_subscript_name(Arith* restrict a, const char* restrict name, size_t name_len, bool* restrict has_sub,
                                 int64_t* restrict idx)
{
    *has_sub = false;
    if (a->pos >= a->len || a->s[a->pos] != '[') {
        return;
    }
    if (vars_assoc_get(a->sh->vars, (Str){.value = (char*)name, .length = name_len + 1})) {
        // an associative array: the key is the text up to ], not an expression
        size_t start = ++a->pos;
        int depth = 0;
        while (a->pos < a->len && !(a->s[a->pos] == ']' && depth == 0)) {
            depth += a->s[a->pos] == '[' ? 1 : a->s[a->pos] == ']' ? -1 : 0;
            ++a->pos;
        }
        if (a->pos >= a->len || a->nkeys >= sizeof(a->keys) / sizeof(a->keys[0])) {
            arith_error(a, "missing `]'");
            return;
        }
        size_t klen = a->pos - start;
        char* k = arena_malloc(a->scratch, klen + 1, char);
        memcpy(k, a->s + start, klen);
        a->keys[a->nkeys] = (Str){.value = k, .length = klen + 1};
        *idx = INT64_MIN + (int64_t)a->nkeys++;
        ++a->pos;
        *has_sub = true;
        return;
    }
    arith_subscript(a, has_sub, idx);
}

static void arith_subscript(Arith* restrict a, bool* restrict has_sub, int64_t* restrict idx)
{
    *has_sub = false;
    if (a->pos >= a->len || a->s[a->pos] != '[') {
        return;
    }
    ++a->pos;
    *idx = arith_comma(a);
    arith_ws(a);
    if (a->pos >= a->len || a->s[a->pos] != ']') {
        arith_error(a, "missing `]'");
        return;
    }
    ++a->pos;
    *has_sub = true;
}

static int64_t arith_var_get_sub(Arith* restrict a, const char* restrict name, size_t name_len, bool has_sub,
                                 int64_t idx)
{
    Str key = {.value = (char*)name, .length = name_len + 1};
    Var* var = vars_get(a->sh->vars, key);
    const char* value = NULL;
    size_t value_len = 0;
    if (var && var->type == V_ASSOC) { // m[key], and m alone is m[0]
        Str k = has_sub && idx < INT64_MIN + (int64_t)a->nkeys ? a->keys[idx - INT64_MIN] : Str_Lit("0");
        Str* element = assoc_get(var->val.m, k);
        if (!element) {
            return 0;
        }
        value = element->value;
        value_len = element->length ? element->length - 1 : 0;
    }
    else if (var && (var->type == V_ARRAY || has_sub)) { // a[i], and a alone is a[0]
        Str* element = NULL;
        if (var->type == V_ARRAY) {
            int64_t i = has_sub ? idx : 0;
            if (i < 0) {
                i += array_max(var->val.a) + 1;
            }
            element = i >= 0 ? array_get(var->val.a, i) : NULL;
        }
        else if (idx == 0) {
            element = var->type == V_STR ? &var->val.s : NULL;
            if (var->type == V_NUM) {
                return var->val.n.value.i;
            }
        }
        if (!element) {
            return 0;
        }
        value = element->value;
        value_len = element->length ? element->length - 1 : 0;
    }
    else if (var) {
        if (var->type == V_NUM) {
            return var->val.n.value.i;
        }
        value = var->val.s.value;
        value_len = var->val.s.length ? var->val.s.length - 1 : 0;
    }
    else {
        char buf[256];
        if (name_len >= sizeof(buf)) {
            return 0;
        }
        memcpy(buf, name, name_len);
        buf[name_len] = 0;
        value = getenv(buf);
        value_len = value ? strlen(value) : 0;
    }
    if (!value || !value_len) {
        return 0;
    }

    if (a->depth >= ARITH_MAX_DEPTH) {
        arith_error(a, "expression recursion level exceeded");
        return 0;
    }
    bool number = true;
    for (size_t i = 0; i < value_len && number; ++i) {
        number = value[i] >= '0' && value[i] <= '9';
    }
    if (!number) { // evaluating the text can change the variable it's from: x="x=5"
        value = estrdup(&(Str){.value = (char*)value, .length = value_len + 1}, a->scratch)->value;
    }
    Arith inner = {.s = value, .len = value_len, .sh = a->sh, .scratch = a->scratch, .skip = a->skip,
                   .depth = a->depth + 1};
    int64_t rv = arith_comma(&inner);
    arith_ws(&inner);
    if (!inner.error && inner.pos < inner.len) {
        arith_error(&inner, "syntax error in expression");
    }
    if (inner.error) {
        arith_error(a, inner.error);
    }
    return rv;
}

static void arith_var_set_sub(Arith* restrict a, const char* restrict name, size_t name_len, bool has_sub,
                              int64_t idx, int64_t value)
{
    if (a->skip) {
        return;
    }
    char num[32];
    int n = snprintf(num, sizeof(num), "%lld", (long long)value);
    Str key = {.value = (char*)name, .length = name_len + 1};
    Str v = {.value = num, .length = (size_t)n + 1};
    Assoc* m = vars_assoc_get(a->sh->vars, key);
    if (m) {
        Str k = has_sub && idx < INT64_MIN + (int64_t)a->nkeys ? a->keys[idx - INT64_MIN] : Str_Lit("0");
        assoc_set(m, k, v, &a->sh->arena);
        return;
    }
    if (has_sub) {
        Array* arr = vars_array(a->sh, key, false);
        if (!arr) {
            arith_error(a, "readonly variable");
            return;
        }
        if (idx < 0) {
            idx += array_max(arr) + 1;
        }
        if (idx < 0) {
            arith_error(a, "bad array subscript");
            return;
        }
        array_set(arr, idx, v, &a->sh->arena);
        return;
    }
    if (!vars_set_str(a->sh, key, v)) {
        arith_error(a, "assignment failed");
    }
}


/* arith_number
 * Decimal, 0x hex, 0 octal, or base#digits (bases 2 to 64 like bash: 0-9, a-z, A-Z, @, _).
 */
static int64_t arith_number(Arith* restrict a)
{
    const char* s = a->s;
    size_t start = a->pos;
    while (a->pos < a->len && (arith_is_name_char(s[a->pos]) || s[a->pos] == '#' || s[a->pos] == '@')) {
        ++a->pos;
    }
    size_t n = a->pos - start;
    char buf[128];
    if (n >= sizeof(buf)) {
        arith_error(a, "value too great for base");
        return 0;
    }
    memcpy(buf, s + start, n);
    buf[n] = 0;

    int base = 10;
    const char* digits = buf;
    char* hash = strchr(buf, '#');
    if (hash) {
        *hash = 0;
        base = atoi(buf);
        digits = hash + 1;
        if (base < 2 || base > 64) {
            arith_error(a, "invalid arithmetic base");
            return 0;
        }
    }
    else if (buf[0] == '0' && (buf[1] == 'x' || buf[1] == 'X')) {
        base = 16;
        digits = buf + 2;
    }
    else if (buf[0] == '0' && buf[1]) {
        base = 8;
        digits = buf + 1;
    }

    if (!*digits) {
        arith_error(a, "invalid number");
        return 0;
    }

    uint64_t value = 0;
    for (const char* c = digits; *c; ++c) {
        int d;
        if (*c >= '0' && *c <= '9') {
            d = *c - '0';
        }
        else if (*c >= 'a' && *c <= 'z') {
            d = *c - 'a' + 10;
        }
        else if (*c >= 'A' && *c <= 'Z') {
            d = base <= 36 ? *c - 'A' + 10 : *c - 'A' + 36;
        }
        else if (*c == '@') {
            d = 62;
        }
        else if (*c == '_') {
            d = 63;
        }
        else {
            d = 64;
        }
        if (d >= base) {
            arith_error(a, "value too great for base");
            return 0;
        }
        value = value * (uint64_t)base + (uint64_t)d; // wraps like bash
    }
    return (int64_t)value;
}

static int64_t arith_primary(Arith* restrict a)
{
    arith_ws(a);
    if (a->error) {
        return 0;
    }
    if (a->pos >= a->len) {
        arith_error(a, "syntax error: operand expected");
        a->error_pos = a->last_op < a->len ? a->last_op : a->len; // like bash: the operator without an operand
        return 0;
    }

    char c = a->s[a->pos];
    if (c == '(') {
        if (++a->depth > ARITH_MAX_DEPTH) {
            arith_error(a, "expression recursion level exceeded");
            return 0;
        }
        ++a->pos;
        int64_t v = arith_comma(a);
        --a->depth;
        if (!arith_eat(a, ")", NULL)) {
            arith_error(a, "missing `)'");
        }
        return v;
    }

    if (c >= '0' && c <= '9') {
        return arith_number(a);
    }

    if (arith_is_name_start(c)) {
        size_t start = a->pos;
        while (a->pos < a->len && arith_is_name_char(a->s[a->pos])) {
            ++a->pos;
        }
        const char* name = a->s + start;
        size_t name_len = a->pos - start;
        bool has_sub;
        int64_t idx = 0;
        arith_subscript_name(a, name, name_len, &has_sub, &idx);
        int64_t v = arith_var_get_sub(a, name, name_len, has_sub, idx);
        if (arith_eat(a, "++", NULL)) {
            arith_var_set_sub(a, name, name_len, has_sub, idx, v + 1);
        }
        else if (arith_eat(a, "--", NULL)) {
            arith_var_set_sub(a, name, name_len, has_sub, idx, v - 1);
        }
        return v;
    }

    arith_error(a, "syntax error: operand expected");
    return 0;
}

static int64_t arith_unary(Arith* restrict a)
{
    if (a->error) {
        return 0;
    }

    // ++id and --id
    for (int inc = 1; inc >= -1; inc -= 2) {
        if (arith_at(a, inc > 0 ? "++" : "--", NULL)) {
            size_t save = a->pos;
            a->last_op = a->pos;
            a->pos += 2;
            arith_ws(a);
            if (a->pos < a->len && arith_is_name_start(a->s[a->pos])) {
                size_t start = a->pos;
                while (a->pos < a->len && arith_is_name_char(a->s[a->pos])) {
                    ++a->pos;
                }
                size_t name_len = a->pos - start;
                bool has_sub;
                int64_t idx = 0;
                arith_subscript_name(a, a->s + start, name_len, &has_sub, &idx);
                int64_t v = arith_var_get_sub(a, a->s + start, name_len, has_sub, idx) + inc;
                arith_var_set_sub(a, a->s + start, name_len, has_sub, idx, v);
                return v;
            }
            a->pos = save; // - -1, two unary minuses
        }
    }

    if (arith_eat(a, "!", "=")) {
        return !arith_unary(a);
    }
    if (arith_eat(a, "~", NULL)) {
        return ~arith_unary(a);
    }
    if (arith_eat(a, "-", "=")) {
        return (int64_t)(0 - (uint64_t)arith_unary(a));
    }
    if (arith_eat(a, "+", "=")) {
        return arith_unary(a);
    }
    return arith_primary(a);
}

static int64_t arith_pow(Arith* restrict a)
{
    int64_t base = arith_unary(a);
    if (!arith_eat(a, "**", "=")) {
        return base;
    }
    int64_t exp = arith_pow(a); // right associative
    if (exp < 0) {
        if (!a->skip) {
            arith_error(a, "exponent less than 0");
        }
        return 0;
    }
    uint64_t result = 1;
    uint64_t b = (uint64_t)base;
    while (exp > 0) { // wraps like bash
        if (exp & 1) {
            result *= b;
        }
        b *= b;
        exp >>= 1;
    }
    return (int64_t)result;
}

static int64_t arith_div(Arith* restrict a, int64_t l, int64_t r, bool mod)
{
    if (r == 0) {
        if (!a->skip && !a->error) {
            arith_error(a, "division by 0");
            a->error_pos = a->operand; // like bash: the error token is the divisor
        }
        return 0;
    }
    if (l == INT64_MIN && r == -1) {
        return mod ? 0 : INT64_MIN;
    }
    return mod ? l % r : l / r;
}

static int64_t arith_mul(Arith* restrict a)
{
    int64_t l = arith_pow(a);
    while (!a->error) {
        if (arith_eat(a, "*", "*=")) {
            l = (int64_t)((uint64_t)l * (uint64_t)arith_pow(a));
        }
        else if (arith_eat(a, "/", "=")) {
            arith_operand(a);
            int64_t r = arith_pow(a);
            l = arith_div(a, l, r, false);
        }
        else if (arith_eat(a, "%", "=")) {
            arith_operand(a);
            int64_t r = arith_pow(a);
            l = arith_div(a, l, r, true);
        }
        else {
            break;
        }
    }
    return l;
}

static int64_t arith_add(Arith* restrict a)
{
    int64_t l = arith_mul(a);
    while (!a->error) {
        if (arith_eat(a, "+", "=")) {
            l = (int64_t)((uint64_t)l + (uint64_t)arith_mul(a));
        }
        else if (arith_eat(a, "-", "=")) {
            l = (int64_t)((uint64_t)l - (uint64_t)arith_mul(a));
        }
        else {
            break;
        }
    }
    return l;
}

static int64_t arith_shift(Arith* restrict a)
{
    int64_t l = arith_add(a);
    while (!a->error) {
        if (arith_eat(a, "<<", "=")) {
            l = (int64_t)((uint64_t)l << (arith_add(a) & 63));
        }
        else if (arith_eat(a, ">>", "=")) {
            l = l >> (arith_add(a) & 63);
        }
        else {
            break;
        }
    }
    return l;
}

static int64_t arith_rel(Arith* restrict a)
{
    int64_t l = arith_shift(a);
    while (!a->error) {
        if (arith_eat(a, "<=", NULL)) {
            l = l <= arith_shift(a);
        }
        else if (arith_eat(a, ">=", NULL)) {
            l = l >= arith_shift(a);
        }
        else if (arith_eat(a, "<", "<")) {
            l = l < arith_shift(a);
        }
        else if (arith_eat(a, ">", ">")) {
            l = l > arith_shift(a);
        }
        else {
            break;
        }
    }
    return l;
}

static int64_t arith_eq(Arith* restrict a)
{
    int64_t l = arith_rel(a);
    while (!a->error) {
        if (arith_eat(a, "==", NULL)) {
            l = l == arith_rel(a);
        }
        else if (arith_eat(a, "!=", NULL)) {
            l = l != arith_rel(a);
        }
        else {
            break;
        }
    }
    return l;
}

static int64_t arith_band(Arith* restrict a)
{
    int64_t l = arith_eq(a);
    while (!a->error && arith_eat(a, "&", "&=")) {
        l &= arith_eq(a);
    }
    return l;
}

static int64_t arith_bxor(Arith* restrict a)
{
    int64_t l = arith_band(a);
    while (!a->error && arith_eat(a, "^", "=")) {
        l ^= arith_band(a);
    }
    return l;
}

static int64_t arith_bor(Arith* restrict a)
{
    int64_t l = arith_bxor(a);
    while (!a->error && arith_eat(a, "|", "|=")) {
        l |= arith_bxor(a);
    }
    return l;
}

static int64_t arith_land(Arith* restrict a)
{
    int64_t l = arith_bor(a);
    while (!a->error && arith_eat(a, "&&", NULL)) {
        if (!l) {
            ++a->skip;
        }
        int64_t r = arith_bor(a);
        if (!l) {
            --a->skip;
        }
        l = l && r;
    }
    return l;
}

static int64_t arith_lor(Arith* restrict a)
{
    int64_t l = arith_land(a);
    while (!a->error && arith_eat(a, "||", NULL)) {
        if (l) {
            ++a->skip;
        }
        int64_t r = arith_land(a);
        if (l) {
            --a->skip;
        }
        l = l || r;
    }
    return l;
}

static int64_t arith_ternary(Arith* restrict a)
{
    int64_t cond = arith_lor(a);
    if (a->error || !arith_eat(a, "?", NULL)) {
        return cond;
    }

    if (!cond) {
        ++a->skip;
    }
    int64_t t = arith_assign(a);
    if (!cond) {
        --a->skip;
    }

    if (!arith_eat(a, ":", NULL)) {
        arith_error(a, "`:' expected for conditional expression");
        return 0;
    }

    if (cond) {
        ++a->skip;
    }
    int64_t f = arith_assign(a);
    if (cond) {
        --a->skip;
    }
    return cond ? t : f;
}

static int64_t arith_assign(Arith* restrict a)
{
    if (a->error) {
        return 0;
    }

    // NAME op= ... : look ahead for a name followed by an assignment operator
    arith_ws(a);
    size_t save = a->pos;
    if (a->pos < a->len && arith_is_name_start(a->s[a->pos])) {
        size_t start = a->pos;
        while (a->pos < a->len && arith_is_name_char(a->s[a->pos])) {
            ++a->pos;
        }
        const char* name = a->s + start;
        size_t name_len = a->pos - start;
        // a[i] = ...: the subscript is read without side effects first, then for real if it's an assignment
        size_t name_end = a->pos;
        bool has_sub = false;
        int64_t idx = 0;
        if (a->pos < a->len && a->s[a->pos] == '[') {
            ++a->skip;
            arith_subscript_name(a, name, name_len, &has_sub, &idx);
            --a->skip;
            if (a->error) {
                return 0;
            }
            arith_ws(a);
        }

        static const char* ops[] = {"<<=", ">>=", "*=", "/=", "%=", "+=", "-=", "&=", "^=", "|=", "="};
        for (size_t i = 0; i < sizeof(ops) / sizeof(ops[0]); ++i) {
            if (!arith_at(a, ops[i], i == sizeof(ops) / sizeof(ops[0]) - 1 ? "=" : NULL)) {
                continue;
            }
            if (has_sub) {
                size_t op_pos = a->pos;
                a->pos = name_end;
                arith_subscript_name(a, name, name_len, &has_sub, &idx);
                a->pos = op_pos;
            }
            a->last_op = a->pos;
            a->pos += strlen(ops[i]);
            arith_operand(a);
            size_t operand = a->operand;
            int64_t r = arith_assign(a); // right associative
            a->operand = operand;
            int64_t l = ops[i][0] == '=' ? 0 : arith_var_get_sub(a, name, name_len, has_sub, idx);
            int64_t v;
            switch (ops[i][0]) {
            case '=': v = r; break;
            case '*': v = (int64_t)((uint64_t)l * (uint64_t)r); break;
            case '/': v = arith_div(a, l, r, false); break;
            case '%': v = arith_div(a, l, r, true); break;
            case '+': v = (int64_t)((uint64_t)l + (uint64_t)r); break;
            case '-': v = (int64_t)((uint64_t)l - (uint64_t)r); break;
            case '&': v = l & r; break;
            case '^': v = l ^ r; break;
            case '|': v = l | r; break;
            case '<': v = (int64_t)((uint64_t)l << (r & 63)); break;
            default: v = l >> (r & 63); break;
            }
            if (!a->error) {
                arith_var_set_sub(a, name, name_len, has_sub, idx, v);
            }
            return v;
        }
        a->pos = save;
    }

    return arith_ternary(a);
}

static int64_t arith_comma(Arith* restrict a)
{
    int64_t v = arith_assign(a);
    while (!a->error && arith_eat(a, ",", NULL)) {
        v = arith_assign(a);
    }
    return v;
}

bool arith_eval(const char* restrict expr, size_t len, Shell* restrict shell, Arena* restrict scratch, int64_t* restrict out)
{
    assert(expr); assert(shell); assert(out);

    Arith a = {.s = expr, .len = len, .sh = shell, .scratch = scratch};
    arith_ws(&a);
    if (a.pos >= a.len) { // $(( )) is 0
        *out = 0;
        return true;
    }

    int64_t v = arith_comma(&a);
    arith_ws(&a);
    if (!a.error && a.pos < a.len) {
        arith_error(&a, "syntax error in expression");
    }
    if (a.error) {
        size_t token = a.error_pos < a.len ? a.error_pos : a.len;
        tty_fprintln(stderr, "ncsh: %.*s: %s (error token is \"%.*s\")", (int)len, expr, a.error,
                     (int)(len - token), expr + token);
        return false;
    }

    *out = v;
    return true;
}
