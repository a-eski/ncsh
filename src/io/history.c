/* Copyright ncsh (C) by Alex Eski 2026 */
/* history.c: the history file shared by all sessions, see history.h */

#ifndef _DEFAULT_SOURCE
#    define _DEFAULT_SOURCE // realpath, flock
#endif /* ifndef _DEFAULT_SOURCE */

#include <assert.h>
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/file.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#include "history.h"

typedef struct {
    const char* value;
    size_t length;
    size_t position;
    bool removed;
} History_Line;

[[nodiscard]]
static bool history_write_all(int fd, const char* restrict buf, size_t len)
{
    while (len) {
        ssize_t n = write(fd, buf, len);
        if (n < 0) {
            if (errno == EINTR) {
                continue;
            }
            return false;
        }
        buf += n;
        len -= (size_t)n;
    }
    return true;
}

/* history_file_open
 * Open the file for appending and lock it until it's closed. history_file_replace puts a new file in its place: a lock
 * on the old one is worth nothing, then the new one is opened.
 * Waits for the lock for up to a second, so that a stopped process that has it can't hang every shell.
 * Returns: the file descriptor or -1. locked is false when the wait was too long; a filesystem without locks counts as
 * locked, there's nothing to wait for.
 */
[[nodiscard]]
static int history_file_open(const char* restrict file, struct stat* restrict sb, bool* restrict locked)
{
    constexpr int attempts = 100;
    constexpr struct timespec wait = {.tv_nsec = 10'000'000};
    *locked = false;

    for (int i = 0;; ++i) {
        int fd = open(file, O_RDWR | O_APPEND | O_CREAT | O_CLOEXEC, 0600);
        if (fd < 0) {
            return -1;
        }

        bool have_lock = !flock(fd, LOCK_EX | LOCK_NB);
        bool busy = !have_lock && (errno == EWOULDBLOCK || errno == EINTR);
        struct stat current;
        if (fstat(fd, sb) == -1) {
            close(fd);
            return -1;
        }
        bool replaced = stat(file, &current) == -1 || current.st_ino != sb->st_ino || current.st_dev != sb->st_dev;
        if (!busy && !replaced) {
            *locked = true;
            return fd;
        }
        if (i >= attempts) {
            return fd;
        }

        close(fd);
        if (busy) {
            nanosleep(&wait, NULL);
        }
    }
}

/* history_file_replace
 * Write the lines that aren't removed to a new file and put it in the place of file. Readers and a crash see the old
 * or the new one, never a part.
 */
[[nodiscard]]
static bool history_file_replace(const char* restrict file, const History_Line* restrict lines, size_t count)
{
    char path[PATH_MAX]; // the file itself, not a symbolic link to it
    char tmp[PATH_MAX + 8];
    if (!realpath(file, path)) {
        return false;
    }
    snprintf(tmp, sizeof(tmp), "%s.XXXXXX", path);
    int fd = mkstemp(tmp); // only the user can read it
    if (fd < 0) {
        return false;
    }

    FILE* out = fdopen(fd, "w");
    if (!out) {
        close(fd);
        unlink(tmp);
        return false;
    }
    for (size_t i = 0; i < count; ++i) {
        if (!lines[i].removed) {
            fwrite(lines[i].value, 1, lines[i].length, out);
            fputc('\n', out);
        }
    }
    bool written = !ferror(out);
    if (fclose(out) || !written || rename(tmp, path) == -1) {
        unlink(tmp);
        return false;
    }
    return true;
}

/* history_file_read
 * Returns: the lines of the file, without empty ones. They point into text. Both are to be freed, NULL on failure.
 */
[[nodiscard]]
static History_Line* history_file_read(int fd, size_t size, char** restrict text, size_t* restrict count)
{
    *count = 0;
    *text = malloc(size + 1);
    if (!*text) {
        return NULL;
    }
    size_t length = 0;
    while (length < size) {
        ssize_t n = pread(fd, *text + length, size - length, (off_t)length);
        if (n < 0 && errno == EINTR) {
            continue;
        }
        if (n < 0) {
            free(*text);
            return NULL;
        }
        if (!n) {
            break;
        }
        length += (size_t)n;
    }

    size_t max = 1;
    for (size_t i = 0; i < length; ++i) {
        max += (*text)[i] == '\n';
    }
    History_Line* lines = calloc(max, sizeof(History_Line));
    if (!lines) {
        free(*text);
        return NULL;
    }

    const char* end = *text + length;
    for (const char* p = *text; p < end;) {
        const char* newline = memchr(p, '\n', (size_t)(end - p));
        const char* line_end = newline ? newline : end;
        size_t len = (size_t)(line_end - p);
        while (len && p[len - 1] == '\r') {
            --len;
        }
        if (len) {
            lines[*count] = (History_Line){.value = p, .length = len, .position = *count};
            ++*count;
        }
        p = line_end + 1;
    }
    return lines;
}

/* Keep the end of the file, see HISTORY_FILE_MAX_BYTES */
static void history_file_compact(int fd, const char* restrict file, size_t size)
{
    char* text;
    size_t count;
    History_Line* lines = history_file_read(fd, size, &text, &count);
    if (!lines) {
        return;
    }

    size_t first = count;
    size_t bytes = 0;
    while (first && count - first < HISTORY_FILE_KEEP) {
        bytes += lines[first - 1].length + 1;
        if (bytes > HISTORY_FILE_MAX_BYTES / 2 && first != count) {
            break;
        }
        --first;
    }
    (void)history_file_replace(file, lines + first, count - first); // on failure: at the next command
    free(lines);
    free(text);
}

/* Whether the last line of the file is command. newline: set to whether the file ends with a newline (or is empty). */
[[nodiscard]]
static bool history_file_ends_with(int fd, size_t size, const char* restrict command, size_t len,
                                   bool* restrict newline)
{
    *newline = true;
    size_t tail_len = size < len + 2 ? size : len + 2;
    char* tail = malloc(len + 2);
    if (!tail) {
        return false;
    }
    bool same = false;
    if (tail_len && pread(fd, tail, tail_len, (off_t)(size - tail_len)) == (ssize_t)tail_len) {
        bool whole = tail_len == size;
        *newline = tail[tail_len - 1] == '\n';
        size_t end = tail_len - *newline;
        same = end >= len && !memcmp(tail + end - len, command, len) &&
               (end == len ? whole : tail[end - len - 1] == '\n');
    }
    free(tail);
    return same;
}

bool history_file_append(const char* restrict file, const char* restrict command)
{
    assert(command);
    if (!file || !*file) {
        return false;
    }
    size_t len = strlen(command);
    if (!len || memchr(command, '\n', len)) {
        return true;
    }

    struct stat sb;
    bool locked;
    int fd = history_file_open(file, &sb, &locked);
    if (fd < 0) {
        return false;
    }

    bool regular = S_ISREG(sb.st_mode); // it can be a link to /dev/null
    size_t size = regular ? (size_t)sb.st_size : 0;
    bool newline;
    if (history_file_ends_with(fd, size, command, len, &newline)) {
        close(fd);
        return true;
    }

    char* line = malloc(len + 2);
    if (!line) {
        close(fd);
        return false;
    }
    size_t line_len = 0;
    if (!newline) {
        line[line_len++] = '\n';
    }
    memcpy(line + line_len, command, len);
    line_len += len;
    line[line_len++] = '\n';
    bool rv = history_write_all(fd, line, line_len);
    free(line);

    if (regular && sb.st_mode & (S_IRWXG | S_IRWXO)) { // commands can have secrets in them
        (void)fchmod(fd, 0600);
    }
    if (rv && regular && locked && size + line_len > HISTORY_FILE_MAX_BYTES) {
        history_file_compact(fd, file, size + line_len);
    }
    close(fd);
    return rv;
}

static int history_line_compare(const void* a, const void* b)
{
    const History_Line* x = a;
    const History_Line* y = b;
    int rv = memcmp(x->value, y->value, x->length < y->length ? x->length : y->length);
    if (rv) {
        return rv;
    }
    if (x->length != y->length) {
        return x->length < y->length ? -1 : 1;
    }
    return x->position < y->position ? -1 : 1;
}

bool history_file_clean(const char* restrict file, const char* restrict rm, bool* restrict found)
{
    if (found) {
        *found = false;
    }
    if (!file || !*file) {
        return false;
    }

    struct stat sb;
    bool locked;
    int fd = history_file_open(file, &sb, &locked);
    if (fd < 0) {
        return false;
    }

    bool rv = false;
    char* text = NULL;
    size_t count = 0;
    History_Line* lines = NULL;
    History_Line* sorted = NULL;
    if (!locked || !S_ISREG(sb.st_mode) || !(lines = history_file_read(fd, (size_t)sb.st_size, &text, &count))) {
        close(fd);
        return false;
    }

    // equal lines are next to each other when sorted, in the order of the file
    sorted = malloc((count + 1) * sizeof(History_Line));
    if (sorted) {
        memcpy(sorted, lines, count * sizeof(History_Line));
        qsort(sorted, count, sizeof(History_Line), history_line_compare);
        size_t rm_len = rm ? strlen(rm) : 0;
        for (size_t i = 0; i < count; ++i) {
            const History_Line* line = sorted + i;
            bool duplicate = i && sorted[i - 1].length == line->length &&
                             !memcmp(sorted[i - 1].value, line->value, line->length);
            bool rm_line = rm && line->length == rm_len && !memcmp(line->value, rm, rm_len);
            if (rm_line && found) {
                *found = true;
            }
            lines[line->position].removed = duplicate || rm_line;
        }
        rv = history_file_replace(file, lines, count);
        free(sorted);
    }
    free(lines);
    free(text);
    close(fd);
    return rv;
}
