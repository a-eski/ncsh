/* Copyright ncsh (C) by Alex Eski 2027 */
/* complete_programs.c: the programs in PATH, for tab completion.
 * The names in each directory are remembered until it changes. Directories of Windows in WSL or on a network take
 * milliseconds only to find out whether they did, and there can be dozens of them in PATH: those are looked at again
 * after PROGRAMS_RECHECK_SECONDS. */

#ifndef _DEFAULT_SOURCE
#define _DEFAULT_SOURCE
#endif /* ifndef _DEFAULT_SOURCE */
#ifndef _POSIX_C_SOURCE
#define _POSIX_C_SOURCE 200809L
#endif /* ifndef _POSIX_C_SOURCE */

#include <assert.h>
#include <dirent.h>
#include <fcntl.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#include "../arena.h"
#include "../eskilib/str.h"
#include "complete.h"

#define PROGRAMS_RECHECK_SECONDS 60

long programs_slow_ns = 200'000; // a directory is slow when opening it takes longer, usually it's a few microseconds

typedef enum : char {
    PROGRAM_UNKNOWN = 1, // it has to be checked whether it's a file and can be run
    PROGRAM_FILE,        // it has to be checked whether it can be run
    PROGRAM_YES,
    PROGRAM_NO
} Program_State;

/* Program_Dir
 * A directory of PATH. names has a Program_State, the name and a null terminator for each file.
 */
typedef struct {
    Str path;
    char* names; // on the heap, NULL without any
    size_t names_len;
    dev_t dev;
    ino_t inode;
    struct timespec changed; // 0 when it isn't known whether all changes were seen
    struct timespec checked; // when it was last looked at, 0 if it never was
    bool slow;
    bool read; // names is what's in it: not when it was skipped for being in PATH twice
    size_t lookup; // the last lookup it was used in, for directories that are in PATH more than once
} Program_Dir;

/* for as long as the shell runs: one for each directory that was in PATH */
static struct {
    Program_Dir* dirs;
    size_t count;
    size_t capacity;
    size_t lookups;
} program_dirs;

[[nodiscard]]
static long long program_time_between(struct timespec start, struct timespec end)
{
    return (long long)(end.tv_sec - start.tv_sec) * 1'000'000'000 + (end.tv_nsec - start.tv_nsec);
}

/* program_dir_get
 * Returns: the directory, a new one that was never looked at if it wasn't in PATH before
 */
[[nodiscard]]
static Program_Dir* program_dir_get(Str path)
{
    for (size_t i = 0; i < program_dirs.count; ++i) {
        if (estrcmp(program_dirs.dirs[i].path, path)) {
            return &program_dirs.dirs[i];
        }
    }

    if (program_dirs.count == program_dirs.capacity) {
        size_t capacity = program_dirs.capacity ? program_dirs.capacity * 2 : 32;
        Program_Dir* grown = heap_malloc(capacity, Program_Dir);
        if (program_dirs.count) {
            memcpy(grown, program_dirs.dirs, program_dirs.count * sizeof(Program_Dir));
        }
        free(program_dirs.dirs);
        program_dirs.dirs = grown;
        program_dirs.capacity = capacity;
    }
    Program_Dir* dir = &program_dirs.dirs[program_dirs.count++];
    *dir = (Program_Dir){.path = estrown(path)};
    return dir;
}

/* program_dir_read
 * Read the names of what could be a program. fd: the directory, it's closed.
 */
static void program_dir_read(Program_Dir* restrict dir, int fd, Arena scratch)
{
    free(dir->names);
    dir->names = NULL;
    dir->names_len = 0;

    DIR* stream = fdopendir(fd);
    if (!stream) {
        close(fd);
        return;
    }
    Str_Buffer names = {.arena = &scratch};
    struct dirent* entry;
    while ((entry = readdir(stream))) {
        if (entry->d_name[0] == '.') {
            continue;
        }
        char state = PROGRAM_UNKNOWN;
#ifdef _DIRENT_HAVE_D_TYPE
        if (entry->d_type == DT_DIR) {
            continue;
        }
        state = entry->d_type == DT_REG ? PROGRAM_FILE : PROGRAM_UNKNOWN;
#endif /* ifdef _DIRENT_HAVE_D_TYPE */
        sbuf_add(&names, &state, 1);
        sbuf_add(&names, entry->d_name, strlen(entry->d_name) + 1);
    }
    closedir(stream);

    if (names.used) {
        dir->names = heap_malloc(names.used, char);
        memcpy(dir->names, names.value, names.used);
        dir->names_len = names.used;
    }
}

/* program_dir_is_used
 * Whether the same directory was in PATH before dir, with another name: /bin is often a link to /usr/bin.
 */
[[nodiscard]]
static bool program_dir_is_used(const Program_Dir* restrict dir)
{
    for (size_t i = 0; i < program_dirs.count; ++i) {
        const Program_Dir* other = &program_dirs.dirs[i];
        if (other != dir && other->lookup == program_dirs.lookups && other->inode == dir->inode &&
            other->dev == dir->dev) {
            return true;
        }
    }
    return false;
}

/* program_dir_update
 * Read the directory again if it changed.
 * Returns: false when there's nothing to use: it isn't there, or it's the same one as another one in PATH
 */
[[nodiscard]]
static bool program_dir_update(Program_Dir* restrict dir, Arena scratch)
{
    struct timespec start, end;
    clock_gettime(CLOCK_MONOTONIC, &start);
    bool known = dir->checked.tv_sec || dir->checked.tv_nsec;
    if (known && dir->slow && start.tv_sec - dir->checked.tv_sec < PROGRAMS_RECHECK_SECONDS) {
        if (!dir->inode || program_dir_is_used(dir)) {
            return false;
        }
        if (dir->read) {
            return true;
        }
    }

    struct stat sb;
    int fd = open(dir->path.value, O_RDONLY | O_DIRECTORY | O_CLOEXEC);
    bool exists = fd >= 0 && !fstat(fd, &sb);
    clock_gettime(CLOCK_MONOTONIC, &end);
    // a relative one is another directory after cd
    dir->slow = dir->path.value[0] == '/' && program_time_between(start, end) >= programs_slow_ns;
    dir->checked = end;
    if (!exists) {
        if (fd >= 0) {
            close(fd);
        }
        dir->inode = 0;
        dir->read = false;
        return false;
    }

    bool same = dir->read && dir->inode == sb.st_ino && dir->dev == sb.st_dev &&
                dir->changed.tv_sec == sb.st_mtim.tv_sec && dir->changed.tv_nsec == sb.st_mtim.tv_nsec;
    dir->inode = sb.st_ino;
    dir->dev = sb.st_dev;
    if (program_dir_is_used(dir)) {
        close(fd);
        dir->read = false;
        return false;
    }
    if (!same) {
        // the clock of a file system has steps: right after a change, another one can have the same time
        struct timespec now;
        clock_gettime(CLOCK_REALTIME, &now);
        bool settled = program_time_between(sb.st_mtim, now) > 2'000'000'000;
        dir->changed = settled ? sb.st_mtim : (struct timespec){0};
        dir->read = true;
        program_dir_read(dir, fd, scratch);
    }
    else {
        close(fd);
    }
    return true;
}

/* program_can_run
 * state: the one of the program in names. PROGRAM_YES and PROGRAM_NO are only for slow directories: chmod doesn't
 * change a directory.
 */
[[nodiscard]]
static bool program_can_run(const Program_Dir* restrict dir, char* restrict state, Str name, Arena scratch)
{
    if (dir->slow && (*state == PROGRAM_YES || *state == PROGRAM_NO)) {
        return *state == PROGRAM_YES;
    }

    Str dir_path = dir->path;
    Str path = *estrjoin(&dir_path, &name, '/', &scratch);
    struct stat sb;
    bool can_run = !access(path.value, X_OK) &&
                   (*state == PROGRAM_FILE || (!stat(path.value, &sb) && S_ISREG(sb.st_mode)));
    if (dir->slow) {
        *state = can_run ? PROGRAM_YES : PROGRAM_NO;
    }
    return can_run;
}

void complete_programs(Str start, Candidates* restrict c, Arena* restrict a)
{
    assert(start.value); assert(start.length); assert(c); assert(a);

    const char* path = getenv("PATH");
    if (!path) {
        return;
    }

    ++program_dirs.lookups;
    for (;;) {
        size_t len = strcspn(path, ":");
        Str dir_path = len ? estrndup(path, len, a) : Str_Lit("."); // empty: the current directory
        Program_Dir* dir = program_dir_get(dir_path);
        if (dir->lookup != program_dirs.lookups && program_dir_update(dir, *a)) {
            dir->lookup = program_dirs.lookups;
            for (size_t i = 0; i < dir->names_len;) {
                char* state = dir->names + i;
                Str name = Str_Get(state + 1);
                if (!strncmp(name.value, start.value, start.length - 1) && program_can_run(dir, state, name, *a)) {
                    // a copy: the directory can be read again while the candidate is in use
                    complete_candidate_add(c, (Candidate){.value = estrndup(name.value, name.length - 1, a)}, a);
                }
                i += 1 + name.length;
            }
        }
        if (!path[len]) {
            break;
        }
        path += len + 1;
    }
}
