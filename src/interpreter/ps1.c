/* Copyright ncsh (C) by Alex Eski 2027 */
/* ps1.c: the escapes of bash's prompts. See ps1.h. */

#define _POSIX_C_SOURCE 200809L

#include <limits.h>
#include <pwd.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#include "../defines.h"
#include "../io/bestline.h"
#include "../vars.h"
#include "jobs.h"
#include "ps1.h"
#include "word.h"

typedef struct {
    char* buf;
    size_t len;
    size_t cap;
    Arena* scratch;
} Ps1;

static void ps1_add(Ps1* restrict p, const char* restrict s, size_t n)
{
    if (p->len + n + 1 > p->cap) {
        size_t capacity = (p->len + n + 1) * 2;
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

/* ps1_add_name
 * Text that isn't the prompt's own, like a directory: a $ in it isn't expanded.
 */
static void ps1_add_name(Ps1* restrict p, const char* restrict s, bool expanded)
{
    for (; *s; ++s) {
        if (expanded && strchr("$`\\", *s)) {
            ps1_add(p, "\\", 1);
        }
        ps1_add(p, s, 1);
    }
}

static void ps1_add_time(Ps1* restrict p, const char* restrict format)
{
    char buf[256];
    time_t now = time(NULL);
    struct tm tm;
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wformat-nonliteral"
    size_t n = localtime_r(&now, &tm) ? strftime(buf, sizeof(buf), format, &tm) : 0;
#pragma GCC diagnostic pop
    ps1_add(p, buf, n);
}

/* ps1_directory
 * \w: the current directory with ~ for $HOME, and only its last $PROMPT_DIRTRIM parts when that's set.
 * \W: its last part.
 */
static void ps1_directory(Ps1* restrict p, Shell* restrict shell, bool last, bool expanded)
{
    char cwd[PATH_MAX];
    const char* pwd = getenv("PWD");
    if (pwd && *pwd == '/' && strlen(pwd) < sizeof(cwd)) {
        memcpy(cwd, pwd, strlen(pwd) + 1);
    }
    else if (!getcwd(cwd, sizeof(cwd))) {
        return;
    }
    const char* home = getenv("HOME");
    size_t home_len = home ? strlen(home) : 0;
    char* dir = cwd;
    if (home_len > 1 && !strncmp(cwd, home, home_len) && (!cwd[home_len] || cwd[home_len] == '/')) {
        dir = cwd + home_len - 1;
        *dir = '~';
    }
    if (last) {
        char* slash = strrchr(dir, '/');
        ps1_add_name(p, slash && slash[1] ? slash + 1 : dir, expanded);
        return;
    }

    Var* var = vars_get(shell->vars, Str_Lit("PROMPT_DIRTRIM"));
    long trim = var && var->type == V_STR ? strtol(var->val.s.value, NULL, 10) : 0;
    char* start = dir + strlen(dir);
    char* first = *dir == '~' ? dir + 1 : dir; // where the parts start
    for (long i = 0; i < trim && start > first; ++i) {
        while (start > first && *--start != '/')
            ;
    }
    if (trim > 0 && start > first) {
        ps1_add(p, dir, (size_t)(first - dir));
        ps1_add(p, *dir == '~' ? "/..." : "...", *dir == '~' ? 4 : 3);
        dir = start;
    }
    ps1_add_name(p, dir, expanded);
}

static void ps1_number(Ps1* restrict p, unsigned long long n)
{
    char buf[32];
    ps1_add(p, buf, (size_t)snprintf(buf, sizeof(buf), "%llu", n));
}

/* ps1_escape
 * The escape after a backslash, s[0]. Returns: how many characters it has, 0 when it isn't one.
 */
[[nodiscard]]
static size_t ps1_escape(Ps1* restrict p, const char* restrict s, Shell* restrict shell, bool expanded)
{
    switch (s[0]) {
    case 'a': ps1_add(p, "\a", 1); return 1;
    case 'e': ps1_add(p, "\033", 1); return 1;
    case 'n': ps1_add(p, "\n", 1); return 1;
    case 'r': ps1_add(p, "\r", 1); return 1;
    case '[':
    case ']': return 1;
    case '\\': ps1_add(p, "\\", 1); return 1;
    case '$':
        ps1_add(p, geteuid() ? (expanded ? "\\$" : "$") : "#", geteuid() && expanded ? 2 : 1);
        return 1;
    case 'd': ps1_add_time(p, "%a %b %d"); return 1;
    case 't': ps1_add_time(p, "%H:%M:%S"); return 1;
    case 'T': ps1_add_time(p, "%I:%M:%S"); return 1;
    case '@': ps1_add_time(p, "%I:%M %p"); return 1;
    case 'A': ps1_add_time(p, "%H:%M"); return 1;
    case 'D': { // \D{format}, without one the time
        const char* end = s[1] == '{' ? strchr(s, '}') : NULL;
        if (!end) {
            return 0;
        }
        size_t n = (size_t)(end - s) - 2;
        char* format = arena_malloc(p->scratch, n + 1, char);
        memcpy(format, s + 2, n);
        ps1_add_time(p, n ? format : "%X");
        return n + 3;
    }
    case 'u': {
        const struct passwd* pw = getpwuid(geteuid());
        ps1_add_name(p, pw ? pw->pw_name : "I have no name!", expanded);
        return 1;
    }
    case 'h':
    case 'H': {
        char host[256] = {0};
        (void)gethostname(host, sizeof(host) - 1);
        if (s[0] == 'h') {
            host[strcspn(host, ".")] = 0;
        }
        ps1_add_name(p, host, expanded);
        return 1;
    }
    case 's': {
        const char* name = shell->name.value ? shell->name.value : "ncsh";
        const char* slash = strrchr(name, '/');
        ps1_add_name(p, slash ? slash + 1 : name, expanded);
        return 1;
    }
    case 'l': {
        const char* tty = ttyname(STDIN_FILENO);
        const char* slash = tty ? strrchr(tty, '/') : NULL;
        ps1_add_name(p, slash ? slash + 1 : "tty", expanded);
        return 1;
    }
    case 'v':
    case 'V': ps1_add(p, NCSH_VERSION, strlen(NCSH_VERSION)); return 1;
    case 'j': ps1_number(p, jobs_count(&shell->pcs)); return 1;
    case '!': ps1_number(p, bestlineHistoryCount() + 1ULL); return 1;
    case '#': ps1_number(p, shell->command_number + 1ULL); return 1;
    case 'w':
    case 'W': ps1_directory(p, shell, s[0] == 'W', expanded); return 1;
    default:
        if (s[0] >= '0' && s[0] <= '7') {
            unsigned value = 0;
            size_t n = 0;
            for (; n < 3 && s[n] >= '0' && s[n] <= '7'; ++n) {
                value = value * 8 + (unsigned)(s[n] - '0');
            }
            char c = (char)value;
            ps1_add(p, &c, c ? 1 : 0);
            return n;
        }
        return 0;
    }
}

Str ps1_expand(Str text, Shell* restrict shell, Arena* restrict scratch)
{
    Ps1 p = {.scratch = scratch};
    ps1_add(&p, "", 0);
    bool expanded = shell->shopt[SHOPT_PROMPTVARS];
    for (const char* s = text.value ? text.value : ""; *s;) {
        size_t n = *s == '\\' ? ps1_escape(&p, s + 1, shell, expanded) : 0;
        if (!n) {
            ps1_add(&p, s, 1);
        }
        s += n + 1;
    }
    Str decoded = {.value = p.buf, .length = p.len + 1};
    if (!expanded || !strpbrk(p.buf, "$`\\")) {
        return decoded;
    }
    int status = shell->status; // $? in the prompt, and after it, is the last command's
    Str* result = word_expand_heredoc(decoded, shell, scratch);
    shell->status = status;
    return result ? *result : decoded;
}
