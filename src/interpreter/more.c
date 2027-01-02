/* Copyright ncsh (C) by Alex Eski 2027 */
/* more.c: more of bash's builtins. See more.h. */

#define _POSIX_C_SOURCE 200809L
#ifndef _DEFAULT_SOURCE
#define _DEFAULT_SOURCE // RLIMIT_NPROC and the other limits that aren't POSIX
#endif

#include <errno.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/resource.h>
#include <sys/stat.h>
#include <sys/times.h>
#include <unistd.h>

#include "../ttyio/ttyio.h"
#include "../vars.h"
#include "arith.h"
#include "builtins.h"
#include "more.h"

/* umask */

/* umask_symbolic
 * u=rwx,g=rx,o= and the like: changes what the mask allows. Returns: false when text isn't valid (printed).
 */
[[nodiscard]]
static bool umask_symbolic(const char* restrict text, mode_t* restrict mask)
{
    mode_t allowed = ~*mask & 0777;
    const char* c = text;
    while (true) {
        mode_t who = 0;
        for (; *c && strchr("ugoa", *c); ++c) {
            who |= *c == 'u' ? 0700 : *c == 'g' ? 0070 : *c == 'o' ? 0007 : 0777;
        }
        who = who ? who : 0777;
        char op = *c;
        if (!op || !strchr("+-=", op)) {
            tty_fprintln(stderr, "ncsh: umask: `%c': invalid symbolic mode operator", op ? op : ' ');
            return false;
        }
        mode_t bits = 0;
        for (++c; *c && strchr("rwxX", *c); ++c) {
            bits |= *c == 'r' ? 0444 : *c == 'w' ? 0222 : *c == 'x' || (allowed & 0111) ? 0111 : 0;
        }
        if (!bits && *c && strchr("ugo", *c)) { // o=g: what the group can do
            bits = allowed >> (*c == 'u' ? 6 : *c == 'g' ? 3 : 0) & 7;
            bits = bits << 6 | bits << 3 | bits;
            ++c;
        }
        bits &= who;
        allowed = op == '+' ? allowed | bits : op == '-' ? allowed & ~bits : (allowed & ~who) | bits;
        if (*c == ',') {
            if (!*++c) {
                tty_fprintln(stderr, "ncsh: umask: `,': invalid symbolic mode character");
                return false;
            }
        }
        else if (*c && !strchr("+-=", *c)) {
            tty_fprintln(stderr, "ncsh: umask: `%c': invalid symbolic mode character", *c);
            return false;
        }
        if (!*c) {
            *mask = ~allowed & 0777;
            return true;
        }
    }
}

/* more_umask
 * umask [-p] [-S] [MODE]: show or set which permissions new files don't get.
 */
[[nodiscard]]
static int more_umask(Str* restrict argv, size_t argc)
{
    bool as_command = false, symbolic = false;
    size_t i = 1;
    for (; i < argc && argv[i].value[0] == '-' && argv[i].value[1]; ++i) {
        if (estrcmp(argv[i], Str_Lit("--"))) {
            ++i;
            break;
        }
        for (const char* c = argv[i].value + 1; *c; ++c) {
            if (*c != 'p' && *c != 'S') {
                tty_fprintln(stderr, "ncsh: umask: -%c: invalid option", *c);
                return 2;
            }
            as_command |= *c == 'p';
            symbolic |= *c == 'S';
        }
    }

    mode_t mask = umask(0);
    umask(mask);
    if (i < argc) {
        const char* text = argv[i].value;
        if (*text >= '0' && *text <= '9') {
            char* end;
            unsigned long v = strtoul(text, &end, 8);
            if (*end || v > 0777) {
                tty_fprintln(stderr, "ncsh: umask: %s: octal number out of range", text);
                return EXIT_FAILURE;
            }
            mask = (mode_t)v;
        }
        else if (!umask_symbolic(text, &mask)) {
            return EXIT_FAILURE;
        }
        umask(mask);
        if (!symbolic) {
            return EXIT_SUCCESS;
        }
    }

    if (as_command && i >= argc) {
        tty_print("%s", symbolic ? "umask -S " : "umask ");
    }
    if (symbolic) {
        for (int shift = 6; shift >= 0; shift -= 3) {
            mode_t allowed = ~mask >> shift;
            tty_print("%s%c=%s%s%s", shift < 6 ? "," : "", shift == 6 ? 'u' : shift ? 'g' : 'o', allowed & 4 ? "r" : "",
                   allowed & 2 ? "w" : "", allowed & 1 ? "x" : "");
        }
        tty_print("\n");
    }
    else {
        tty_println("%04o", (unsigned)mask);
    }
    return EXIT_SUCCESS;
}

/* ulimit */

static const struct {
    char letter;
    int resource; // -1 for the size of a pipe, which can't be changed
    rlim_t unit;
    const char* name;
    const char* unit_name; // NULL when it's a number of something
} limits[] = {
#ifdef RLIMIT_RTTIME
    {'R', RLIMIT_RTTIME, 1, "real-time non-blocking time", "microseconds"},
#endif
    {'c', RLIMIT_CORE, 1024, "core file size", "blocks"},
    {'d', RLIMIT_DATA, 1024, "data seg size", "kbytes"},
#ifdef RLIMIT_NICE
    {'e', RLIMIT_NICE, 1, "scheduling priority", NULL},
#endif
    {'f', RLIMIT_FSIZE, 1024, "file size", "blocks"},
#ifdef RLIMIT_SIGPENDING
    {'i', RLIMIT_SIGPENDING, 1, "pending signals", NULL},
#endif
#ifdef RLIMIT_MEMLOCK
    {'l', RLIMIT_MEMLOCK, 1024, "max locked memory", "kbytes"},
#endif
#ifdef RLIMIT_RSS
    {'m', RLIMIT_RSS, 1024, "max memory size", "kbytes"},
#endif
    {'n', RLIMIT_NOFILE, 1, "open files", NULL},
    {'p', -1, 512, "pipe size", "512 bytes"},
#ifdef RLIMIT_MSGQUEUE
    {'q', RLIMIT_MSGQUEUE, 1, "POSIX message queues", "bytes"},
#endif
#ifdef RLIMIT_RTPRIO
    {'r', RLIMIT_RTPRIO, 1, "real-time priority", NULL},
#endif
    {'s', RLIMIT_STACK, 1024, "stack size", "kbytes"},
    {'t', RLIMIT_CPU, 1, "cpu time", "seconds"},
#ifdef RLIMIT_NPROC
    {'u', RLIMIT_NPROC, 1, "max user processes", NULL},
#endif
#ifdef RLIMIT_AS
    {'v', RLIMIT_AS, 1024, "virtual memory", "kbytes"},
#endif
#ifdef RLIMIT_LOCKS
    {'x', RLIMIT_LOCKS, 1, "file locks", NULL},
#endif
};
constexpr size_t limits_count = sizeof(limits) / sizeof(limits[0]);

[[nodiscard]]
static int limit_print(size_t k, bool hard, bool label)
{
    struct rlimit r = {.rlim_cur = PIPE_BUF, .rlim_max = PIPE_BUF};
    if (limits[k].resource >= 0 && getrlimit(limits[k].resource, &r)) {
        tty_fprintln(stderr, "ncsh: ulimit: %s: cannot get limit: %s", limits[k].name, strerror(errno));
        return EXIT_FAILURE;
    }
    if (label) {
        char unit[48];
        snprintf(unit, sizeof(unit), "(%s%s-%c) ", limits[k].unit_name ? limits[k].unit_name : "",
                 limits[k].unit_name ? ", " : "", limits[k].letter);
        tty_print("%-20s %20s", limits[k].name, unit);
    }
    rlim_t v = hard ? r.rlim_max : r.rlim_cur;
    if (v == RLIM_INFINITY) {
        tty_println("unlimited");
    }
    else {
        tty_println("%llu", (unsigned long long)(v / limits[k].unit));
    }
    return EXIT_SUCCESS;
}

/* limit_set
 * Set the soft and the hard limit, or only one of them.
 */
[[nodiscard]]
static int limit_set(size_t k, Str text, bool soft, bool hard)
{
    struct rlimit r;
    if (limits[k].resource < 0 || getrlimit(limits[k].resource, &r)) {
        tty_fprintln(stderr, "ncsh: ulimit: %s: cannot modify limit: %s", limits[k].name,
                     limits[k].resource < 0 ? "Invalid argument" : strerror(errno));
        return EXIT_FAILURE;
    }
    rlim_t v;
    char* end;
    if (estrcmp(text, Str_Lit("unlimited"))) {
        v = RLIM_INFINITY;
    }
    else if (estrcmp(text, Str_Lit("hard"))) {
        v = r.rlim_max;
    }
    else if (estrcmp(text, Str_Lit("soft"))) {
        v = r.rlim_cur;
    }
    else {
        errno = 0;
        unsigned long long n = strtoull(text.value, &end, 10);
        if (*end || *text.value < '0' || *text.value > '9') {
            tty_fprintln(stderr, "ncsh: ulimit: %s: invalid number", text.value);
            return EXIT_FAILURE;
        }
        if (errno || n > RLIM_INFINITY / limits[k].unit) {
            tty_fprintln(stderr, "ncsh: ulimit: %s: limit out of range", text.value);
            return EXIT_FAILURE;
        }
        v = (rlim_t)n * limits[k].unit;
    }
    r.rlim_cur = soft ? v : r.rlim_cur;
    r.rlim_max = hard ? v : r.rlim_max;
    if (setrlimit(limits[k].resource, &r)) {
        tty_fprintln(stderr, "ncsh: ulimit: %s: cannot modify limit: %s", limits[k].name, strerror(errno));
        return EXIT_FAILURE;
    }
    return EXIT_SUCCESS;
}

/* more_ulimit
 * ulimit [-SHa] [-LETTER [LIMIT]]...: show or set the limits of the shell and what it runs. -f without a letter.
 */
[[nodiscard]]
static int more_ulimit(Str* restrict argv, size_t argc)
{
    bool soft = false, hard = false, all = false;
    struct {
        size_t limit;
        Str value;
    } wanted[32];
    size_t count = 0;
    size_t i = 1;
    for (; i < argc && argv[i].value[0] == '-' && argv[i].value[1]; ++i) {
        if (estrcmp(argv[i], Str_Lit("--"))) {
            ++i;
            break;
        }
        for (const char* c = argv[i].value + 1; *c; ++c) {
            if (*c == 'S' || *c == 'H' || *c == 'a') {
                soft |= *c == 'S';
                hard |= *c == 'H';
                all |= *c == 'a';
                continue;
            }
            size_t k = 0;
            while (k < limits_count && limits[k].letter != *c) {
                ++k;
            }
            if (k == limits_count) {
                tty_fprintln(stderr, "ncsh: ulimit: -%c: invalid option", *c);
                return 2;
            }
            if (count == sizeof(wanted) / sizeof(wanted[0])) {
                continue;
            }
            wanted[count].limit = k;
            wanted[count].value = (Str){0};
            if (!c[1] && i + 1 < argc && argv[i + 1].value[0] != '-') {
                wanted[count].value = argv[++i];
                ++count;
                break;
            }
            ++count;
        }
    }

    int status = EXIT_SUCCESS;
    if (all) {
        for (size_t k = 0; k < limits_count; ++k) {
            status |= limit_print(k, hard && !soft, true);
        }
        return status;
    }
    if (!count) {
        wanted[0].limit = 0;
        while (limits[wanted[0].limit].letter != 'f') {
            ++wanted[0].limit;
        }
        wanted[0].value = i < argc ? argv[i] : (Str){0};
        count = 1;
    }
    for (size_t k = 0; k < count && !status; ++k) {
        status = wanted[k].value.value
                     ? limit_set(wanted[k].limit, wanted[k].value, soft || !hard, hard || !soft)
                     : limit_print(wanted[k].limit, hard && !soft, count > 1);
    }
    return status;
}

/* more_times
 * times: the processor time of the shell, and of what it ran.
 */
[[nodiscard]]
static int more_times()
{
    struct tms t;
    long ticks = sysconf(_SC_CLK_TCK);
    if (times(&t) == (clock_t)-1 || ticks <= 0) {
        return EXIT_FAILURE;
    }
    const clock_t shown[] = {t.tms_utime, t.tms_stime, t.tms_cutime, t.tms_cstime};
    for (size_t i = 0; i < 4; ++i) {
        long ms = (long)shown[i] * 1000 / ticks;
        tty_print("%ldm%ld.%03lds%c", ms / 60000, ms / 1000 % 60, ms % 1000, i % 2 ? '\n' : ' ');
    }
    return EXIT_SUCCESS;
}

/* getopts */

/* more_getopts
 * getopts OPTSTRING NAME [ARG]...: the next option of the positional parameters, or of the ARGs, in NAME, its argument
 * in OPTARG. OPTIND is the next argument to look at. Status 1 when there are no more.
 */
[[nodiscard]]
static int more_getopts(Str* restrict argv, size_t argc, Shell* restrict shell)
{
    size_t first = argc > 1 && estrcmp(argv[1], Str_Lit("--")) ? 2 : 1;
    if (argc < first + 2) {
        tty_fprintln(stderr, "ncsh: getopts: usage: getopts optstring name [arg ...]");
        return 2;
    }
    const char* options = argv[first].value;
    Str name = argv[first + 1];
    bool from_args = argc > first + 2;
    Str* args = from_args ? argv + first + 2 : shell->params;
    size_t count = from_args ? argc - first - 2 : shell->params_count;

    bool silent = *options == ':';
    options += silent;
    const char* text = vars_str(shell->vars, Str_Lit("OPTIND")).value;
    long index = text ? strtol(text, NULL, 10) : 1;
    size_t at = index > 0 ? (size_t)index - 1 : 0;
    size_t pos = text && index > 0 ? shell->getopts_pos : 0;
    if (pos && (at >= count || pos >= strlen(args[at].value))) { // other arguments than the last time
        pos = 0;
    }

    char found[2] = "?";
    Str argument = {0};
    char letter = 0;
    int status = EXIT_SUCCESS;
    if (!pos && (at >= count || args[at].value[0] != '-' || !args[at].value[1])) {
        status = EXIT_FAILURE;
        at = at < count ? at : count;
    }
    else if (!pos && estrcmp(args[at], Str_Lit("--"))) {
        status = EXIT_FAILURE;
        ++at;
    }
    else {
        pos = pos ? pos : 1;
        letter = args[at].value[pos++];
        const char* option = letter == ':' ? NULL : strchr(options, letter);
        bool ended = !args[at].value[pos];
        bool report = !silent && !estrcmp(vars_str(shell->vars, Str_Lit("OPTERR")), Str_Lit("0"));
        static char error_letter[2]; // OPTARG for an error, with a : at the start of the options
        error_letter[0] = letter;
        found[0] = letter;
        if (!option) {
            found[0] = '?';
            if (silent) {
                argument = (Str){.value = error_letter, .length = 2};
            }
            if (report) {
                tty_fprintln(stderr, "%s: illegal option -- %c", shell->name.value ? shell->name.value : "ncsh",
                             letter);
            }
        }
        else if (option[1] == ':') {
            if (!ended) { // -bARG
                argument = Str_Get(args[at].value + pos);
            }
            else if (at + 1 < count) {
                argument = args[++at];
            }
            else {
                found[0] = silent ? ':' : '?';
                if (silent) {
                    argument = (Str){.value = error_letter, .length = 2};
                }
                if (report) {
                    tty_fprintln(stderr, "%s: option requires an argument -- %c",
                                 shell->name.value ? shell->name.value : "ncsh", letter);
                }
            }
            ended = true;
        }
        if (ended) {
            ++at;
            pos = 0;
        }
    }

    bool named = (*name.value >= 'a' && *name.value <= 'z') || (*name.value >= 'A' && *name.value <= 'Z') ||
                 *name.value == '_';
    for (const char* c = name.value; *c && named; ++c) {
        named = (*c >= 'a' && *c <= 'z') || (*c >= 'A' && *c <= 'Z') || (*c >= '0' && *c <= '9') || *c == '_';
    }
    bool stored = true;
    if (argument.value) {
        stored = vars_set_str(shell, Str_Lit("OPTARG"), argument);
    }
    else {
        stored = vars_unset(shell, Str_Lit("OPTARG"));
    }
    char number[32];
    int n = snprintf(number, sizeof(number), "%zu", at + 1);
    stored &= vars_set_str(shell, Str_Lit("OPTIND"), (Str){.value = number, .length = (size_t)n + 1});
    shell->getopts_pos = status ? 0 : pos;
    if (!named) {
        tty_fprintln(stderr, "ncsh: getopts: `%s': not a valid identifier", name.value);
        return EXIT_FAILURE;
    }
    stored &= vars_set_str(shell, name, (Str){.value = found, .length = 2});
    return stored ? status : EXIT_FAILURE;
}

/* more_let
 * let EXPRESSION...: like (( )) for each one, the status is the last one's.
 */
[[nodiscard]]
static int more_let(Str* restrict argv, size_t argc, Shell* restrict shell, Arena* restrict scratch)
{
    size_t first = argc > 1 && estrcmp(argv[1], Str_Lit("--")) ? 2 : 1;
    if (argc <= first) {
        tty_fprintln(stderr, "ncsh: let: expression expected");
        return EXIT_FAILURE;
    }
    int64_t v = 0;
    for (size_t i = first; i < argc; ++i) {
        if (!arith_eval(argv[i].value, argv[i].length - 1, shell, scratch, &v)) {
            return EXIT_FAILURE;
        }
    }
    return v ? EXIT_SUCCESS : EXIT_FAILURE;
}

/* hash */

typedef struct {
    Str name;
    Str path;
    unsigned hits;
} Hashed;

/* Hash_Table
 * The programs that were found in $PATH, in the order they ran. They're forgotten when PATH changes.
 */
typedef struct Hash_Table {
    char* env_path; // $PATH then
    Hashed* items;
    size_t count;
    size_t capacity;
} Hash_Table;

static void hash_remove(Hash_Table* restrict t, size_t i)
{
    free(t->items[i].name.value);
    free(t->items[i].path.value);
    memmove(t->items + i, t->items + i + 1, (t->count - i - 1) * sizeof(Hashed));
    --t->count;
}

/* hash_get
 * The shell's table, emptied when PATH is another one now.
 */
[[nodiscard]]
static Hash_Table* hash_get(Shell* restrict shell)
{
    if (!shell->hash) {
        shell->hash = heap_malloc(1, Hash_Table);
    }
    Hash_Table* t = shell->hash;
    const char* env_path = getenv("PATH");
    env_path = env_path ? env_path : "";
    if (!t->env_path || strcmp(t->env_path, env_path)) {
        while (t->count) {
            hash_remove(t, t->count - 1);
        }
        free(t->env_path);
        t->env_path = estrown(Str_Get((char*)env_path)).value;
    }
    return t;
}

[[nodiscard]]
static Hashed* hash_find(Hash_Table* restrict t, Str name)
{
    for (size_t i = 0; i < t->count; ++i) {
        if (estrcmp(t->items[i].name, name)) {
            return &t->items[i];
        }
    }
    return NULL;
}

[[nodiscard]]
static Hashed* hash_set(Hash_Table* restrict t, Str name, Str path)
{
    Hashed* h = hash_find(t, name);
    if (h) {
        free(h->path.value);
        h->path = estrown(path);
        h->hits = 0;
        return h;
    }
    if (t->count == t->capacity) {
        size_t capacity = t->capacity ? t->capacity * 2 : 32;
        Hashed* items = heap_malloc(capacity, Hashed);
        if (t->count) {
            memcpy(items, t->items, t->count * sizeof(Hashed));
        }
        free(t->items);
        t->items = items;
        t->capacity = capacity;
    }
    t->items[t->count] = (Hashed){.name = estrown(name), .path = estrown(path)};
    return &t->items[t->count++];
}

[[nodiscard]]
static bool path_is_program(const char* restrict path)
{
    struct stat st;
    return !access(path, X_OK) && !stat(path, &st) && S_ISREG(st.st_mode);
}

char* find_in_path(const char* restrict name, Arena* restrict scratch)
{
    const char* list = getenv("PATH");
    return find_in_path_list(name, &list, scratch);
}

char* find_in_path_list(const char* restrict name, const char** restrict list, Arena* restrict scratch)
{
    if (strchr(name, '/')) {
        *list = NULL;
        return path_is_program(name) ? (char*)name : NULL;
    }
    size_t nlen = strlen(name);
    while (*list && nlen) {
        const char* p = *list;
        size_t dlen = strcspn(p, ":");
        size_t base = dlen ? dlen : 1; // an empty part is the current directory
        char* candidate = arena_malloc(scratch, base + nlen + 2, char);
        memcpy(candidate, dlen ? p : ".", base);
        candidate[base] = '/';
        memcpy(candidate + base + 1, name, nlen + 1);
        *list = p[dlen] ? p + dlen + 1 : NULL;
        if (path_is_program(candidate)) {
            return candidate;
        }
    }
    return NULL;
}

const char* hash_path(Shell* restrict shell, Str name)
{
    Hashed* h = hash_find(hash_get(shell), name);
    return h ? h->path.value : NULL;
}

const char* hash_lookup(Shell* restrict shell, Str name, Arena* restrict scratch)
{
    if (strchr(name.value, '/')) {
        return NULL;
    }
    Hash_Table* t = hash_get(shell);
    Hashed* h = hash_find(t, name);
    if (!h || !path_is_program(h->path.value)) { // it can have moved since: bash only looks again with checkhash
        char* path = find_in_path(name.value, scratch);
        if (!path) {
            if (h) {
                hash_remove(t, (size_t)(h - t->items));
            }
            return NULL;
        }
        h = hash_set(t, name, Str_Get(path));
    }
    ++h->hits;
    return h->path.value;
}

/* more_hash
 * hash [-lr] [-p PATH] [-dt] [NAME]...: show or change the remembered paths of programs.
 */
[[nodiscard]]
static int more_hash(Str* restrict argv, size_t argc, Shell* restrict shell, Arena* restrict scratch)
{
    bool list = false, clear = false, forget = false, show = false;
    Str path = {0};
    size_t i = 1;
    for (; i < argc && argv[i].value[0] == '-' && argv[i].value[1]; ++i) {
        if (estrcmp(argv[i], Str_Lit("--"))) {
            ++i;
            break;
        }
        for (const char* c = argv[i].value + 1; *c; ++c) {
            switch (*c) {
            case 'l': list = true; break;
            case 'r': clear = true; break;
            case 'd': forget = true; break;
            case 't': show = true; break;
            case 'p':
                path = c[1] ? Str_Get((char*)c + 1) : i + 1 < argc ? argv[++i] : (Str){0};
                if (!path.value) {
                    tty_fprintln(stderr, "ncsh: hash: -p: option requires an argument");
                    return 2;
                }
                c = "p"; // the rest of the argument was the path
                break;
            default:
                tty_fprintln(stderr, "ncsh: hash: -%c: invalid option", *c);
                return 2;
            }
        }
    }

    Hash_Table* t = hash_get(shell);
    if (clear) {
        while (t->count) {
            hash_remove(t, t->count - 1);
        }
    }
    if (i >= argc) {
        if (clear) {
            return EXIT_SUCCESS;
        }
        if (forget || show) {
            tty_fprintln(stderr, "ncsh: hash: -%c: option requires an argument", forget ? 'd' : 't');
            return EXIT_FAILURE;
        }
        if (!t->count) {
            tty_println("hash: hash table empty");
            return EXIT_SUCCESS;
        }
        if (!list) {
            tty_println("hits\tcommand");
        }
        for (size_t k = 0; k < t->count; ++k) {
            if (list) {
                tty_println("builtin hash -p %s %s", t->items[k].path.value, t->items[k].name.value);
            }
            else {
                tty_println("%4u\t%s", t->items[k].hits, t->items[k].path.value);
            }
        }
        return EXIT_SUCCESS;
    }

    int status = EXIT_SUCCESS;
    bool several = argc - i > 1;
    for (; i < argc; ++i) {
        Str name = argv[i];
        if (path.value) {
            (void)hash_set(t, name, path);
            continue;
        }
        if (strchr(name.value, '/')) {
            continue;
        }
        if (forget || show) {
            Hashed* h = hash_find(t, name);
            if (!h) {
                tty_fprintln(stderr, "ncsh: hash: %s: not found", name.value);
                status = EXIT_FAILURE;
            }
            else if (forget) {
                hash_remove(t, (size_t)(h - t->items));
            }
            else if (list) {
                tty_println("builtin hash -p %s %s", h->path.value, name.value);
            }
            else {
                tty_println("%s%s%s", several ? name.value : "", several ? "\t" : "", h->path.value);
            }
            continue;
        }
        if (builtins_is(name)) {
            continue;
        }
        char* found = find_in_path(name.value, scratch);
        if (!found) {
            tty_fprintln(stderr, "ncsh: hash: %s: not found", name.value);
            status = EXIT_FAILURE;
            continue;
        }
        (void)hash_set(t, name, Str_Get(found));
    }
    return status;
}

/* pushd, popd and dirs */

Str dirs_get(Shell* restrict shell, long i, Arena* restrict scratch)
{
    if (i > 0) {
        return shell->dirs[i - 1];
    }
    char cwd[PATH_MAX];
    Str dir = {.value = getcwd(cwd, sizeof(cwd)) ? cwd : ".", .length = 0};
    dir.length = strlen(dir.value) + 1;
    return *estrdup(&dir, scratch);
}

/* dirs_index
 * +N from the start, -N from the end (N alone is +N). Returns: -1 when it isn't a number or there are fewer.
 */
[[nodiscard]]
static long dirs_index(Shell* restrict shell, const char* restrict spec)
{
    bool end = *spec == '-';
    const char* digits = spec + (end || *spec == '+');
    char* after;
    long n = strtol(digits, &after, 10);
    if (*after || *digits < '0' || *digits > '9' || n > (long)shell->dirs_count) {
        return -1;
    }
    return end ? (long)shell->dirs_count - n : n;
}

const char* dirs_find(Shell* restrict shell, const char* restrict spec, Arena* restrict scratch)
{
    long i = dirs_index(shell, spec);
    return i < 0 ? NULL : dirs_get(shell, i, scratch).value;
}

static void dirs_remove(Shell* restrict shell, size_t i)
{
    free(shell->dirs[i].value);
    memmove(shell->dirs + i, shell->dirs + i + 1, (shell->dirs_count - i - 1) * sizeof(Str));
    --shell->dirs_count;
}

static void dirs_insert(Shell* restrict shell, size_t i, Str dir)
{
    Str* dirs = heap_malloc(shell->dirs_count + 1, Str);
    if (shell->dirs_count) {
        memcpy(dirs, shell->dirs, i * sizeof(Str));
        memcpy(dirs + i + 1, shell->dirs + i, (shell->dirs_count - i) * sizeof(Str));
    }
    dirs[i] = estrown(dir);
    free(shell->dirs);
    shell->dirs = dirs;
    ++shell->dirs_count;
}

static void dirs_print_one(Str dir, bool full)
{
    const char* home = getenv("HOME");
    size_t n = home ? strlen(home) : 0;
    if (!full && n > 1 && !strncmp(dir.value, home, n) && (!dir.value[n] || dir.value[n] == '/')) {
        tty_print("~%s", dir.value + n);
        return;
    }
    tty_print("%s", dir.value);
}

static void dirs_print(Shell* restrict shell, bool full, bool lines, bool numbers, Arena* restrict scratch)
{
    for (size_t i = 0; i <= shell->dirs_count; ++i) {
        if (numbers) {
            tty_print("%2zu  ", i);
        }
        dirs_print_one(dirs_get(shell, (long)i, scratch), full);
        tty_print("%c", lines || i == shell->dirs_count ? '\n' : ' ');
    }
}

/* more_dirs
 * dirs [-clpv] [+N] [-N]: show the stack of directories, -c empties it.
 */
[[nodiscard]]
static int more_dirs(Str* restrict argv, size_t argc, Shell* restrict shell, Arena* restrict scratch)
{
    bool full = false, lines = false, numbers = false, clear = false;
    long only = -1;
    for (size_t i = 1; i < argc; ++i) {
        const char* arg = argv[i].value;
        if (estrcmp(argv[i], Str_Lit("--"))) {
            continue;
        }
        if ((arg[0] == '-' || arg[0] == '+') && arg[1] >= '0' && arg[1] <= '9') {
            only = dirs_index(shell, arg);
            if (only < 0) {
                tty_fprintln(stderr, "ncsh: dirs: %s: directory stack index out of range", arg);
                return EXIT_FAILURE;
            }
            continue;
        }
        if (arg[0] != '-' || !arg[1] || arg[1 + strspn(arg + 1, "clpv")]) {
            tty_fprintln(stderr, "ncsh: dirs: %s: invalid option", arg);
            return 2;
        }
        clear |= strchr(arg, 'c') != NULL;
        full |= strchr(arg, 'l') != NULL;
        numbers |= strchr(arg, 'v') != NULL;
        lines |= numbers || strchr(arg, 'p');
    }
    if (clear) {
        while (shell->dirs_count) {
            dirs_remove(shell, shell->dirs_count - 1);
        }
    }
    else if (only >= 0) {
        if (numbers) {
            tty_print("%2ld  ", only);
        }
        dirs_print_one(dirs_get(shell, only, scratch), full);
        tty_print("\n");
    }
    else {
        dirs_print(shell, full, lines, numbers, scratch);
    }
    return EXIT_SUCCESS;
}

/* more_pushd
 * pushd [-n] [DIR | +N | -N]: change to DIR and remember the current directory, or rotate the stack so that directory N
 * is the current one. Without arguments the first two change places. -n doesn't change directory.
 * popd [-n] [+N | -N]: change to the directory before, or remove directory N.
 */
[[nodiscard]]
static int more_pushd(Str* restrict argv, size_t argc, Shell* restrict shell, Arena* restrict scratch)
{
    const char* cmd = argv[0].value;
    bool pop = cmd[1] == 'o';
    bool stay = false;
    Str dir = {0};
    long index = -1;
    bool options = true;
    for (size_t i = 1; i < argc; ++i) {
        const char* arg = argv[i].value;
        if (options && estrcmp(argv[i], Str_Lit("--"))) {
            options = false;
        }
        else if (options && estrcmp(argv[i], Str_Lit("-n"))) {
            stay = true;
        }
        else if (options && (arg[0] == '-' || arg[0] == '+') && arg[1] >= '0' && arg[1] <= '9') {
            index = dirs_index(shell, arg);
            if (index < 0) {
                tty_fprintln(stderr, "ncsh: %s: %s: directory stack index out of range", cmd, arg);
                return EXIT_FAILURE;
            }
        }
        else if (pop || dir.value || (options && arg[0] == '-' && arg[1])) {
            tty_fprintln(stderr, "ncsh: %s: %s: invalid argument", cmd, arg);
            return 2;
        }
        else {
            dir = argv[i];
        }
    }

    Str current = dirs_get(shell, 0, scratch);
    if (pop) {
        if (!shell->dirs_count) {
            tty_fprintln(stderr, "ncsh: popd: directory stack empty");
            return EXIT_FAILURE;
        }
        if (index > 0 || stay) {
            dirs_remove(shell, index > 0 ? (size_t)index - 1 : 0);
        }
        else {
            if (builtins_cd_dir(shell->dirs[0])) {
                return EXIT_FAILURE;
            }
            dirs_remove(shell, 0);
        }
    }
    else if (dir.value) {
        if (stay) {
            dirs_insert(shell, 0, dir);
        }
        else {
            if (builtins_cd_dir(dir)) {
                return EXIT_FAILURE;
            }
            dirs_insert(shell, 0, current);
        }
    }
    else {
        if (!shell->dirs_count && index < 0) {
            tty_fprintln(stderr, "ncsh: pushd: no other directory");
            return EXIT_FAILURE;
        }
        bool swap = index < 0;
        index = swap ? 1 : index;
        if (index > 0) {
            if (!stay && builtins_cd_dir(shell->dirs[index - 1])) {
                return EXIT_FAILURE;
            }
            if (swap) {
                free(shell->dirs[0].value);
                shell->dirs[0] = estrown(current);
            }
            else { // what was before N goes to the end, in the same order
                dirs_insert(shell, shell->dirs_count, current);
                for (long i = 1; i < index; ++i) {
                    Str first = shell->dirs[0];
                    memmove(shell->dirs, shell->dirs + 1, (shell->dirs_count - 1) * sizeof(Str));
                    shell->dirs[shell->dirs_count - 1] = first;
                }
                dirs_remove(shell, 0);
            }
        }
    }
    dirs_print(shell, false, false, false, scratch);
    return EXIT_SUCCESS;
}

static const Str more_names[] = {
    Str_Init("umask"), Str_Init("ulimit"), Str_Init("times"), Str_Init("getopts"), Str_Init("let"),
    Str_Init("hash"), Str_Init("pushd"), Str_Init("popd"), Str_Init("dirs"),
};

Str more_name(size_t i)
{
    return i < sizeof(more_names) / sizeof(more_names[0]) ? more_names[i] : (Str){0};
}

/* more_index
 * Returns: the number of the builtin name, the count of them when it isn't one.
 */
[[nodiscard]]
static size_t more_index(Str name)
{
    size_t i = 0;
    while (more_name(i).value && !estrcmp(more_name(i), name)) {
        ++i;
    }
    return i;
}

bool more_is(Str name)
{
    return more_name(more_index(name)).value;
}

bool more_run(Str* restrict argv, size_t argc, Shell* restrict shell, Arena* restrict scratch, int* restrict status)
{
    switch (more_index(argv[0])) {
    case 0: *status = more_umask(argv, argc); break;
    case 1: *status = more_ulimit(argv, argc); break;
    case 2: *status = more_times(); break;
    case 3: *status = more_getopts(argv, argc, shell); break;
    case 4: *status = more_let(argv, argc, shell, scratch); break;
    case 5: *status = more_hash(argv, argc, shell, scratch); break;
    case 6:
    case 7: *status = more_pushd(argv, argc, shell, scratch); break;
    case 8: *status = more_dirs(argv, argc, shell, scratch); break;
    default: return false;
    }
    return true;
}

void more_free(Shell* restrict shell)
{
    while (shell->dirs_count) {
        dirs_remove(shell, shell->dirs_count - 1);
    }
    free(shell->dirs);
    shell->dirs = NULL;
    if (shell->hash) {
        while (shell->hash->count) {
            hash_remove(shell->hash, shell->hash->count - 1);
        }
        free(shell->hash->items);
        free(shell->hash->env_path);
        free(shell->hash);
        shell->hash = NULL;
    }
}
