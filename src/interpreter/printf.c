/* Copyright ncsh (C) by Alex Eski 2025 */
/* printf.c: the printf builtin, following bash's printf.def: printf [-v VAR] FORMAT [ARGS...]
 * The format is reused while there are arguments left. Missing arguments are 0 or an empty string.
 * Conversions: d i o u x X e E f F g G a A c s b q % and (FORMAT)T for a time, with flags, width and precision (* takes them from the arguments).
 */

#define _POSIX_C_SOURCE 200809L

#include <errno.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#include "../ttyio/ttyio.h"
#include "../vars.h"
#include "printf.h"
#include "word.h"

// the conversions are formatted with snprintf and a spec built from the user's format, checked character by character
#pragma GCC diagnostic ignored "-Wformat-nonliteral"

typedef struct {
    char* buf;
    size_t len;
    size_t cap;
    Arena* scratch;
    bool stop;  // \c in a %b argument: no more output at all
    int status; // 1 after an invalid number
    Str* args;
    size_t argc;
    size_t next; // the next argument
    Shell* shell;
} Printf;

static void pf_add(Printf* restrict p, const char* restrict s, size_t n)
{
    if (p->stop) {
        return;
    }
    if (p->len + n + 1 > p->cap) {
        size_t capacity = p->cap ? p->cap * 2 : 256;
        while (capacity < p->len + n + 1) {
            capacity *= 2;
        }
        char* grown = arena_malloc(p->scratch, capacity, char);
        if (p->len) {
            memcpy(grown, p->buf, p->len);
        }
        p->buf = grown;
        p->cap = capacity;
    }
    memcpy(p->buf + p->len, s, n);
    p->len += n;
    p->buf[p->len] = 0;
}

static void pf_addc(Printf* restrict p, char c)
{
    pf_add(p, &c, 1);
}

[[nodiscard]]
static int pf_hex(char c)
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

static void pf_utf8(Printf* restrict p, uint32_t cp)
{
    char b[4];
    if (cp < 0x80) {
        pf_addc(p, (char)cp);
    }
    else if (cp < 0x800) {
        b[0] = (char)(0xC0 | (cp >> 6));
        b[1] = (char)(0x80 | (cp & 0x3F));
        pf_add(p, b, 2);
    }
    else if (cp < 0x10000) {
        b[0] = (char)(0xE0 | (cp >> 12));
        b[1] = (char)(0x80 | ((cp >> 6) & 0x3F));
        b[2] = (char)(0x80 | (cp & 0x3F));
        pf_add(p, b, 3);
    }
    else if (cp < 0x110000) {
        b[0] = (char)(0xF0 | (cp >> 18));
        b[1] = (char)(0x80 | ((cp >> 12) & 0x3F));
        b[2] = (char)(0x80 | ((cp >> 6) & 0x3F));
        b[3] = (char)(0x80 | (cp & 0x3F));
        pf_add(p, b, 4);
    }
}

/* pf_escape
 * The backslash escape at s[0] (after the backslash). in_b: in a %b argument, where \0NNN is octal and \c stops.
 * Returns: characters used after the backslash.
 */
[[nodiscard]]
static size_t pf_escape(Printf* restrict p, const char* restrict s, bool in_b)
{
    char c = s[0];
    switch (c) {
    case 'a': pf_addc(p, '\a'); return 1;
    case 'b': pf_addc(p, '\b'); return 1;
    case 'e':
    case 'E': pf_addc(p, 0x1b); return 1;
    case 'f': pf_addc(p, '\f'); return 1;
    case 'n': pf_addc(p, '\n'); return 1;
    case 'r': pf_addc(p, '\r'); return 1;
    case 't': pf_addc(p, '\t'); return 1;
    case 'v': pf_addc(p, '\v'); return 1;
    case '\\': pf_addc(p, '\\'); return 1;
    case '"': pf_addc(p, '"'); return 1;
    case '\'': pf_addc(p, '\''); return 1;
    case '?': pf_addc(p, '?'); return 1;
    case 'c':
        if (in_b) {
            p->stop = true;
            return 1;
        }
        break;
    case 'x': {
        int v = 0, digits = 0, h;
        while (digits < 2 && (h = pf_hex(s[1 + digits])) >= 0) {
            v = v * 16 + h;
            ++digits;
        }
        if (!digits) {
            break;
        }
        pf_addc(p, (char)v);
        return 1 + (size_t)digits;
    }
    case 'u':
    case 'U': {
        int max = c == 'u' ? 4 : 8;
        uint32_t v = 0;
        int digits = 0, h;
        while (digits < max && (h = pf_hex(s[1 + digits])) >= 0) {
            v = v * 16 + (uint32_t)h;
            ++digits;
        }
        if (!digits) {
            break;
        }
        pf_utf8(p, v);
        return 1 + (size_t)digits;
    }
    default:
        if (c >= '0' && c <= '7') { // \NNN, in %b \0NNN
            size_t i = 0;
            int max = 3;
            if (in_b && c == '0') {
                i = 1;
            }
            int v = 0, digits = 0;
            while (digits < max && s[i] >= '0' && s[i] <= '7') {
                v = v * 8 + (s[i] - '0');
                ++i;
                ++digits;
            }
            pf_addc(p, (char)v);
            return i;
        }
        break;
    }
    pf_addc(p, '\\'); // not an escape: kept as it is
    if (c) {
        pf_addc(p, c);
        return 1;
    }
    return 0;
}

size_t printf_echo_escapes(char* restrict out, Str text, bool* restrict stop, Arena* restrict scratch)
{
    Printf p = {.scratch = scratch};
    for (const char* s = text.value; *s && !p.stop;) {
        if (*s != '\\') {
            pf_addc(&p, *s++);
        }
        else if (s[1] && strchr("\"'?1234567", s[1])) { // escapes in printf, not in echo
            pf_add(&p, s, 2);
            s += 2;
        }
        else {
            ++s;
            s += pf_escape(&p, s, true);
        }
    }
    *stop = p.stop;
    if (p.len) {
        memcpy(out, p.buf, p.len); // an escape is never longer than its text
    }
    return p.len;
}

[[nodiscard]]
static const char* pf_next_arg(Printf* restrict p)
{
    return p->next < p->argc ? p->args[p->next++].value : NULL;
}

/* pf_number
 * An argument as a number, like bash: 0x hex, 0 octal, 'c or "c is the character's code.
 * An invalid number is an error (status 1), what was read so far is used.
 */
[[nodiscard]]
static long long pf_number(Printf* restrict p, const char* restrict arg, bool* restrict is_unsigned_big,
                           unsigned long long* restrict big)
{
    *is_unsigned_big = false;
    if (!arg || !*arg) {
        return 0;
    }
    if (arg[0] == '\'' || arg[0] == '"') {
        return (unsigned char)arg[1];
    }
    errno = 0;
    char* end;
    long long v = strtoll(arg, &end, 0);
    if (errno == ERANGE && arg[0] != '-') { // larger than a long long: as unsigned
        errno = 0;
        *big = strtoull(arg, &end, 0);
        *is_unsigned_big = true;
    }
    while (*end == ' ' || *end == '\t') {
        ++end;
    }
    if (*end || end == arg) {
        tty_fprintln(stderr, "ncsh: printf: %s: invalid number", arg);
        p->status = 1;
    }
    else if (errno == ERANGE) {
        tty_fprintln(stderr, "ncsh: printf: warning: %s: Numerical result out of range", arg);
        p->status = 1;
    }
    return v;
}

[[nodiscard]]
static long double pf_float(Printf* restrict p, const char* restrict arg)
{
    if (!arg || !*arg) {
        return 0;
    }
    if (arg[0] == '\'' || arg[0] == '"') {
        return (unsigned char)arg[1];
    }
    char* end;
    long double v = strtold(arg, &end);
    if (*end || end == arg) {
        tty_fprintln(stderr, "ncsh: printf: %s: invalid number", arg);
        p->status = 1;
    }
    return v;
}

/* pf_quote
 * %q: the argument quoted so the shell reads it back as the same word, with backslashes like bash.
 */
static void pf_quote(Printf* restrict q, const char* restrict s)
{
    if (!*s) {
        pf_add(q, "''", 2);
        return;
    }
    bool control = false;
    for (const char* c = s; *c; ++c) {
        control |= (unsigned char)*c < 0x20 || *c == 0x7f;
    }
    if (control) { // $'...' with escapes
        pf_add(q, "$'", 2);
        for (const char* c = s; *c; ++c) {
            unsigned char u = (unsigned char)*c;
            switch (u) {
            case '\n': pf_add(q, "\\n", 2); break;
            case '\t': pf_add(q, "\\t", 2); break;
            case '\r': pf_add(q, "\\r", 2); break;
            case '\'': pf_add(q, "\\'", 2); break;
            case '\\': pf_add(q, "\\\\", 2); break;
            default:
                if (u < 0x20 || u == 0x7f) {
                    char oct[8];
                    int n = snprintf(oct, sizeof(oct), "\\%03o", u);
                    pf_add(q, oct, (size_t)n);
                }
                else {
                    pf_addc(q, *c);
                }
            }
        }
        pf_addc(q, '\'');
        return;
    }
    for (const char* c = s; *c; ++c) {
        if (!strchr("abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789_@%+=:,./-", *c) ||
            (c == s && *c == '~')) {
            pf_addc(q, '\\');
        }
        pf_addc(q, *c);
    }
}

/* PF_FORMAT
 * Format value with spec into p's output, in a buffer as big as it needs: widths like %070000d are fine.
 */
#define PF_FORMAT(p, spec, value)                                                                                      \
    do {                                                                                                               \
        int need_ = snprintf(NULL, 0, spec, value);                                                                    \
        if (need_ > 0) {                                                                                               \
            char* buf_ = arena_malloc((p)->scratch, (size_t)need_ + 1, char);                                          \
            snprintf(buf_, (size_t)need_ + 1, spec, value);                                                            \
            pf_add(p, buf_, (size_t)need_);                                                                            \
        }                                                                                                              \
    } while (0)

/* pf_time
 * %(FORMAT)T: a time in seconds as strftime writes it. -1, or no argument, is now, and -2 when the shell started.
 * Returns: the text (allocated in scratch).
 */
[[nodiscard]]
static const char* pf_time(Printf* restrict p, const char* restrict format, size_t len)
{
    bool big;
    unsigned long long bigv;
    const char* arg = pf_next_arg(p);
    long long when = arg && *arg ? pf_number(p, arg, &big, &bigv) : -1;
    time_t t = when == -1 ? time(NULL) : when == -2 ? (time_t)p->shell->start_time : (time_t)when;

    // TZ is the shell's variable, exported or not
    Var* tz = vars_get(p->shell->vars, Str_Lit("TZ"));
    const char* env = getenv("TZ");
    char* old = env ? strdup(env) : NULL;
    bool own = tz && tz->type == V_STR && (!env || strcmp(env, tz->val.s.value));
    if (own) {
        setenv("TZ", tz->val.s.value, 1);
    }
    tzset();
    struct tm tm;
    char* spec = arena_malloc(p->scratch, len + 2, char); // a blank more: an empty result isn't a full buffer
    memcpy(spec, format, len);
    spec[len] = ' ';
    size_t size = len * 8 + 256, n = 0;
    char* out = arena_malloc(p->scratch, size, char);
    if (localtime_r(&t, &tm)) {
        while (!(n = strftime(out, size, len ? spec : "%X ", &tm)) && size < ((size_t)1 << 20)) {
            size *= 2;
            out = arena_malloc(p->scratch, size, char);
        }
    }
    out[n ? n - 1 : 0] = 0;
    if (own) {
        (void)(old ? setenv("TZ", old, 1) : unsetenv("TZ"));
        tzset();
    }
    free(old);
    return out;
}

/* pf_format
 * Process the format once. Returns: the number of conversions that took arguments.
 */
static size_t pf_format(Printf* restrict p, const char* restrict f)
{
    size_t used = 0;
    for (size_t i = 0; f[i] && !p->stop; ++i) {
        if (f[i] == '\\') {
            i += pf_escape(p, f + i + 1, false);
            continue;
        }
        if (f[i] != '%') {
            pf_addc(p, f[i]);
            continue;
        }
        if (f[i + 1] == '%') {
            pf_addc(p, '%');
            ++i;
            continue;
        }

        // %[flags][width][.precision][length]conversion
        char spec[64];
        size_t n = 0;
        spec[n++] = '%';
        size_t k = i + 1;
        while (f[k] && strchr("-+ #0", f[k]) && n < 10) {
            spec[n++] = f[k++];
        }
        if (f[k] == '*') {
            bool big;
            unsigned long long ignored;
            long long w = pf_number(p, pf_next_arg(p), &big, &ignored);
            ++used;
            n += (size_t)snprintf(spec + n, sizeof(spec) - n, "%d", (int)(w > 10000 ? 10000 : w < -10000 ? -10000 : w));
            ++k;
        }
        else {
            while (f[k] >= '0' && f[k] <= '9' && n < 20) {
                spec[n++] = f[k++];
            }
        }
        if (f[k] == '.') {
            spec[n++] = f[k++];
            if (f[k] == '*') {
                bool big;
                unsigned long long ignored;
                long long prec = pf_number(p, pf_next_arg(p), &big, &ignored);
                ++used;
                n += (size_t)snprintf(spec + n, sizeof(spec) - n, "%d", (int)(prec > 10000 ? 10000 : prec < 0 ? 0 : prec));
                ++k;
            }
            else {
                while (f[k] >= '0' && f[k] <= '9' && n < 30) {
                    spec[n++] = f[k++];
                }
            }
        }
        while (f[k] && strchr("hlLjzt", f[k])) { // length modifiers: ignored, numbers are always 64 bit
            ++k;
        }
        if (f[k] == '(') { // %(FORMAT)T
            int depth = 1;
            size_t e = k + 1;
            for (; f[e] && depth; ++e) {
                depth += (f[e] == '(') - (f[e] == ')');
            }
            if (!depth && f[e] == 'T') {
                const char* text = pf_time(p, f + k + 1, e - k - 2);
                ++used;
                spec[n] = 's';
                spec[n + 1] = 0;
                PF_FORMAT(p, spec, text);
                i = e;
                continue;
            }
        }
        char conv = f[k];
        if (!conv) {
            pf_add(p, f + i, k - i);
            break;
        }
        i = k;

        switch (conv) {
        case 'd':
        case 'i': {
            bool big;
            unsigned long long bigv;
            long long v = pf_number(p, pf_next_arg(p), &big, &bigv);
            ++used;
            memcpy(spec + n, "lld", 4);
            PF_FORMAT(p, spec, v);
            break;
        }
        case 'o':
        case 'u':
        case 'x':
        case 'X': {
            bool big;
            unsigned long long bigv;
            long long v = pf_number(p, pf_next_arg(p), &big, &bigv);
            ++used;
            spec[n] = 'l';
            spec[n + 1] = 'l';
            spec[n + 2] = conv;
            spec[n + 3] = 0;
            PF_FORMAT(p, spec, big ? bigv : (unsigned long long)v);
            break;
        }
        case 'e':
        case 'E':
        case 'f':
        case 'F':
        case 'g':
        case 'G':
        case 'a':
        case 'A': {
            long double v = pf_float(p, pf_next_arg(p));
            ++used;
            spec[n] = 'L';
            spec[n + 1] = conv;
            spec[n + 2] = 0;
            PF_FORMAT(p, spec, v);
            break;
        }
        case 'c': {
            const char* arg = pf_next_arg(p);
            ++used;
            if ((!arg || !*arg) && n == 1) { // like bash: a missing argument is a NUL character
                pf_add(p, "", 1);
                continue;
            }
            char one[2] = {arg ? arg[0] : 0, 0};
            spec[n] = 's';
            spec[n + 1] = 0;
            PF_FORMAT(p, spec, one);
            break;
        }
        case 's':
        case 'b':
        case 'q': {
            const char* arg = pf_next_arg(p);
            ++used;
            if (!arg) {
                arg = "";
            }
            if (conv != 's') { // the converted text, then the width and precision of %s
                Printf inner = {.scratch = p->scratch};
                if (conv == 'b') {
                    for (size_t a = 0; arg[a] && !inner.stop; ++a) {
                        if (arg[a] == '\\') {
                            a += pf_escape(&inner, arg + a + 1, true);
                        }
                        else {
                            pf_addc(&inner, arg[a]);
                        }
                    }
                }
                else {
                    pf_quote(&inner, arg);
                }
                arg = inner.buf ? inner.buf : "";
                if (inner.stop) { // \c: this argument's text up to it, then no more output
                    spec[n] = 's';
                    spec[n + 1] = 0;
                    PF_FORMAT(p, spec, arg);
                    p->stop = true;
                    return used;
                }
            }
            spec[n] = 's';
            spec[n + 1] = 0;
            PF_FORMAT(p, spec, arg);
            break;
        }
        default:
            tty_fprintln(stderr, "ncsh: printf: `%c': invalid format character", conv);
            p->status = 1;
            p->stop = true;
            return used;
        }
    }
    return used;
}

int printf_builtin(Str* restrict argv, size_t argc, Shell* restrict shell, Arena* restrict scratch)
{
    size_t i = 1;
    Str var = {0};
    if (i < argc && !strcmp(argv[i].value, "-v")) {
        if (i + 2 >= argc) { // printf -v VAR without a format
            tty_fprintln(stderr, "ncsh: printf: usage: printf [-v var] format [arguments]");
            return 2;
        }
        var = argv[i + 1];
        i += 2;
    }
    if (i < argc && !strcmp(argv[i].value, "--")) {
        ++i;
    }
    if (i >= argc) {
        tty_fprintln(stderr, "ncsh: printf: usage: printf [-v var] format [arguments]");
        return 2;
    }

    Printf p = {.scratch = scratch, .args = argv + i + 1, .argc = argc - i - 1, .shell = shell};
    const char* format = argv[i].value;
    do {
        size_t before = p.next;
        size_t used = pf_format(&p, format);
        if (!used || p.next == before) {
            break; // no conversions take arguments: once
        }
    } while (p.next < p.argc && !p.stop);

    if (var.value) {
        Str value = {.value = p.buf ? p.buf : "", .length = p.len + 1};
        if (!word_attributes(var, &value, shell, scratch)) {
            return EXIT_FAILURE;
        }
        vars_set_str(shell, var, value);
        return p.status;
    }
    size_t written = 0;
    while (written < p.len) {
        ssize_t w = write(STDOUT_FILENO, p.buf + written, p.len - written);
        if (w <= 0) {
            if (w < 0 && errno == EINTR) {
                continue;
            }
            return 1;
        }
        written += (size_t)w;
    }
    return p.status;
}
