/* Copyright z (C) by Alex Eski 2024 */

#ifndef _DEFAULT_SOURCE
#define _DEFAULT_SOURCE // realpath, flock
#endif                  /* ifndef _DEFAULT_SOURCE */

#include <assert.h>
#include <errno.h>
#include <linux/limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/file.h>
#include <sys/stat.h>
#include <unistd.h>

#include "../ttyio/ttyio.h"
#include "fzf.h"
#include "z.h"

/* Paths */

[[nodiscard]]
static bool z_path_has_dotdot(const char* restrict path)
{
    for (const char* part = path; (part = strstr(part, "..")); part += 2) {
        if ((part == path || part[-1] == '/') && (part[2] == '/' || !part[2])) {
            return true;
        }
    }
    return false;
}

/* z_path_absolute
 * Write path to out, a buffer of PATH_MAX bytes, the one way the database has it: absolute, without . or .. or extra
 * slashes. The names of symlinks stay, they're what the user searches for. Only a path with .. has them resolved: it
 * can't be known where .. leads without that.
 * Returns: a Str of out, or an empty Str when the path is too long, or has a .. and doesn't exist.
 */
[[nodiscard]]
static Str z_path_absolute(Str path, const char* restrict cwd, char* restrict out)
{
    assert(path.value); assert(cwd); assert(out);

    char full[PATH_MAX];
    bool is_absolute = path.value[0] == '/';
    int n = snprintf(full, sizeof(full), "%s%s%s", is_absolute ? "" : cwd, is_absolute ? "" : "/", path.value);
    if (n < 0 || (size_t)n >= sizeof(full)) {
        return Str_Empty;
    }

    if (z_path_has_dotdot(full)) {
        return realpath(full, out) ? Str_Get(out) : Str_Empty;
    }

    size_t used = 0;
    for (const char* part = full; *part;) {
        size_t part_n = strcspn(part, "/");
        bool is_dot = part_n == 1 && *part == '.';
        if (part_n && !is_dot) {
            out[used++] = '/';
            memcpy(out + used, part, part_n);
            used += part_n;
        }
        part += part_n;
        part += *part == '/';
    }
    if (!used) {
        out[used++] = '/';
    }
    out[used] = '\0';
    return Str(out, used + 1);
}

/* z_path_from_cwd
 * z_path_absolute for the current working directory.
 */
[[nodiscard]]
static Str z_path_from_cwd(Str path, char* restrict out)
{
    char cwd[PATH_MAX] = {0};
    if (path.value[0] != '/' && !getcwd(cwd, sizeof(cwd))) {
        return Str_Empty;
    }
    return z_path_absolute(path, cwd, out);
}

[[nodiscard]]
static bool z_is_accessible_dir(const char* restrict path)
{
    struct stat sb;
    if (stat(path, &sb) == -1) {
        return false;
    }
    if (!S_ISDIR(sb.st_mode)) {
        errno = ENOTDIR;
        return false;
    }
    return !access(path, X_OK);
}

/* Entries */

[[nodiscard]]
static z_Directory* z_entry_find(Str path, z_Database* restrict db)
{
    for (size_t i = 0; i < db->count; ++i) {
        if (estrcmp(path, db->dirs[i].path)) {
            return db->dirs + i;
        }
    }
    return NULL;
}

static void z_entry_visit(z_Directory* restrict dir, z_Database* restrict db)
{
    ++dir->rank;
    ++dir->visits;
    dir->last_accessed = time(NULL);
    db->dirty = true;
}

/* z_frecency
 * How often and how recently the directory was visited.
 */
[[nodiscard]]
static double z_frecency(const z_Directory* restrict directory, time_t now)
{
    time_t duration = now - directory->last_accessed;

    if (duration < Z_HOUR) {
        return directory->rank * 4.0;
    }
    else if (duration < Z_DAY) {
        return directory->rank * 2.0;
    }
    else if (duration < Z_WEEK) {
        return directory->rank * 0.5;
    }
    else {
        return directory->rank * 0.25;
    }
}

[[nodiscard]]
static z_Directory* z_entry_lowest(z_Database* restrict db)
{
    assert(db->count);

    time_t now = time(NULL);
    z_Directory* lowest = db->dirs;
    double lowest_score = z_frecency(lowest, now);
    for (size_t i = 1; i < db->count; ++i) {
        double score = z_frecency(db->dirs + i, now);
        if (score < lowest_score) {
            lowest = db->dirs + i;
            lowest_score = score;
        }
    }
    return lowest;
}

static void z_entry_append(z_Directory entry, z_Database* restrict db, Arena* restrict arena)
{
    if (!db->capacity) {
        db->capacity = 64;
        db->dirs = arena_malloc(arena, db->capacity, z_Directory);
    }
    else if (db->count == db->capacity) {
        db->dirs = arena_realloc(arena, db->capacity * 2, z_Directory, db->dirs, db->capacity);
        db->capacity *= 2;
    }
    db->dirs[db->count++] = entry;
}

/* z_entry_add
 * Add a copy of entry. It replaces the one with the lowest score when the database is full: only ever that one, a
 * database that another shell with a larger NCSH_Z_MAX saved keeps its size.
 */
static void z_entry_add(z_Directory entry, z_Database* restrict db, Arena* restrict arena)
{
    assert(entry.path.value); assert(entry.path.length > 1); assert(!entry.path.value[entry.path.length - 1]);

    entry.path = *estrdup(&entry.path, arena);
    if (db->count >= (db->max ? db->max : NCSH_Z_MAX)) {
        *z_entry_lowest(db) = entry;
    }
    else {
        z_entry_append(entry, db, arena);
    }
    db->dirty = true;
}

[[nodiscard]]
static z_Directory z_entry_new(Str path)
{
    return (z_Directory){.rank = 1, .visits = 1, .last_accessed = time(NULL), .path = path};
}

static void z_entry_remove(z_Directory* restrict dir, z_Database* restrict db)
{
    size_t after = --db->count - (size_t)(dir - db->dirs);
    memmove(dir, dir + 1, after * sizeof(*dir));
    db->dirty = true;
}

/* Matching */

double z_score(z_Directory* restrict directory, int fzf_score, time_t now)
{
    assert(directory); assert(fzf_score > 0);
    return z_frecency(directory, now) + fzf_score;
}

z_Directory* z_match_find(Str* restrict target, char* restrict cwd, size_t cwd_length, z_Database* restrict db,
                          Arena* restrict scratch)
{
    assert(target); assert(target->value); assert(target->length); assert(cwd); assert(cwd_length);
    assert(db); assert(scratch);
    if (!db->count || cwd_length < 2) {
        return NULL;
    }

    fzf_slab_t* slab = fzf_make_slab((fzf_slab_config_t){(size_t)1 << 6, 1 << 6}, scratch);
    Str pattern_text = *estrdup(target, scratch); // fzf_parse_pattern removes spaces at the end from what it's given
    fzf_pattern_t* pattern = fzf_parse_pattern(pattern_text.value, pattern_text.length - 1, scratch);
    z_Match match = {0};
    time_t now = time(NULL);

    for (size_t i = 0; i < db->count; ++i) {
        z_Directory* dir = db->dirs + i;
        if (estrcmp_s(dir->path, cwd, cwd_length)) {
            continue;
        }

        int fzf_score = fzf_get_score(dir->path.value, dir->path.length - 1, pattern, slab, scratch);
        if (fzf_score <= 0) {
            continue;
        }

        double score = z_score(dir, fzf_score, now);
#ifdef Z_DEBUG
        tty_println("z: %s fzf_score %d, z_score %f", dir->path.value, fzf_score, score);
#endif /* ifdef Z_DEBUG */
        if (!match.dir || match.z_score < score) {
            match = (z_Match){.z_score = score, .dir = dir};
        }
    }

    return match.dir;
}

/* Database file: the number of entries, then the rank, last accessed time, path length and path of each one. */

[[nodiscard]]
static bool z_entry_write(const z_Directory* restrict dir, FILE* restrict file)
{
    assert(dir); assert(file); assert(dir->path.value); assert(dir->path.length <= PATH_MAX);

    uint32_t length = (uint32_t)dir->path.length;
    return fwrite(&dir->rank, sizeof(dir->rank), 1, file) == 1 &&
           fwrite(&dir->last_accessed, sizeof(dir->last_accessed), 1, file) == 1 &&
           fwrite(&length, sizeof(length), 1, file) == 1 && fwrite(dir->path.value, 1, length, file) == length;
}

[[nodiscard]]
static bool z_entries_write(const z_Database* restrict db, FILE* restrict file)
{
    uint32_t count = (uint32_t)db->count;
    bool written = fwrite(&count, sizeof(count), 1, file) == 1;
    for (size_t i = 0; written && i < db->count; ++i) {
        written = z_entry_write(db->dirs + i, file);
    }
    return written;
}

#define Z_ERROR_WRITING_TO_DB_MESSAGE "z: Error writing to z database file"

[[nodiscard]]
static enum z_Result z_write(const z_Database* restrict db)
{
    assert(db); assert(db->database_file);

    // write to a temporary file and rename it over the database so readers never see a partially written file
    // (multiple shells, like ncsh and ncsh-bash, may share the same database).
    char tmp_file[PATH_MAX];
    int tmp_len = snprintf(tmp_file, sizeof(tmp_file), "%s.%d.tmp", db->database_file, (int)getpid());
    if (tmp_len < 0 || (size_t)tmp_len >= sizeof(tmp_file)) {
        tty_fputs(Z_ERROR_WRITING_TO_DB_MESSAGE ": its path is too long.", stderr);
        return Z_FILE_LENGTH_TOO_LARGE;
    }

    FILE* file = fopen(tmp_file, "wb");
    if (!file) {
        tty_perror(Z_ERROR_WRITING_TO_DB_MESSAGE);
        return Z_FILE_ERROR;
    }

    bool written = z_entries_write(db, file);
    written = fclose(file) != EOF && written; // always close, it also writes what's still buffered
    if (!written || rename(tmp_file, db->database_file) == -1) {
        tty_perror(Z_ERROR_WRITING_TO_DB_MESSAGE);
        remove(tmp_file);
        return Z_FILE_ERROR;
    }

    return Z_SUCCESS;
}

/* z_entry_read
 * Nothing in the file is trusted: a bad length would otherwise use up the arena, which ends the shell.
 * Returns: false when there isn't a whole, valid entry.
 */
[[nodiscard]]
static bool z_entry_read(z_Directory* restrict dir, FILE* restrict file, Arena* restrict arena)
{
    assert(dir); assert(file); assert(arena);

    z_Directory entry = {0};
    uint32_t length = 0;
    if (fread(&entry.rank, sizeof(entry.rank), 1, file) != 1 ||
        fread(&entry.last_accessed, sizeof(entry.last_accessed), 1, file) != 1 ||
        fread(&length, sizeof(length), 1, file) != 1) {
        return false;
    }
    if (length < 2 || length > PATH_MAX) {
        return false;
    }

    char path[PATH_MAX];
    if (fread(path, 1, length, file) != length || memchr(path, '\0', length) != path + length - 1) {
        return false;
    }

    entry.path = estrndup(path, length - 1, arena);
    *dir = entry;
    return true;
}

#define Z_OPENING_DB_MESSAGE "z: z database file could not be found or opened"
#define Z_CREATING_DB_FILE_MESSAGE "z: trying to create z database file."
#define Z_CREATED_DB_FILE "z: created z database file."

/* z_entries_read
 * Returns: false when the file is corrupted. db has the entries before that.
 */
[[nodiscard]]
static bool z_entries_read(z_Database* restrict db, FILE* restrict file, Arena* restrict arena)
{
    uint32_t count = 0;
    size_t header_n = fread(&count, 1, sizeof(count), file);
    if (!header_n && !ferror(file)) { // a new database, created by a shell that hasn't saved any directories yet
        return true;
    }
    if (header_n != sizeof(count)) {
        return false;
    }

    z_Directory entry;
    while (db->count < count && db->count < Z_MAX_LIMIT && z_entry_read(&entry, file, arena)) {
        z_entry_append(entry, db, arena);
    }
    return db->count == count;
}

static void z_database_file_create(const char* restrict database_file)
{
    tty_fputs(Z_CREATING_DB_FILE_MESSAGE, stderr);
    FILE* file = fopen(database_file, "ab"); // not w: another shell could have saved its database by now
    if (!file) {
        tty_perror("z: error creating z database file");
        return;
    }
    fclose(file);
    tty_fputs(Z_CREATED_DB_FILE, stderr);
}

/* z_read
 * A missing or corrupted database doesn't keep the shell from starting: z has the entries that could be read.
 */
static void z_read(z_Database* restrict db, Arena* restrict arena)
{
    assert(db); assert(db->database_file); assert(arena);

    FILE* file = fopen(db->database_file, "rb");
    if (!file) {
        bool is_missing = errno == ENOENT;
        tty_perror(Z_OPENING_DB_MESSAGE);
        if (is_missing) { // creating it would empty one that's there but can't be opened
            z_database_file_create(db->database_file);
        }
        return;
    }

    if (!z_entries_read(db, file, arena)) {
        tty_fprintln(stderr, "z: z database file is corrupted, only %zu entries could be read.", db->count);
    }
    fclose(file);
}

/* Saving: the changes of this shell are merged with the file, which other shells save theirs to as well. */

/* z_database_lock
 * Open the database file, locked until it's closed. Saving replaces the file: if that happened while waiting for the
 * lock, it's the lock of a file that isn't the database anymore.
 * Returns: NULL when it can't be opened.
 */
[[nodiscard]]
static FILE* z_database_lock(const char* restrict database_file)
{
    for (;;) {
        FILE* file = fopen(database_file, "rb");
        if (!file) {
            return NULL;
        }

        int rv;
        while ((rv = flock(fileno(file), LOCK_EX)) == -1 && errno == EINTR) {
        }
        struct stat opened;
        struct stat current;
        if (rv == -1 || fstat(fileno(file), &opened) == -1 || stat(database_file, &current) == -1 ||
            (opened.st_ino == current.st_ino && opened.st_dev == current.st_dev)) {
            return file; // also without a lock, not every file system has them
        }
        fclose(file);
    }
}

/* z_merge
 * Make the changes of db to saved, what's in the database file.
 */
static void z_merge(const z_Database* restrict db, z_Database* restrict saved, Arena* restrict arena)
{
    for (size_t i = 0; db->removed && i < db->removed->n; ++i) {
        z_Directory* dir = z_entry_find(db->removed->strs[i], saved);
        if (dir) {
            z_entry_remove(dir, saved);
        }
    }

    for (size_t i = 0; i < db->count; ++i) {
        const z_Directory* changed = db->dirs + i;
        if (changed->visits <= 0) { // one that isn't in saved was removed by another shell
            continue;
        }

        z_Directory* dir = z_entry_find(changed->path, saved);
        if (!dir) {
            z_entry_add(*changed, saved, arena);
            continue;
        }
        dir->rank += changed->visits;
        if (dir->last_accessed < changed->last_accessed) {
            dir->last_accessed = changed->last_accessed;
        }
    }
}

[[nodiscard]]
static enum z_Result z_database_file_set([[maybe_unused]] Str* restrict config_file, z_Database* restrict db,
                                         Arena* restrict arena)
{
#if defined(Z_TEST) || defined(NCSH_IN_PLACE) // the acceptance tests have a database of their own
    db->database_file = estrnew(Z_DATABASE_FILE, arena)->value;
#else
    if (!config_file || !config_file->value || !config_file->length) {
        return Z_NULL_REFERENCE;
    }

    if (config_file->length + sizeof(Z_DATABASE_FILE) > PATH_MAX) {
        return Z_FILE_LENGTH_TOO_LARGE;
    }

    db->database_file = estrcat(config_file, &Str_Lit(Z_DATABASE_FILE), arena)->value;
#endif /* if defined(Z_TEST) || defined(NCSH_IN_PLACE) */
    return Z_SUCCESS;
}

enum z_Result z_init(Str* restrict config_file, z_Database* restrict db, Arena* restrict arena)
{
    assert(db); assert(arena);
    if (!db || !arena) {
        return Z_NULL_REFERENCE;
    }

    enum z_Result result = z_database_file_set(config_file, db, arena);
    if (result != Z_SUCCESS) {
        return result;
    }

    z_read(db, arena);
    return Z_SUCCESS;
}

void z_max_set(Str value, z_Database* restrict db)
{
    assert(db);

    int max = value.value && estrisnum(value) ? estrtonum(value).value.i : 0;
    db->max = max > 0 ? (size_t)max : NCSH_Z_MAX;
    if (db->max > Z_MAX_LIMIT) {
        db->max = Z_MAX_LIMIT;
    }
}

enum z_Result z_exit(z_Database* restrict db, Arena scratch)
{
    assert(db);
    if (!db || !db->database_file) {
        return Z_NULL_REFERENCE;
    }
    if (!db->dirty) {
        return Z_SUCCESS;
    }

    FILE* locked = z_database_lock(db->database_file);
    z_Database saved = {.max = db->max, .database_file = db->database_file};
    bool has_saved = locked && z_entries_read(&saved, locked, &scratch);
    if (has_saved) {
        z_merge(db, &saved, &scratch);
    }

    enum z_Result result = z_write(has_saved ? &saved : db); // without a file to merge with everything is saved
    if (locked) {
        fclose(locked);
    }
    if (result != Z_SUCCESS) {
        return result;
    }

    for (size_t i = 0; i < db->count; ++i) {
        db->dirs[i].visits = 0;
    }
    db->removed = NULL;
    db->dirty = false;
    return Z_SUCCESS;
}

/* z_database_add
 * Add the directory z changes to, or raise its rank when the database has it. path can be relative to cwd.
 */
enum z_Result z_database_add(Str* restrict path, char* restrict cwd, size_t cwd_length, z_Database* restrict db,
                             Arena* restrict arena)
{
    assert(db); assert(arena);
    if (!path || !path->value || !path->length) {
        return Z_NULL_REFERENCE;
    }

    assert(!path->value[path->length - 1]); assert(strlen(path->value) + 1 == path->length);
    assert(cwd); assert(cwd_length); assert(strlen(cwd) + 1 == cwd_length);
    if (!cwd || !cwd_length) {
        return Z_NULL_REFERENCE;
    }

    char buffer[PATH_MAX];
    Str absolute = z_path_absolute(*path, cwd, buffer);
    if (!absolute.value) {
        return Z_BAD_STRING;
    }

    z_Directory* dir = z_entry_find(absolute, db);
    if (dir) {
        z_entry_visit(dir, db);
        return Z_SUCCESS;
    }
    z_entry_add(z_entry_new(absolute), db, arena);
    return Z_SUCCESS;
}

enum z_Result z_resolve(Str* restrict target, char* restrict cwd, z_Database* restrict db, Arena* restrict arena,
                        Arena scratch, Str* restrict output)
{
    assert(output);

    char* home = getenv("HOME");
    if (!target || !target->value) {
        if (!home) {
            tty_fputs("z: HOME not set", stderr);
            return Z_NULL_REFERENCE;
        }
        *output = Str_Get(home);
        return Z_SUCCESS;
    }

    assert(target->length); assert(cwd); assert(db); assert(arena);
    if (!cwd || !db || !arena || target->length < 2) {
        return Z_BAD_STRING;
    }
    assert(!target->value[target->length - 1]);
    if (target->value[target->length - 1]) {
        return Z_BAD_STRING;
    }

    if (home && estrcmp(*target, Str_Get(home))) {
        *output = Str_Get(home);
        return Z_SUCCESS;
    }

    if (estrcmp(*target, Str_Lit(".")) || estrcmp(*target, Str_Lit(".."))) {
        *output = *target;
        return Z_SUCCESS;
    }

    // an absolute path that exists is exactly what was asked for. Otherwise try the match first, if that doesn't work
    // try target
    size_t cwd_length = strlen(cwd) + 1;
    bool is_exact = target->value[0] == '/' && z_is_accessible_dir(target->value);
    z_Directory* match = is_exact ? NULL : z_match_find(target, cwd, cwd_length, db, &scratch);
    if (match && z_is_accessible_dir(match->path.value)) {
        z_entry_visit(match, db);
        *output = match->path;
        return Z_SUCCESS;
    }

    if (!is_exact && !z_is_accessible_dir(target->value)) {
        tty_perror("z: couldn't change directory");
        return match ? Z_FAILURE : Z_MATCH_NOT_FOUND;
    }

    (void)z_database_add(target, cwd, cwd_length, db, arena); // a path that's too long to add doesn't keep z from changing directory
    *output = *target;
    return Z_SUCCESS;
}

enum z_Result z(Str* restrict target, char* restrict cwd, z_Database* restrict db, Arena* restrict arena,
                Arena scratch)
{
    Str output = {0};
    enum z_Result result = z_resolve(target, cwd, db, arena, scratch, &output);
    if (result != Z_SUCCESS) {
        return result;
    }

    if (chdir(output.value) == -1) {
        tty_perror("z: couldn't change directory");
        return Z_FAILURE;
    }
    return Z_SUCCESS;
}

#define Z_ENTRY_EXISTS_MESSAGE "z: Entry already exists in z database."
#define Z_ADDED_NEW_ENTRY_MESSAGE "z: Added new entry to z database."
#define Z_ERROR_ADDING_ENTRY_MESSAGE "z: Error adding new entry to z database."

enum z_Result z_add(Str* restrict path, z_Database* restrict db, Arena* restrict arena)
{
    if (!path || !path->value || !db || !arena) {
        tty_fputs("z: Null value passed to z add.", stderr);
        return Z_NULL_REFERENCE;
    }
    if (path->length < 2 || path->value[path->length - 1] != '\0') {
        tty_fputs("z: Bad string passed to z add.", stderr);
        return Z_BAD_STRING;
    }

    char buffer[PATH_MAX];
    Str absolute = z_path_from_cwd(*path, buffer);
    z_Directory* dir = z_entry_find(absolute, db);
    if (dir) {
        z_entry_visit(dir, db);
        tty_writeln(Z_ENTRY_EXISTS_MESSAGE, sizeof(Z_ENTRY_EXISTS_MESSAGE) - 1);
        return Z_SUCCESS;
    }

    if (!absolute.value) {
        tty_writeln(Z_ERROR_ADDING_ENTRY_MESSAGE, sizeof(Z_ERROR_ADDING_ENTRY_MESSAGE) - 1);
        return Z_CANNOT_PROCESS;
    }

    z_entry_add(z_entry_new(absolute), db, arena);
    tty_writeln(Z_ADDED_NEW_ENTRY_MESSAGE, sizeof(Z_ADDED_NEW_ENTRY_MESSAGE) - 1);
    return Z_SUCCESS;
}

#define Z_ENTRY_NOT_FOUND_MESSAGE "z: Entry could not be found in z database."
#define Z_ENTRY_REMOVED_MESSAGE "z: Removed entry from z database."

enum z_Result z_remove(Str* restrict path, z_Database* restrict db, Arena* restrict arena)
{
    if (!path || !path->value || !db || !arena) {
        tty_fputs("z: Null value passed to z rm/remove.", stderr);
        return Z_NULL_REFERENCE;
    }
    if (path->length < 2 || path->value[path->length - 1] != '\0') {
        tty_fputs("z: Bad string passed to z rm/remove.", stderr);
        return Z_BAD_STRING;
    }

    // as it was typed first: databases from earlier versions can have paths that aren't absolute
    z_Directory* dir = z_entry_find(*path, db);
    if (!dir) {
        char buffer[PATH_MAX];
        dir = z_entry_find(z_path_from_cwd(*path, buffer), db);
    }
    if (!dir) {
        tty_writeln(Z_ENTRY_NOT_FOUND_MESSAGE, sizeof(Z_ENTRY_NOT_FOUND_MESSAGE) - 1);
        return Z_MATCH_NOT_FOUND;
    }

    if (!db->removed) {
        db->removed = sb_new(arena);
    }
    sb_add(&dir->path, db->removed, arena);
    z_entry_remove(dir, db);
    tty_writeln(Z_ENTRY_REMOVED_MESSAGE, sizeof(Z_ENTRY_REMOVED_MESSAGE) - 1);
    return Z_SUCCESS;
}

#define Z_PRINT_MESSAGE "z: autojump/smarter cd command implementation for ncsh."

void z_print(z_Database* restrict db)
{
    assert(db);

    tty_color_set(TTYIO_RED_ERROR);
    tty_writeln(Z_PRINT_MESSAGE, sizeof(Z_PRINT_MESSAGE) - 1);
    tty_color_reset();
    tty_send(&tcaps.newline);

    z_count(db);
    tty_send(&tcaps.newline);

    for (size_t i = 0; i < db->count; ++i) {
        tty_println("z[%zu].path.value: %s", i, db->dirs[i].path.value);
        tty_println("z[%zu].path.length: %zu", i, db->dirs[i].path.length);
        tty_println("z[%zu].last_accessed: %lld", i, (long long)db->dirs[i].last_accessed);
        tty_println("z[%zu].rank: %f", i, db->dirs[i].rank);
        tty_send(&tcaps.newline);
    }
}

void z_count(z_Database* restrict db)
{
    assert(db);
    tty_println("Number of entries in the database is currently: %zu", db->count);
}
