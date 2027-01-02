/* Copyright z (C) by Alex Eski 2024 */
/* z: a better cd command */
/* idea credited to autojump/z/z-oxide and many others */

#pragma once
#ifndef Z_H_
#define Z_H_

#include <time.h>

#include "../arena.h"
#include "../eskilib/str.h"

#define Z_DATABASE_FILE "_z_database.bin"
#define Z_DATABASE_IN_MEMORY_LIMIT 200

// in seconds
#define Z_HOUR (60 * 60)
#define Z_DAY (24 * Z_HOUR)
#define Z_WEEK (7 * Z_DAY)

typedef struct {
    double rank;
    time_t last_accessed;
    Str path;
} z_Directory;

typedef struct {
    double z_score;
    z_Directory* dir;
} z_Match;

typedef struct {
    bool dirty; // has changes that aren't in the database file yet
    size_t count;
    char* database_file;
    z_Directory dirs[Z_DATABASE_IN_MEMORY_LIMIT];
} z_Database;

enum z_Result {
    Z_CANNOT_PROCESS = -10,
    Z_HIT_MEMORY_LIMIT = -9,
    Z_BAD_STRING = -8,
    Z_FILE_LENGTH_TOO_LARGE = -7,
    Z_MATCH_NOT_FOUND = -6,
    Z_NULL_REFERENCE = -5,
    Z_FILE_ERROR = -1,
    Z_FAILURE = 0,
    Z_SUCCESS = 1
};

/* z_init
 * Load the database from the file next to config_file, or create the file. A file that's missing or corrupted isn't a
 * failure: the database has the entries that could be read.
 */
enum z_Result z_init(Str* restrict config_file, z_Database* restrict db, Arena* restrict arena);

/* z_exit
 * Save the database when it changed since it was loaded or saved.
 */
enum z_Result z_exit(z_Database* restrict db);

/* z
 * Change to the directory z_resolve finds. Errors are printed.
 */
enum z_Result z(Str* restrict target, char* restrict cwd, z_Database* restrict db, Arena* restrict arena,
                Arena scratch);

/* z_resolve
 * Decide which directory z should change to, updating the database (rank, last accessed, new entries) as a side
 * effect, but without changing the current working directory.
 * This lets callers that can't chdir for the user (like ncsh-bash, which runs as a child of bash) reuse z.
 * cwd has to be the current working directory. No target is the home directory.
 * output is set to the directory to change to. It may be relative to cwd.
 * Returns: Z_SUCCESS when output is set, otherwise an error value (an error message has already been printed).
 */
enum z_Result z_resolve(Str* restrict target, char* restrict cwd, z_Database* restrict db, Arena* restrict arena,
                        Arena scratch, Str* restrict output);

/* z_add
 * Add path to the database, or raise its rank when the database has it. path doesn't have to exist.
 */
enum z_Result z_add(Str* restrict path, z_Database* restrict db, Arena* restrict arena);

enum z_Result z_remove(Str* restrict path, z_Database* restrict db);

void z_print(z_Database* restrict db);

void z_count(z_Database* restrict db);

#endif // !Z_H_
