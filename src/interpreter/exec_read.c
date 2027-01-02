/* Copyright ncsh (C) by Alex Eski 2027 */
/* exec_read.c: read and mapfile */

#define _POSIX_C_SOURCE 200809L

#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <poll.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <termios.h>
#include <time.h>
#include <unistd.h>

#include "../ttyio/ttyio.h"
#include "../vars.h"
#include "builtin_options.h"
#include "exec.h"
#include "exec_internal.h"
#include "scan.h"
#include "word.h"

/* exec_number
 * The value of an option that's a whole number.
 * Returns: false when it isn't one, or less than min.
 */
[[nodiscard]]
static bool exec_number(Str text, long long min, long long* restrict n)
{
    char* end;
    *n = strtoll(text.value, &end, 10);
    return end != text.value && !*end && *n >= min;
}

/* exec_open_fd
 * The value of an option that's a file descriptor.
 * Returns: false when it isn't an open one.
 */
[[nodiscard]]
static bool exec_open_fd(Str text, int* restrict fd)
{
    long long n;
    if (!exec_number(text, 0, &n) || n > INT_MAX || fcntl((int)n, F_GETFD) < 0) {
        return false;
    }
    *fd = (int)n;
    return true;
}

int exec_builtin_mapfile(Exec* restrict ex, Str* restrict argv, size_t argc, Arena* restrict scratch)
{
    const char* cmd = argv[0].value;
    char delim = '\n';
    long long max = 0, origin = 0, skip = 0, quantum = 5000;
    int fd = STDIN_FILENO;
    const char* callback = NULL;
    bool strip = false, has_origin = false;
    Builtin_Options o = {.argv = argv, .argc = argc, .letters = "td:n:O:s:u:C:c:", .next = 1};
    for (char c; (c = builtin_options_next(&o));) {
        const char* invalid = NULL;
        switch (c) {
        case 't': strip = true; break;
        case 'd': delim = o.value.value[0]; break; // -d '': NUL
        case 'n': invalid = exec_number(o.value, 0, &max) ? NULL : "invalid line count"; break;
        case 'O':
            invalid = exec_number(o.value, 0, &origin) ? NULL : "invalid array origin";
            has_origin = true;
            break;
        case 's': invalid = exec_number(o.value, 0, &skip) ? NULL : "invalid line count"; break;
        case 'u': invalid = exec_open_fd(o.value, &fd) ? NULL : "invalid file descriptor"; break;
        case 'C': callback = o.value.value; break;
        default: invalid = exec_number(o.value, 1, &quantum) ? NULL : "invalid callback quantum"; break; // c
        }
        if (invalid) {
            tty_fprintln(stderr, "ncsh: %s: %s: %s", cmd, o.value.value, invalid);
            return EXIT_FAILURE;
        }
    }
    if (o.failed) {
        return 2;
    }
    size_t i = o.next;
    Str name = i < argc ? argv[i] : Str_Lit("MAPFILE");
    if (!scan_is_name(name)) {
        tty_fprintln(stderr, "ncsh: %s: `%s': not a valid identifier", cmd, name.value);
        return EXIT_FAILURE;
    }
    Array* arr = vars_array(ex->sh, name, !has_origin);
    if (!arr) {
        return EXIT_FAILURE;
    }

    // with -n a byte at a time, so the rest of the input is left for the commands after it
    size_t capacity = 256, len = 0;
    char* line = arena_malloc(scratch, capacity, char);
    long long lines = 0, stored = 0;
    char buf[4096];
    ssize_t have = 0, at = 0;
    bool eof = false;
    while (!eof && (!max || stored < max)) {
        if (shell_interrupted) {
            return EXIT_INTERRUPTED;
        }
        char c;
        if (max) {
            ssize_t r = read(fd, &c, 1);
            if (r < 0 && errno == EINTR) {
                continue;
            }
            if (r <= 0) {
                eof = true;
            }
        }
        else {
            if (at >= have) {
                have = read(fd, buf, sizeof(buf));
                at = 0;
                if (have < 0 && errno == EINTR) {
                    have = 0;
                    continue;
                }
                if (have <= 0) {
                    eof = true;
                }
            }
            if (!eof) {
                c = buf[at++];
            }
        }
        if (!eof) {
            if (len + 2 >= capacity) {
                char* grown = arena_malloc(scratch, capacity * 2, char);
                memcpy(grown, line, len);
                line = grown;
                capacity *= 2;
            }
            line[len++] = c;
        }
        if ((!eof && c == delim) || (eof && len)) {
            if (lines++ >= skip) {
                size_t n = strip && !eof && line[len - 1] == delim ? len - 1 : len;
                if (strip && eof && len && line[len - 1] == delim) {
                    --n;
                }
                line[n] = 0;
                Str value = {.value = line, .length = n + 1};
                int64_t index = origin + stored++;
                if (callback && stored % quantum == 0) { // before the element is set, like bash
                    Arena memory = *scratch; // for each call
                    Str quoted = estrquote(value, &memory);
                    size_t size = strlen(callback) + quoted.length + 32;
                    char* text = arena_malloc(&memory, size, char);
                    int text_len = snprintf(text, size, "%s %lld %s", callback, (long long)index, quoted.value);
                    (void)exec_source_text(ex, (Str){.value = text, .length = (size_t)text_len + 1}, ex->sh->lineno,
                                           memory);
                    arr = vars_array(ex->sh, name, false); // it can have unset or changed it
                    if (!arr || exec_stopping(ex)) {
                        return EXIT_FAILURE;
                    }
                }
                array_set(arr, index, value);
            }
            len = 0;
        }
    }
    return EXIT_SUCCESS;
}

/* Read_Options
 * What read was asked to do.
 */
typedef struct {
    bool raw;        // -r: a backslash is a character like any other
    bool silent;     // -s: what's typed isn't shown
    bool exact;      // -N: the delimiter doesn't end the input, it isn't split
    char delim;      // -d
    long long max;   // -n and -N: characters to read at most, -1 for a line
    long long timeout_ms; // -t, -1 for none
    int fd;          // -u
    Str array;       // -a
    const char* prompt; // -p
} Read_Options;

/* read_options_parse
 * Options can be combined, and have their argument right after them: -rp PROMPT, -n1. i is where the names start.
 * Returns: 0, or the exit status for an error (printed).
 */
[[nodiscard]]
static int read_options_parse(Str* restrict argv, size_t argc, Read_Options* restrict o, size_t* restrict names)
{
    *o = (Read_Options){.delim = '\n', .max = -1, .timeout_ms = -1, .fd = STDIN_FILENO};
    Builtin_Options options = {.argv = argv, .argc = argc, .letters = "ersa:d:p:n:N:t:u:", .next = 1};
    for (char c; (c = builtin_options_next(&options));) {
        Str arg = options.value;
        switch (c) {
        case 'e': break; // bash: read the line with its line editor
        case 'r': o->raw = true; break;
        case 's': o->silent = true; break;
        case 'a': o->array = arg; break;
        case 'd': o->delim = arg.value[0]; break; // -d '': NUL
        case 'p': o->prompt = arg.value; break;
        case 'n':
        case 'N':
            o->exact = c == 'N';
            if (!exec_number(arg, 0, &o->max)) {
                tty_fprintln(stderr, "ncsh: read: %s: invalid number", arg.value);
                return EXIT_FAILURE;
            }
            break;
        case 't': {
            char* end;
            double seconds = strtod(arg.value, &end);
            if (*end || end == arg.value || !(seconds >= 0 && seconds < 1e9)) {
                tty_fprintln(stderr, "ncsh: read: %s: invalid timeout specification", arg.value);
                return EXIT_FAILURE;
            }
            o->timeout_ms = (long long)(seconds * 1000);
            if (seconds > 0 && !o->timeout_ms) {
                o->timeout_ms = 1; // 0 only looks whether there's input
            }
            break;
        }
        default: // u
            if (!exec_open_fd(arg, &o->fd)) {
                tty_fprintln(stderr, "ncsh: read: %s: invalid file descriptor", arg.value);
                return EXIT_FAILURE;
            }
            break;
        }
    }
    if (options.failed) {
        return 2;
    }
    *names = options.next;
    return 0;
}

/* Read_Terminal
 * The terminal while read uses it without echo, or a character at a time. Static for the signal handler: when a signal
 * ends a script in the middle of read -s, the terminal has to show what's typed again.
 */
static struct {
    bool changed;
    int fd;
    struct termios modes; // from before
    struct sigaction actions[3];
} read_terminal;
static const int read_terminal_signals[] = {SIGINT, SIGTERM, SIGHUP};

static void read_terminal_signal(int sig)
{
    tcsetattr(read_terminal.fd, TCSANOW, &read_terminal.modes);
    signal(sig, SIG_DFL);
    raise(sig);
}

static void read_terminal_begin(const Read_Options* restrict o)
{
    bool by_character = o->max >= 0 || o->delim != '\n';
    if ((!o->silent && !by_character) || !isatty(o->fd) || tcgetattr(o->fd, &read_terminal.modes)) {
        return;
    }
    read_terminal.changed = true;
    read_terminal.fd = o->fd;
    struct sigaction sa = {.sa_handler = read_terminal_signal};
    sigemptyset(&sa.sa_mask);
    for (size_t i = 0; i < 3; ++i) {
        sigaction(read_terminal_signals[i], NULL, &read_terminal.actions[i]);
        if (read_terminal.actions[i].sa_handler == SIG_DFL) { // the signal ends the shell
            sigaction(read_terminal_signals[i], &sa, NULL);
        }
    }
    struct termios modes = read_terminal.modes;
    if (o->silent) {
        modes.c_lflag &= ~(tcflag_t)ECHO;
    }
    if (by_character) {
        modes.c_lflag &= ~(tcflag_t)ICANON;
        modes.c_cc[VMIN] = 1;
        modes.c_cc[VTIME] = 0;
    }
    tcsetattr(o->fd, TCSADRAIN, &modes);
}

static void read_terminal_end()
{
    if (!read_terminal.changed) {
        return;
    }
    read_terminal.changed = false;
    tcsetattr(read_terminal.fd, TCSADRAIN, &read_terminal.modes);
    for (size_t i = 0; i < 3; ++i) {
        sigaction(read_terminal_signals[i], &read_terminal.actions[i], NULL);
    }
}

[[nodiscard]]
static long long read_clock_ms()
{
    struct timespec now;
    clock_gettime(CLOCK_MONOTONIC, &now);
    return (long long)now.tv_sec * 1000 + now.tv_nsec / 1000000;
}

/* read_character
 * The next byte of the input. deadline_ms: when to stop waiting for it, -1 for never.
 * Returns: READ_BYTE, or why there is none.
 */
enum Read_Result { READ_BYTE, READ_EOF, READ_TIMEOUT, READ_INTERRUPTED };

[[nodiscard]]
static enum Read_Result read_character(const Read_Options* restrict o, long long deadline_ms, char* restrict c)
{
    while (true) {
        if (shell_interrupted) {
            return READ_INTERRUPTED;
        }
        if (deadline_ms >= 0) {
            long long left = deadline_ms - read_clock_ms();
            struct pollfd fd = {.fd = o->fd, .events = POLLIN};
            int ready = poll(&fd, 1, left < 0 ? 0 : left > INT_MAX ? INT_MAX : (int)left);
            if (ready < 0 && errno == EINTR) {
                continue;
            }
            if (!ready && left <= INT_MAX) {
                return READ_TIMEOUT;
            }
        }
        ssize_t r = read(o->fd, c, 1);
        if (r < 0 && errno == EINTR) {
            continue;
        }
        if (r <= 0) {
            return READ_EOF;
        }
        if (read_terminal.changed && !o->exact && *c == (char)read_terminal.modes.c_cc[VEOF] &&
            (o->max >= 0 || o->delim != '\n')) { // Ctrl-D, the terminal doesn't handle it a character at a time
            return READ_EOF;
        }
        return READ_BYTE;
    }
}

/* read_set
 * Assign one of read's values. Returns: false when the variable can't have it (printed).
 */
[[nodiscard]]
static bool read_set(Shell* restrict sh, Str name, Str value, Arena* restrict scratch)
{
    return word_attributes(name, &value, sh, scratch) && vars_set_str(sh, name, value);
}

int exec_builtin_read(Exec* restrict ex, Str* restrict argv, size_t argc, Arena* restrict scratch)
{
    Read_Options o;
    size_t i;
    int error = read_options_parse(argv, argc, &o, &i);
    if (error) {
        return error;
    }
    if (!o.timeout_ms) { // -t 0: only whether there's something to read
        struct pollfd fd = {.fd = o.fd, .events = POLLIN};
        return poll(&fd, 1, 0) > 0 ? EXIT_SUCCESS : EXIT_FAILURE;
    }
    if (o.prompt && isatty(o.fd)) {
        tty_fprint(stderr, "%s", o.prompt);
        fflush(stderr);
    }

    long long deadline_ms = o.timeout_ms > 0 ? read_clock_ms() + o.timeout_ms : -1;
    bool utf8 = o.max > 0 && word_is_utf8(ex->sh);
    size_t capacity = 128, len = 0;
    char* line = arena_malloc(scratch, capacity, char);
    bool* escaped = arena_malloc(scratch, capacity, bool); // escaped characters aren't split on
    int status = o.max ? EXIT_FAILURE : EXIT_SUCCESS;
    long long characters = 0;
    int more_bytes = 0; // of a UTF-8 character
    bool esc = false;
    read_terminal_begin(&o);
    while (o.max) {
        char c;
        enum Read_Result result = read_character(&o, deadline_ms, &c);
        if (result != READ_BYTE) {
            status = result == READ_TIMEOUT ? 128 + SIGALRM : result == READ_INTERRUPTED ? EXIT_INTERRUPTED : status;
            break;
        }
        if (!esc && c == o.delim && !o.exact) {
            status = EXIT_SUCCESS;
            break;
        }
        if (!esc && c == '\\' && !o.raw) {
            esc = true;
            continue;
        }
        if (!c || (esc && c == '\n')) { // a value can't have NULs, and a line continuation
            esc = false;
            continue;
        }
        if (len + 1 >= capacity) {
            char* grown = arena_malloc(scratch, capacity * 2, char);
            bool* grown_esc = arena_malloc(scratch, capacity * 2, bool);
            memcpy(grown, line, len);
            memcpy(grown_esc, escaped, len * sizeof(bool));
            line = grown;
            escaped = grown_esc;
            capacity *= 2;
        }
        escaped[len] = esc;
        line[len++] = c;
        esc = false;
        if (more_bytes) {
            --more_bytes;
        }
        else if (utf8 && (c & 0xC0) == 0xC0) {
            more_bytes = (c & 0xF8) == 0xF0 ? 3 : (c & 0xF0) == 0xE0 ? 2 : 1;
        }
        if (!more_bytes && ++characters == o.max) {
            status = EXIT_SUCCESS;
            break;
        }
    }
    read_terminal_end();
    if (status == EXIT_INTERRUPTED) {
        return status;
    }
    line[len] = 0;

    Str ifs = word_ifs(ex->sh);
    ifs = *estrdup(&ifs, scratch); // IFS can be one of the names
    size_t ifs_len = ifs.length && !o.exact ? ifs.length - 1 : 0; // -N: the first name gets everything
#define READ_IS_IFS(k) (!escaped[k] && ifs_len && memchr(ifs.value, line[k], ifs_len))
#define READ_IS_IFS_WS(k) (READ_IS_IFS(k) && (line[k] == ' ' || line[k] == '\t' || line[k] == '\n'))

    if (o.array.value) {
        if (!scan_is_name(o.array)) {
            tty_fprintln(stderr, "ncsh: read: `%s': not a valid identifier", o.array.value);
            return EXIT_FAILURE;
        }
        Array* arr = vars_array(ex->sh, o.array, true);
        if (!arr) {
            return EXIT_FAILURE;
        }
        size_t pos = 0;
        int64_t idx = 0;
        while (pos < len) {
            while (pos < len && READ_IS_IFS_WS(pos)) {
                ++pos;
            }
            if (pos >= len) {
                break;
            }
            size_t start = pos;
            while (pos < len && !READ_IS_IFS(pos)) {
                ++pos;
            }
            size_t end = pos;
            while (pos < len && READ_IS_IFS_WS(pos)) {
                ++pos;
            }
            if (pos < len && READ_IS_IFS(pos)) { // one non-whitespace separator
                ++pos;
            }
            Str value = estrndup(line + start, end - start, scratch);
            if (!word_attributes(o.array, &value, ex->sh, scratch)) {
                return EXIT_FAILURE;
            }
            array_set(arr, idx++, value);
        }
        return status;
    }

    size_t names = argc > i ? argc - i : 0;
    if (!names) { // REPLY gets the line as it is
        return read_set(ex->sh, Str_Lit("REPLY"), (Str){.value = line, .length = len + 1}, scratch) ? status
                                                                                                    : EXIT_FAILURE;
    }

    size_t pos = 0;
    while (pos < len && READ_IS_IFS_WS(pos)) {
        ++pos;
    }
    for (size_t n = 0; n < names; ++n) {
        Str name = argv[i + n];
        size_t start = pos;
        size_t end = pos;
        while (end < len && !READ_IS_IFS(end)) {
            ++end;
        }
        pos = end;
        while (pos < len && READ_IS_IFS_WS(pos)) {
            ++pos;
        }
        if (pos < len && READ_IS_IFS(pos)) { // one non-whitespace separator
            ++pos;
            while (pos < len && READ_IS_IFS_WS(pos)) {
                ++pos;
            }
        }
        if (n + 1 == names && pos < len) { // more words than names: the last one gets the rest, separators too
            end = len;
            while (end > start && READ_IS_IFS_WS(end - 1)) {
                --end;
            }
        }
        int set = exec_assign_to(ex->sh, name, estrndup(line + start, end - start, scratch), scratch);
        if (set) {
            if (set == 2) {
                tty_fprintln(stderr, "ncsh: read: `%s': not a valid identifier", name.value);
            }
            return EXIT_FAILURE;
        }
    }
#undef READ_IS_IFS
#undef READ_IS_IFS_WS
    return status;
}
