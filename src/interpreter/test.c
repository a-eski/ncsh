/* Copyright ncsh (C) by Alex Eski 2025 */
/* test.c: the test and [ builtins, following POSIX and bash's test.c: with up to 4 arguments the result depends on
 * the number of arguments (so [ -n ] and [ = ] are strings, not operators), longer expressions use -a, -o, ! and ( ).
 */

#define _POSIX_C_SOURCE 200809L
#define _XOPEN_SOURCE 700

#include <errno.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include "../ttyio/ttyio.h"
#include "test.h"

typedef struct {
    Str* argv;
    size_t argc;
    size_t pos;
    bool error;
} Test;

static const char* unary_ops[] = {"-a", "-b", "-c", "-d", "-e", "-f", "-g", "-h", "-k", "-L", "-n", "-N", "-O",
                                  "-p", "-r", "-s", "-S", "-t", "-u", "-w", "-x", "-z", "-G", "-v"};

bool (*test_var_is_set)(const char* name) = NULL;
static const char* binary_ops[] = {"=",   "==",  "!=",  "<",   ">",   "-eq", "-ne", "-lt",
                                   "-le", "-gt", "-ge", "-nt", "-ot", "-ef"};

bool test_is_unary(const char* restrict op)
{
    for (size_t i = 0; i < sizeof(unary_ops) / sizeof(unary_ops[0]); ++i) {
        if (!strcmp(op, unary_ops[i])) {
            return true;
        }
    }
    return false;
}

bool test_is_binary(const char* restrict op)
{
    for (size_t i = 0; i < sizeof(binary_ops) / sizeof(binary_ops[0]); ++i) {
        if (!strcmp(op, binary_ops[i])) {
            return true;
        }
    }
    return false;
}

/* test_integer
 * Blanks, an optional sign, and digits, like bash. Returns: false when s isn't an integer.
 */
[[nodiscard]]
static bool test_integer(const char* restrict s, long long* restrict out)
{
    while (*s == ' ' || *s == '\t') {
        ++s;
    }
    bool negative = *s == '-';
    if (*s == '-' || *s == '+') {
        ++s;
    }
    if (*s < '0' || *s > '9') {
        return false;
    }
    unsigned long long n = 0;
    while (*s >= '0' && *s <= '9') {
        n = n * 10 + (unsigned long long)(*s - '0');
        ++s;
    }
    while (*s == ' ' || *s == '\t') {
        ++s;
    }
    if (*s) {
        return false;
    }
    *out = negative ? (long long)(0 - n) : (long long)n;
    return true;
}

int test_unary(const char* restrict op, const char* restrict arg)
{
    struct stat st;
    char c = op[1];
    if (c == 'n') {
        return *arg ? 0 : 1;
    }
    if (c == 'z') {
        return *arg ? 1 : 0;
    }
    if (c == 'v') { // -v NAME, -v NAME[sub]: the variable is set (the shell answers, exec.c)
        return test_var_is_set && test_var_is_set(arg) ? 0 : 1;
    }
    if (c == 't') {
        long long fd;
        return test_integer(arg, &fd) && fd >= 0 && fd <= INT32_MAX && isatty((int)fd) ? 0 : 1;
    }
    if (c == 'h' || c == 'L') {
        return !lstat(arg, &st) && S_ISLNK(st.st_mode) ? 0 : 1;
    }
    if (c == 'r') {
        return !access(arg, R_OK) ? 0 : 1;
    }
    if (c == 'w') {
        return !access(arg, W_OK) ? 0 : 1;
    }
    if (c == 'x') {
        return !access(arg, X_OK) ? 0 : 1;
    }

    if (stat(arg, &st)) {
        return 1;
    }
    switch (c) {
    case 'a':
    case 'e': return 0;
    case 'b': return S_ISBLK(st.st_mode) ? 0 : 1;
    case 'c': return S_ISCHR(st.st_mode) ? 0 : 1;
    case 'd': return S_ISDIR(st.st_mode) ? 0 : 1;
    case 'f': return S_ISREG(st.st_mode) ? 0 : 1;
    case 'g': return st.st_mode & S_ISGID ? 0 : 1;
    case 'k': return st.st_mode & S_ISVTX ? 0 : 1;
    case 'p': return S_ISFIFO(st.st_mode) ? 0 : 1;
    case 's': return st.st_size > 0 ? 0 : 1;
    case 'S': return S_ISSOCK(st.st_mode) ? 0 : 1;
    case 'u': return st.st_mode & S_ISUID ? 0 : 1;
    case 'O': return st.st_uid == geteuid() ? 0 : 1;
    case 'G': return st.st_gid == getegid() ? 0 : 1;
    case 'N':
        return st.st_mtim.tv_sec > st.st_atim.tv_sec ||
                       (st.st_mtim.tv_sec == st.st_atim.tv_sec && st.st_mtim.tv_nsec > st.st_atim.tv_nsec)
                   ? 0
                   : 1;
    default: return 1;
    }
}

[[nodiscard]]
static bool test_newer(const char* restrict a, const char* restrict b)
{
    struct stat sa, sb;
    bool has_a = !stat(a, &sa), has_b = !stat(b, &sb);
    if (!has_a) {
        return false;
    }
    if (!has_b) {
        return true;
    }
    return sa.st_mtim.tv_sec > sb.st_mtim.tv_sec ||
           (sa.st_mtim.tv_sec == sb.st_mtim.tv_sec && sa.st_mtim.tv_nsec > sb.st_mtim.tv_nsec);
}

int test_binary(const char* restrict op, const char* restrict a, const char* restrict b)
{
    if (!strcmp(op, "=") || !strcmp(op, "==")) {
        return strcmp(a, b) ? 1 : 0;
    }
    if (!strcmp(op, "!=")) {
        return strcmp(a, b) ? 0 : 1;
    }
    if (!strcmp(op, "<")) {
        return strcmp(a, b) < 0 ? 0 : 1;
    }
    if (!strcmp(op, ">")) {
        return strcmp(a, b) > 0 ? 0 : 1;
    }
    if (!strcmp(op, "-nt")) {
        return test_newer(a, b) ? 0 : 1;
    }
    if (!strcmp(op, "-ot")) {
        return test_newer(b, a) ? 0 : 1;
    }
    if (!strcmp(op, "-ef")) {
        struct stat sa, sb;
        return !stat(a, &sa) && !stat(b, &sb) && sa.st_dev == sb.st_dev && sa.st_ino == sb.st_ino ? 0 : 1;
    }

    long long x, y;
    if (!test_integer(a, &x)) {
        tty_fprintln(stderr, "ncsh: test: %s: integer expression expected", a);
        return 2;
    }
    if (!test_integer(b, &y)) {
        tty_fprintln(stderr, "ncsh: test: %s: integer expression expected", b);
        return 2;
    }
    bool r;
    switch (op[1] == 'e' ? (op[2] == 'q' ? 'e' : 'E') : op[1]) {
    case 'e': r = x == y; break;       // -eq
    case 'n': r = x != y; break;       // -ne
    case 'l': r = op[2] == 't' ? x < y : x <= y; break;
    case 'g': r = op[2] == 't' ? x > y : x >= y; break;
    default: r = false; break;
    }
    return r ? 0 : 1;
}

/* Expressions with more than 4 arguments: -o has the lowest precedence, then -a, then !, then primaries */

static int test_or(Test* restrict t);

[[nodiscard]]
static const char* test_arg(Test* restrict t, size_t offset)
{
    return t->pos + offset < t->argc ? t->argv[t->pos + offset].value : NULL;
}

[[nodiscard]]
static int test_primary(Test* restrict t)
{
    const char* a = test_arg(t, 0);
    if (!a) {
        tty_fprintln(stderr, "ncsh: test: argument expected");
        t->error = true;
        return 2;
    }
    if (!strcmp(a, "(")) {
        ++t->pos;
        int r = test_or(t);
        const char* close = test_arg(t, 0);
        if (!close || strcmp(close, ")")) {
            tty_fprintln(stderr, "ncsh: test: ')' expected");
            t->error = true;
            return 2;
        }
        ++t->pos;
        return r;
    }
    const char* b = test_arg(t, 1);
    const char* c = test_arg(t, 2);
    if (b && c && test_is_binary(b)) {
        t->pos += 3;
        int r = test_binary(b, a, c);
        t->error |= r == 2;
        return r;
    }
    if (b && test_is_unary(a)) {
        t->pos += 2;
        return test_unary(a, b);
    }
    ++t->pos;
    return *a ? 0 : 1;
}

[[nodiscard]]
static int test_not(Test* restrict t)
{
    const char* a = test_arg(t, 0);
    if (a && !strcmp(a, "!") && test_arg(t, 1)) {
        ++t->pos;
        int r = test_not(t);
        return r == 2 ? 2 : !r;
    }
    return test_primary(t);
}

[[nodiscard]]
static int test_and(Test* restrict t)
{
    int r = test_not(t);
    while (!t->error && test_arg(t, 0) && !strcmp(test_arg(t, 0), "-a")) {
        ++t->pos;
        int r2 = test_not(t);
        r = r == 0 && r2 == 0 ? 0 : (r == 2 || r2 == 2 ? 2 : 1);
    }
    return r;
}

static int test_or(Test* restrict t)
{
    int r = test_and(t);
    while (!t->error && test_arg(t, 0) && !strcmp(test_arg(t, 0), "-o")) {
        ++t->pos;
        int r2 = test_and(t);
        r = r == 0 || r2 == 0 ? 0 : (r == 2 || r2 == 2 ? 2 : 1);
    }
    return r;
}

/* test_n
 * The POSIX rules for n arguments starting at args.
 */
[[nodiscard]]
static int test_n(Str* restrict args, size_t n)
{
    switch (n) {
    case 0:
        return 1;
    case 1:
        return *args[0].value ? 0 : 1;
    case 2:
        if (!strcmp(args[0].value, "!")) {
            return *args[1].value ? 1 : 0;
        }
        if (test_is_unary(args[0].value)) {
            return test_unary(args[0].value, args[1].value);
        }
        tty_fprintln(stderr, "ncsh: test: %s: unary operator expected", args[0].value);
        return 2;
    case 3:
        if (test_is_binary(args[1].value)) {
            return test_binary(args[1].value, args[0].value, args[2].value);
        }
        if (!strcmp(args[1].value, "-a")) {
            return *args[0].value && *args[2].value ? 0 : 1;
        }
        if (!strcmp(args[1].value, "-o")) {
            return *args[0].value || *args[2].value ? 0 : 1;
        }
        if (!strcmp(args[0].value, "!")) {
            int r = test_n(args + 1, 2);
            return r == 2 ? 2 : !r;
        }
        if (!strcmp(args[0].value, "(") && !strcmp(args[2].value, ")")) {
            return *args[1].value ? 0 : 1;
        }
        tty_fprintln(stderr, "ncsh: test: %s: binary operator expected", args[1].value);
        return 2;
    case 4:
        if (!strcmp(args[0].value, "!")) {
            int r = test_n(args + 1, 3);
            return r == 2 ? 2 : !r;
        }
        if (!strcmp(args[0].value, "(") && !strcmp(args[3].value, ")")) {
            return test_n(args + 1, 2);
        }
        break;
    default:
        break;
    }

    Test t = {.argv = args, .argc = n};
    int r = test_or(&t);
    if (!t.error && t.pos < t.argc) {
        tty_fprintln(stderr, "ncsh: test: too many arguments");
        return 2;
    }
    return t.error ? 2 : r;
}

int test_builtin(Str* restrict argv, size_t argc)
{
    size_t n = argc - 1;
    if (!strcmp(argv[0].value, "[")) {
        if (!n || strcmp(argv[argc - 1].value, "]")) {
            tty_fprintln(stderr, "ncsh: [: missing `]'");
            return 2;
        }
        --n;
    }
    return test_n(argv + 1, n);
}
