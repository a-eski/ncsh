/* Copyright (c) z by Alex Eski 2024 */

#define _DEFAULT_SOURCE // realpath

#include <errno.h>
#include <fcntl.h>
#include <linux/limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

#include "../etest.h"
#include "../../src/coverage.h"
#include "../../src/z/z.h"
#include "../../src/ttyio/ttyio.h"
#include "../lib/arena_test_helper.h"

// TODO: rework these tests since they are order dependent.

#define CWD_LENGTH 528

static Str config_location = Str_Init("./"); // the database is in the current directory

/* Test directories, created under a temporary directory by z_test_dirs_create so the tests don't depend on paths that
 * only exist on one machine:
 *   <tmp>/PersonalRepos
 *   <tmp>/PersonalRepos/shells
 *   <tmp>/PersonalRepos/shells/ncsh
 *   <tmp>/PersonalRepos/ttytest2
 * Str lengths include the null terminator.
 */
static char test_root[PATH_MAX];
static char repos_buf[PATH_MAX];
static char shells_buf[PATH_MAX];
static char ncsh_buf[PATH_MAX];
static char ttytest2_buf[PATH_MAX];
static Str repos_path;
static Str shells_path;
static Str ncsh_path;
static Str ttytest2_path;

static Str z_test_path(char* restrict buf, const char* restrict suffix)
{
    snprintf(buf, PATH_MAX, "%s%s", test_root, suffix);
    return (Str){.value = buf, .length = strlen(buf) + 1};
}

static void z_test_dirs_create()
{
    // The name uses only digits after the prefix, not mkdtemp's random letters: z matching is fuzzy, so random
    // letters in the path make the no match tests ("zzz", "path") match the test directories in some runs.
    char tmp[PATH_MAX];
    int rv = -1;
    for (unsigned i = 0; i < 1000 && rv == -1; ++i) {
        snprintf(tmp, sizeof(tmp), "/tmp/ncsh_z_tests_%d_%u", (int)getpid(), i);
        rv = mkdir(tmp, 0700);
        if (rv == -1 && errno != EEXIST)
            break;
    }
    if (rv == -1 || !realpath(tmp, test_root)) { // realpath so paths match getcwd
        perror("z tests: could not create temporary directory");
        exit(EXIT_FAILURE);
    }

    repos_path = z_test_path(repos_buf, "/PersonalRepos");
    shells_path = z_test_path(shells_buf, "/PersonalRepos/shells");
    ncsh_path = z_test_path(ncsh_buf, "/PersonalRepos/shells/ncsh");
    ttytest2_path = z_test_path(ttytest2_buf, "/PersonalRepos/ttytest2");

    char* dirs[] = {repos_buf, shells_buf, ncsh_buf, ttytest2_buf};
    for (size_t i = 0; i < sizeof(dirs) / sizeof(dirs[0]); ++i) {
        if (mkdir(dirs[i], 0755) == -1) {
            perror("z tests: could not create test directory");
            exit(EXIT_FAILURE);
        }
    }
}

static void z_test_dirs_remove()
{
    char* dirs[] = {ncsh_buf, ttytest2_buf, shells_buf, repos_buf, test_root};
    for (size_t i = 0; i < sizeof(dirs) / sizeof(dirs[0]); ++i) {
        rmdir(dirs[i]);
    }
}

double z_score(z_Directory* restrict directory, int fzf_score, time_t now);

z_Directory* z_match_find(Str* restrict target, char* restrict cwd, size_t cwd_length,
                          z_Database* restrict db, Arena* restrict scratch_arena);

enum z_Result z_database_add(Str* restrict path, char* restrict cwd, size_t cwd_length,
                             z_Database* restrict db, Arena* restrict arena);

// read from empty database file
void z_read_empty_database_file_test()
{
    remove(Z_DATABASE_FILE);
    ARENA_TEST_SETUP;

    z_Database db = {0};
    eassert(z_init(&config_location, &db, &arena) == Z_SUCCESS);
    eassert(db.count == 0);

    ARENA_TEST_TEARDOWN;
}

// read from non-empty database
void z_read_non_empty_database_test()
{
    ARENA_TEST_SETUP;
    SCRATCH_ARENA_TEST_SETUP;

    z_Database db = {0};
    eassert(z_init(&config_location, &db, &arena) == Z_SUCCESS);
    eassert(db.count == 1);

    Str new_value = {.length = 5};
    new_value.value = arena_malloc(&arena, new_value.length, char);
    strcpy(new_value.value, "ncsh");

    char cwd[CWD_LENGTH];
    if (!getcwd(cwd, CWD_LENGTH)) {
        ARENA_TEST_TEARDOWN;
        eassert(false);
    }

    z_Directory* match = z_match_find(&new_value, cwd, strlen(cwd) + 1, &db, &scratch_arena);
    eassert(match != NULL);
    eassert(db.count == 1);
    eassert(match->path.length == ncsh_path.length);
    eassert(memcmp(match->path.value, ncsh_path.value, ncsh_path.length) == 0);
    eassert(match->last_accessed > 0);

    eassert(z_exit(&db, arena) == Z_SUCCESS);

    ARENA_TEST_TEARDOWN;
    SCRATCH_ARENA_TEST_TEARDOWN;
}

// add to empty database
void z_add_to_database_empty_database_test()
{
    ARENA_TEST_SETUP;
    remove(Z_DATABASE_FILE);

    z_Database db = {0};
    eassert(z_init(&config_location, &db, &arena) == Z_SUCCESS);
    eassert(db.count == 0);

    Str new_value = Str_Lit("ncsh");
    Str cwd = shells_path;

    eassert(z_database_add(&new_value, cwd.value, cwd.length, &db, &arena) == Z_SUCCESS);
    eassert(db.count == 1);
    eassert(db.dirs[0].path.length == ncsh_path.length);
    eassert(memcmp(db.dirs[0].path.value, ncsh_path.value, ncsh_path.length) == 0);
    eassert(db.dirs[0].rank > 0 && db.dirs[0].last_accessed > 0);

    ARENA_TEST_TEARDOWN;
}

// z add new entry
void z_add_new_entry_test()
{
    ARENA_TEST_SETUP;
    remove(Z_DATABASE_FILE);

    z_Database db = {0};
    eassert(z_init(&config_location, &db, &arena) == Z_SUCCESS);
    eassert(db.count == 0);

    Str path = shells_path;
    eassert(z_add(&path, &db, &arena) == Z_SUCCESS);
    eassert(db.count == 1);
    eassert(db.dirs[0].path.length == path.length);
    eassert(!memcmp(db.dirs[0].path.value, path.value, path.length - 1));

    z_exit(&db, arena);
    ARENA_TEST_TEARDOWN;
}

// z add existing entry
void z_add_existing_in_database_new_entry()
{
    ARENA_TEST_SETUP;

    z_Database db = {0};
    eassert(z_init(&config_location, &db, &arena) == Z_SUCCESS);
    eassert(db.count == 1);

    double initial_rank = db.dirs[0].rank;
    Str path = shells_path;
    eassert(z_add(&path, &db, &arena) == Z_SUCCESS);
    eassert(db.count == 1);
    eassert(db.dirs[0].path.length == path.length);
    eassert(memcmp(db.dirs[0].path.value, path.value, path.length) == 0);
    eassert(db.dirs[0].rank > initial_rank);

    z_exit(&db, arena);
    ARENA_TEST_TEARDOWN;
}

// z add null parameters
void z_add_null_parameters()
{
    ARENA_TEST_SETUP;

    z_Database db = {0};
    eassert(z_init(&config_location, &db, &arena) == Z_SUCCESS);
    eassert(db.count == 1);

    eassert(z_add(&Str_Empty, &db, &arena) == Z_NULL_REFERENCE);
    eassert(z_add(&Str(NULL, 3), &db, &arena) == Z_NULL_REFERENCE);
    eassert(z_add(&Str("..", 3), NULL, &arena) == Z_NULL_REFERENCE);

    z_exit(&db, arena);
    ARENA_TEST_TEARDOWN;
}

// z add bad parameters
void z_add_bad_parameters()
{
    ARENA_TEST_SETUP;

    z_Database db = {0};
    eassert(z_init(&config_location, &db, &arena) == Z_SUCCESS);
    eassert(db.count == 1);

    eassert(z_add(&Str(".", 0), &db, &arena) == Z_BAD_STRING);
    eassert(z_add(&Str(".", 1), &db, &arena) == Z_BAD_STRING);
    eassert(z_add(&Str("..", 1), &db, &arena) == Z_BAD_STRING);
    eassert(z_add(&Str("..", 2), &db, &arena) == Z_BAD_STRING);

    z_exit(&db, arena);
    ARENA_TEST_TEARDOWN;
}

void z_add_new_entry_contained_in_another_entry_but_different_test()
{
    ARENA_TEST_SETUP;

    z_Database db = {0};
    eassert(z_init(&config_location, &db, &arena) == Z_SUCCESS);
    eassert(db.count == 1);
    Str path = repos_path;

    eassert(z_add(&path, &db, &arena) == Z_SUCCESS);

    eassert(db.count == 2);
    eassert(db.dirs[1].path.length == path.length);

    z_exit(&db, arena);
    ARENA_TEST_TEARDOWN;
}

// find empty database
void z_match_find_empty_database_test()
{
    remove(Z_DATABASE_FILE);
    ARENA_TEST_SETUP;
    SCRATCH_ARENA_TEST_SETUP;

    z_Database db = {0};
    eassert(z_init(&config_location, &db, &arena) == Z_SUCCESS);
    eassert(db.count == 0);

    Str target = Str_Lit("path");
    char cwd[CWD_LENGTH];
    if (!getcwd(cwd, CWD_LENGTH)) {
        ARENA_TEST_TEARDOWN;
        eassert(false);
    }

    z_Directory* result = z_match_find(&target, cwd, strlen(cwd) + 1, &db, &scratch_arena);
    eassert(!result);

    ARENA_TEST_TEARDOWN;
    SCRATCH_ARENA_TEST_TEARDOWN;
}

// write to empty database
void z_write_empty_database_test()
{
    remove(Z_DATABASE_FILE);
    ARENA_TEST_SETUP;

    z_Database db = {0};
    eassert(z_init(&config_location, &db, &arena) == Z_SUCCESS);
    eassert(db.count == 0);

    Str new_value = Str_Lit("ncsh");
    Str cwd = shells_path;

    eassert(z_database_add(&new_value, cwd.value, cwd.length, &db, &arena) == Z_SUCCESS);
    eassert(db.count == 1);
    eassert(db.dirs[0].path.length == new_value.length + cwd.length);
    eassert(memcmp(db.dirs[0].path.value, ncsh_path.value, ncsh_path.length) == 0);
    eassert(db.dirs[0].rank > 0 && db.dirs[0].last_accessed > 0);

    eassert(z_exit(&db, arena) == Z_SUCCESS);

    ARENA_TEST_TEARDOWN;
}

// try add bad/empty value to database
void z_add_to_database_empty_value_test()
{
    ARENA_TEST_SETUP;

    z_Database db = {0};
    eassert(z_init(&config_location, &db, &arena) == Z_SUCCESS);
    eassert(db.count == 1);
    Str cwd = shells_path;

    eassert(z_database_add(&Str_Empty, cwd.value, cwd.length, &db, &arena) == Z_NULL_REFERENCE);
    eassert(db.count == 1);

    ARENA_TEST_TEARDOWN;
}

// adds new value to non-empty database
void z_write_nonempty_database_test()
{
    ARENA_TEST_SETUP;

    z_Database db = {0};
    eassert(z_init(&config_location, &db, &arena) == Z_SUCCESS);
    eassert(db.count == 1);

    double start_rank = db.dirs[0].rank;
    Str new_value = Str_Lit("ttytest2");
    Str cwd = repos_path;

    eassert(z_database_add(&new_value, cwd.value, cwd.length, &db, &arena) == Z_SUCCESS);
    eassert(db.count == 2);
    eassert(db.dirs[0].path.length == ncsh_path.length);
    eassert(db.dirs[0].rank == start_rank);
    eassert(db.dirs[1].path.length == ttytest2_path.length);
    eassert(!memcmp(db.dirs[1].path.value, ttytest2_path.value, ttytest2_path.length));

    eassert(z_exit(&db, arena) == Z_SUCCESS);

    ARENA_TEST_TEARDOWN;
}

// find from non-empty database, exact match
void z_match_find_finds_exact_match_test()
{
    ARENA_TEST_SETUP;
    SCRATCH_ARENA_TEST_SETUP;

    z_Database db = {0};
    eassert(z_init(&config_location, &db, &arena) == Z_SUCCESS);
    eassert(db.count == 2);

    Str target = ncsh_path;
    char cwd[CWD_LENGTH];
    if (!getcwd(cwd, CWD_LENGTH)) {
        ARENA_TEST_TEARDOWN;
        eassert(false);
    }

    z_Directory* result = z_match_find(&target, cwd, strlen(cwd) + 1, &db, &scratch_arena);
    eassert(result);
    eassert(result->path.length == ncsh_path.length);
    eassert(memcmp(result->path.value, target.value, target.length) == 0);
    eassert(result->rank > 0 && result->last_accessed > 0);

    ARENA_TEST_TEARDOWN;
    SCRATCH_ARENA_TEST_TEARDOWN;
}

// find from non-empty database, match
void z_match_find_finds_match_test()
{
    ARENA_TEST_SETUP;
    SCRATCH_ARENA_TEST_SETUP;

    z_Database db = {0};
    eassert(z_init(&config_location, &db, &arena) == Z_SUCCESS);
    eassert(db.count == 2);

    Str target = Str_Lit("ncsh");
    char cwd[CWD_LENGTH];
    if (!getcwd(cwd, CWD_LENGTH)) {
        ARENA_TEST_TEARDOWN;
        eassert(false);
    }

    z_Directory* result = z_match_find(&target, cwd, strlen(cwd) + 1, &db, &scratch_arena);
    eassert(result);
    eassert(result->path.length == ncsh_path.length);
    eassert(memcmp(result->path.value, ncsh_path.value, ncsh_path.length) == 0);
    eassert(result->rank > 0 && result->last_accessed > 0);

    ARENA_TEST_TEARDOWN;
    SCRATCH_ARENA_TEST_TEARDOWN;
}

// find from non-empty database, no match
void z_match_find_no_match_test()
{
    ARENA_TEST_SETUP;
    SCRATCH_ARENA_TEST_SETUP;

    z_Database db = {0};
    eassert(z_init(&config_location, &db, &arena) == Z_SUCCESS);
    eassert(db.count == 2);

    Str target = Str_Lit("path");
    char cwd[CWD_LENGTH];
    if (!getcwd(cwd, CWD_LENGTH)) {
        ARENA_TEST_TEARDOWN;
        eassert(false);
    }
    z_Directory* result = z_match_find(&target, cwd, strlen(cwd) + 1, &db, &scratch_arena);
    if (result)
        printf("result: %s\n", result->path.value);
    eassert(!result);

    ARENA_TEST_TEARDOWN;
    SCRATCH_ARENA_TEST_TEARDOWN;
}

// find from non-empty database, multiple matches, takes highest score
void z_match_find_multiple_matches_test()
{
    ARENA_TEST_SETUP;
    SCRATCH_ARENA_TEST_SETUP;

    z_Database db = {0};
    eassert(z_init(&config_location, &db, &arena) == Z_SUCCESS);
    eassert(db.count == 2);

    Str target = Str_Lit("PersonalRepos");
    char cwd[CWD_LENGTH];
    if (!getcwd(cwd, CWD_LENGTH)) {
        ARENA_TEST_TEARDOWN;
        eassert(false);
    }
    z_Directory* result = z_match_find(&target, cwd, strlen(cwd) + 1, &db, &scratch_arena);
    eassert(result);
    eassert(result->path.length == ncsh_path.length);
    eassert(!memcmp(result->path.value, ncsh_path.value, ncsh_path.length));

    ARENA_TEST_TEARDOWN;
    SCRATCH_ARENA_TEST_TEARDOWN;
}

void z_change_directory_test()
{
    ARENA_TEST_SETUP;
    SCRATCH_ARENA_TEST_SETUP;

    z_Database db = {0};
    eassert(z_init(&config_location, &db, &arena) == Z_SUCCESS);
    eassert(db.count == 2);

    char* buffer = arena_malloc(&arena, CWD_LENGTH, char);
    char buffer_after[CWD_LENGTH]; // need to change directory back after test so next tests work

    if (!getcwd(buffer, CWD_LENGTH)) {
        ARENA_TEST_TEARDOWN;
        SCRATCH_ARENA_TEST_TEARDOWN;
        eassert(false);
    }

    Str target = Str_Lit("ncsh");
    z(&target, buffer, &db, &arena, scratch_arena);

    if (!getcwd(buffer_after, CWD_LENGTH)) {
        ARENA_TEST_TEARDOWN;
        SCRATCH_ARENA_TEST_TEARDOWN;
        eassert(false);
    }

    eassert(strcmp(buffer, buffer_after));

    if (chdir(buffer) == -1) { // remove when database file location support added
        perror("Couldn't change back to previous directory");
        eassert(false);
    }

    ARENA_TEST_TEARDOWN;
    SCRATCH_ARENA_TEST_TEARDOWN;
}

void z_home_empty_target_change_directory_test()
{
    ARENA_TEST_SETUP;
    SCRATCH_ARENA_TEST_SETUP;

    z_Database db = {0};
    eassert(z_init(&config_location, &db, &arena) == Z_SUCCESS);
    eassert(db.count == 2);

    char* buffer = arena_malloc(&arena, CWD_LENGTH, char);
    char buffer_after[CWD_LENGTH]; // need to change directory back after test so next tests work

    if (!getcwd(buffer, CWD_LENGTH)) {
        ARENA_TEST_TEARDOWN;
        SCRATCH_ARENA_TEST_TEARDOWN;
        eassert(false);
    }

    Str target = Str_Empty;
    z(&target, buffer, &db, &arena, scratch_arena);

    if (!getcwd(buffer_after, CWD_LENGTH)) {
        ARENA_TEST_TEARDOWN;
        SCRATCH_ARENA_TEST_TEARDOWN;
        eassert(false);
    }

    eassert(strcmp(buffer, buffer_after) != 0);
    eassert(strcmp(buffer_after, getenv("HOME")) == 0);

    if (chdir(buffer) == -1) { // remove when database file location support added
        perror("Couldn't change back to previous directory");
        ARENA_TEST_TEARDOWN;
        SCRATCH_ARENA_TEST_TEARDOWN;
        eassert(false);
    }

    ARENA_TEST_TEARDOWN;
    SCRATCH_ARENA_TEST_TEARDOWN;
}

void z_no_match_change_directory_test()
{
    ARENA_TEST_SETUP;
    SCRATCH_ARENA_TEST_SETUP;

    z_Database db = {0};
    eassert(z_init(&config_location, &db, &arena) == Z_SUCCESS);
    eassert(db.count == 2);

    char* buffer = arena_malloc(&arena, CWD_LENGTH, char);
    char buffer_after[CWD_LENGTH]; // need to change directory back after test so next tests work

    if (!getcwd(buffer, CWD_LENGTH)) {
        ARENA_TEST_TEARDOWN;
        SCRATCH_ARENA_TEST_TEARDOWN;
        eassert(false);
    }

    Str target = Str_Lit("zzz");
    z(&target, buffer, &db, &arena, scratch_arena);

    if (!getcwd(buffer_after, CWD_LENGTH)) {
        ARENA_TEST_TEARDOWN;
        SCRATCH_ARENA_TEST_TEARDOWN;
        eassert(false);
    }

    eassert(strcmp(buffer, buffer_after) == 0);

    if (chdir(buffer) == -1) { // remove when directory location added
        perror("Couldn't change back to previous directory");
        ARENA_TEST_TEARDOWN;
        SCRATCH_ARENA_TEST_TEARDOWN;
        eassert(false);
    }

    ARENA_TEST_TEARDOWN;
    SCRATCH_ARENA_TEST_TEARDOWN;
}

void z_valid_subdirectory_change_directory_test()
{
    ARENA_TEST_SETUP;
    SCRATCH_ARENA_TEST_SETUP;

    z_Database db = {0};
    eassert(z_init(&config_location, &db, &arena) == Z_SUCCESS);
    eassert(db.count == 2);

    char* buffer = arena_malloc(&arena, CWD_LENGTH, char);
    char buffer_after[CWD_LENGTH]; // need to change directory back after test so next tests work

    if (!getcwd(buffer, CWD_LENGTH)) {
        ARENA_TEST_TEARDOWN;
        SCRATCH_ARENA_TEST_TEARDOWN;
        eassert(false);
    }

    Str target = Str_Lit("tests");
    z(&target, buffer, &db, &arena, scratch_arena);

    if (!getcwd(buffer_after, CWD_LENGTH)) {
        ARENA_TEST_TEARDOWN;
        SCRATCH_ARENA_TEST_TEARDOWN;
        eassert(false);
    }

    eassert(strcmp(buffer, buffer_after) != 0);

    if (chdir(buffer) == -1) { // remove when database file location support added
        perror("Couldn't change back to previous directory");
        ARENA_TEST_TEARDOWN;
        SCRATCH_ARENA_TEST_TEARDOWN;
        eassert(false);
    }

    ARENA_TEST_TEARDOWN;
    SCRATCH_ARENA_TEST_TEARDOWN;
}

void z_empty_database_valid_subdirectory_change_directory_test()
{
    remove(Z_DATABASE_FILE);
    ARENA_TEST_SETUP;
    SCRATCH_ARENA_TEST_SETUP;

    z_Database db = {0};
    eassert(z_init(&config_location, &db, &arena) == Z_SUCCESS);
    eassert(db.count == 0);

    char* buffer = arena_malloc(&arena, CWD_LENGTH, char);
    char buffer_after[CWD_LENGTH]; // need to change directory back after test so next tests work

    if (!getcwd(buffer, CWD_LENGTH)) {
        ARENA_TEST_TEARDOWN;
        SCRATCH_ARENA_TEST_TEARDOWN;
        eassert(false);
    }

    Str target = Str_Lit("tests");
    z(&target, buffer, &db, &arena, scratch_arena);

    if (!getcwd(buffer_after, CWD_LENGTH)) {
        ARENA_TEST_TEARDOWN;
        SCRATCH_ARENA_TEST_TEARDOWN;
        eassert(false);
    }

    eassert(strcmp(buffer, buffer_after) != 0);

    if (chdir(buffer) == -1) { // remove when database file location support added
        perror("Couldn't change back to previous directory");
        ARENA_TEST_TEARDOWN;
        SCRATCH_ARENA_TEST_TEARDOWN;
        eassert(false);
    }

    ARENA_TEST_TEARDOWN;
    SCRATCH_ARENA_TEST_TEARDOWN;
}

// checks that when multiple entries are contained in another, it chooses the correct entry.
void z_contains_correct_match_test()
{
    ARENA_TEST_SETUP;
    SCRATCH_ARENA_TEST_SETUP;

    z_Database db = {0};
    eassert(z_init(&config_location, &db, &arena) == Z_SUCCESS);
    eassert(db.count == 2);

    // "<tmp>/PersonalRepos"
    // "<tmp>/PersonalRepos/shells"

    char* buffer = arena_malloc(&arena, CWD_LENGTH, char);
    char buffer_after[CWD_LENGTH]; // need to change directory back after test so next tests work

    if (!getcwd(buffer, CWD_LENGTH)) {
        ARENA_TEST_TEARDOWN;
        SCRATCH_ARENA_TEST_TEARDOWN;
        eassert(false);
    }

    Str target = Str_Lit("PersonalRepos");
    z(&target, buffer, &db, &arena, scratch_arena);
    char* path = shells_path.value;

    if (!getcwd(buffer_after, CWD_LENGTH)) {
        ARENA_TEST_TEARDOWN;
        SCRATCH_ARENA_TEST_TEARDOWN;
        eassert(false);
    }

    eassert(strcmp(buffer, buffer_after));
    eassert(!strcmp(buffer_after, path));

    if (chdir(buffer) == -1) { // remove when database file location support added
        perror("Couldn't change back to previous directory");
        ARENA_TEST_TEARDOWN;
        SCRATCH_ARENA_TEST_TEARDOWN;
        eassert(false);
    }

    ARENA_TEST_TEARDOWN;
    SCRATCH_ARENA_TEST_TEARDOWN;
}

void z_crashing_input_test()
{
    ARENA_TEST_SETUP;
    SCRATCH_ARENA_TEST_SETUP;

    z_Database db = {0};
    eassert(z_init(&config_location, &db, &arena) == Z_SUCCESS);
    eassert(db.count == 2);

    char* buffer = arena_malloc(&arena, CWD_LENGTH, char);
    Str target = Str_Lit("");
    z(&target, buffer, &db, &arena, scratch_arena);

    // not crashing is a test passed

    ARENA_TEST_TEARDOWN;
    SCRATCH_ARENA_TEST_TEARDOWN;
}

/* z_resolve: like z but returns the directory instead of changing to it (used by ncsh-bash) */
static z_Database z_resolve_test_db(Arena* restrict arena)
{
    z_Database db = {0};
    Str shells = shells_path;
    Str ttytest2 = ttytest2_path;
    z_add(&shells, &db, arena);
    z_add(&ttytest2, &db, arena);
    return db;
}

void z_resolve_database_match_does_not_change_directory_test()
{
    ARENA_TEST_SETUP;
    SCRATCH_ARENA_TEST_SETUP;
    z_Database db = z_resolve_test_db(&arena);
    double rank_before = db.dirs[1].rank;

    char cwd[CWD_LENGTH];
    eassert(getcwd(cwd, CWD_LENGTH));
    Str target = Str_Lit("ttytest");
    Str output = {0};
    eassert(z_resolve(&target, cwd, &db, &arena, scratch_arena, &output) == Z_SUCCESS);
    eassert(output.value && !strcmp(output.value, ttytest2_path.value));
    eassert(db.dirs[1].rank > rank_before);

    char cwd_after[CWD_LENGTH];
    eassert(getcwd(cwd_after, CWD_LENGTH) && !strcmp(cwd, cwd_after));

    ARENA_TEST_TEARDOWN;
    SCRATCH_ARENA_TEST_TEARDOWN;
}

void z_resolve_subdirectory_adds_entry_test()
{
    ARENA_TEST_SETUP;
    SCRATCH_ARENA_TEST_SETUP;
    z_Database db = {0};

    // like z, z_resolve expects cwd to be the current working directory
    char cwd[CWD_LENGTH];
    eassert(getcwd(cwd, CWD_LENGTH));
    eassert(!chdir(shells_path.value));
    Str target = Str_Lit("ncsh");
    Str output = {0};
    enum z_Result result = z_resolve(&target, shells_path.value, &db, &arena, scratch_arena, &output);
    eassert(!chdir(cwd));
    eassert(result == Z_SUCCESS);
    eassert(output.value && !strcmp(output.value, "ncsh")); // relative to cwd
    eassert(db.count == 1);
    eassert(!strcmp(db.dirs[0].path.value, ncsh_path.value));

    ARENA_TEST_TEARDOWN;
    SCRATCH_ARENA_TEST_TEARDOWN;
}

void z_resolve_no_match_test()
{
    ARENA_TEST_SETUP;
    SCRATCH_ARENA_TEST_SETUP;
    z_Database db = z_resolve_test_db(&arena);

    char cwd[CWD_LENGTH];
    eassert(getcwd(cwd, CWD_LENGTH));
    Str target = Str_Lit("zzz_no_such_dir");
    Str output = {0};
    eassert(z_resolve(&target, cwd, &db, &arena, scratch_arena, &output) != Z_SUCCESS);
    eassert(!output.value);
    eassert(db.count == 2);

    ARENA_TEST_TEARDOWN;
    SCRATCH_ARENA_TEST_TEARDOWN;
}

void z_resolve_stale_entry_falls_back_to_target_test()
{
    ARENA_TEST_SETUP;
    SCRATCH_ARENA_TEST_SETUP;
    z_Database db = {0};
    Str stale = Str_Lit("/nonexistent_ncsh_z_test/ncsh");
    z_add(&stale, &db, &arena);

    // the database match no longer exists, but ncsh is a subdirectory of cwd
    Str target = Str_Lit("ncsh");
    Str output = {0};
    eassert(z_resolve(&target, shells_path.value, &db, &arena, scratch_arena, &output) == Z_FAILURE);

    char cwd[CWD_LENGTH];
    eassert(getcwd(cwd, CWD_LENGTH));
    eassert(!chdir(shells_path.value));
    output = Str_Empty;
    enum z_Result result = z_resolve(&target, shells_path.value, &db, &arena, scratch_arena, &output);
    eassert(!chdir(cwd));
    eassert(result == Z_SUCCESS);
    eassert(output.value && !strcmp(output.value, "ncsh"));
    eassert(db.count == 2);

    ARENA_TEST_TEARDOWN;
    SCRATCH_ARENA_TEST_TEARDOWN;
}

void z_resolve_home_dot_dotdot_test()
{
    ARENA_TEST_SETUP;
    SCRATCH_ARENA_TEST_SETUP;
    z_Database db = {0};
    char cwd[CWD_LENGTH];
    eassert(getcwd(cwd, CWD_LENGTH));

    Str output = {0};
    eassert(z_resolve(NULL, cwd, &db, &arena, scratch_arena, &output) == Z_SUCCESS);
    eassert(output.value && !strcmp(output.value, getenv("HOME")));

    Str dot = Str_Lit(".");
    eassert(z_resolve(&dot, cwd, &db, &arena, scratch_arena, &output) == Z_SUCCESS);
    eassert(!strcmp(output.value, "."));

    Str dotdot = Str_Lit("..");
    eassert(z_resolve(&dotdot, cwd, &db, &arena, scratch_arena, &output) == Z_SUCCESS);
    eassert(!strcmp(output.value, ".."));
    eassert(db.count == 0);

    ARENA_TEST_TEARDOWN;
    SCRATCH_ARENA_TEST_TEARDOWN;
}

/* The tests from here on don't depend on each other: each one has its own database in the test directory */
static char own_db_buf[PATH_MAX + sizeof(Z_DATABASE_FILE)];

/* z_own_db_location
 * The config location for a database in the test directory that doesn't exist yet.
 */
static Str z_own_db_location()
{
    static char location[PATH_MAX + 1];
    snprintf(location, sizeof(location), "%s/", test_root);
    snprintf(own_db_buf, sizeof(own_db_buf), "%s%s", location, Z_DATABASE_FILE);
    remove(own_db_buf);
    return Str_Get(location);
}

static bool z_own_db_exists()
{
    return !access(own_db_buf, F_OK);
}

static void z_own_db_write(const char* restrict bytes, size_t n)
{
    FILE* file = fopen(own_db_buf, "wb");
    if (!file || fwrite(bytes, 1, n, file) != n || fclose(file)) {
        perror("z tests: could not write test database");
        exit(EXIT_FAILURE);
    }
}

/* z_entry_bytes
 * Add an entry to bytes the way it is in the database file. length is what the file says, n is how much there is.
 */
static size_t z_entry_bytes(char* restrict bytes, uint32_t length, const char* restrict path, size_t n)
{
    double rank = 2;
    time_t last_accessed = 1000;
    size_t used = 0;
    memcpy(bytes, &rank, sizeof(rank));
    used += sizeof(rank);
    memcpy(bytes + used, &last_accessed, sizeof(last_accessed));
    used += sizeof(last_accessed);
    memcpy(bytes + used, &length, sizeof(length));
    used += sizeof(length);
    memcpy(bytes + used, path, n);
    return used + n;
}

/* z_output
 * What print writes to stdout.
 */
static void z_output(void (*print)(z_Database* restrict db), z_Database* restrict db, char* restrict out, size_t n)
{
    FILE* file = tmpfile();
    fflush(stdout);
    int saved = dup(STDOUT_FILENO);
    if (!file || saved == -1 || dup2(fileno(file), STDOUT_FILENO) == -1) {
        perror("z tests: could not redirect stdout");
        exit(EXIT_FAILURE);
    }
    print(db);
    fflush(stdout);
    dup2(saved, STDOUT_FILENO);
    close(saved);
    rewind(file);
    out[fread(out, 1, n - 1, file)] = '\0';
    fclose(file);
}

/* saving and loading */

void z_exit_saves_all_entries_test()
{
    ARENA_TEST_SETUP;
    Str location = z_own_db_location();
    z_Database db = {0};
    eassert(z_init(&location, &db, &arena) == Z_SUCCESS);
    eassert(z_add(&repos_path, &db, &arena) == Z_SUCCESS);
    eassert(z_add(&shells_path, &db, &arena) == Z_SUCCESS);
    eassert(z_add(&shells_path, &db, &arena) == Z_SUCCESS);
    eassert(z_exit(&db, arena) == Z_SUCCESS);

    z_Database read = {0};
    eassert(z_init(&location, &read, &arena) == Z_SUCCESS);
    eassert(read.count == 2);
    for (size_t i = 0; i < 2; ++i) {
        eassert(estrcmp(read.dirs[i].path, db.dirs[i].path));
        eassert(read.dirs[i].rank == db.dirs[i].rank);
        eassert(read.dirs[i].last_accessed == db.dirs[i].last_accessed);
    }
    eassert(read.dirs[1].rank == 2);
    ARENA_TEST_TEARDOWN;
}

void z_exit_saves_removal_of_last_entry_test()
{
    ARENA_TEST_SETUP;
    Str location = z_own_db_location();
    z_Database db = {0};
    eassert(z_init(&location, &db, &arena) == Z_SUCCESS);
    eassert(z_add(&repos_path, &db, &arena) == Z_SUCCESS);
    eassert(z_exit(&db, arena) == Z_SUCCESS);
    eassert(z_remove(&repos_path, &db, &arena) == Z_SUCCESS);
    eassert(z_exit(&db, arena) == Z_SUCCESS);

    z_Database read = {0};
    eassert(z_init(&location, &read, &arena) == Z_SUCCESS);
    eassert(read.count == 0);
    ARENA_TEST_TEARDOWN;
}

void z_exit_without_changes_does_not_write_test()
{
    ARENA_TEST_SETUP;
    SCRATCH_ARENA_TEST_SETUP;
    Str location = z_own_db_location();
    z_Database db = {0};
    eassert(z_init(&location, &db, &arena) == Z_SUCCESS);
    eassert(z_add(&ttytest2_path, &db, &arena) == Z_SUCCESS);
    eassert(z_exit(&db, arena) == Z_SUCCESS);

    // another shell's database would be overwritten with what this one read earlier
    z_Database read = {0};
    eassert(z_init(&location, &read, &arena) == Z_SUCCESS);
    eassert(read.count == 1);
    remove(own_db_buf);
    Str output = {0};
    eassert(z_resolve(&Str_Lit(".."), shells_path.value, &read, &arena, scratch_arena, &output) == Z_SUCCESS);
    eassert(z_exit(&read, arena) == Z_SUCCESS);
    eassert(!z_own_db_exists());

    eassert(z_exit(&db, arena) == Z_SUCCESS); // saved already
    eassert(!z_own_db_exists());

    eassert(z_resolve(&Str_Lit("ttytest"), shells_path.value, &read, &arena, scratch_arena, &output) == Z_SUCCESS);
    eassert(z_exit(&read, arena) == Z_SUCCESS); // its rank changed
    eassert(z_own_db_exists());
    ARENA_TEST_TEARDOWN;
    SCRATCH_ARENA_TEST_TEARDOWN;
}

static void z_add_numbered(size_t from, size_t to, z_Database* restrict db, Arena* restrict arena)
{
    char path[32];
    for (size_t i = from; i < to; ++i) {
        snprintf(path, sizeof(path), "/numbered/%zu", i);
        if (z_add(&Str_Get(path), db, arena) != Z_SUCCESS) {
            etest_failed_internal();
        }
    }
}

static bool z_has(Str path, const z_Database* restrict db)
{
    for (size_t i = 0; i < db->count; ++i) {
        if (estrcmp(path, db->dirs[i].path)) {
            return true;
        }
    }
    return false;
}

void z_full_database_replaces_lowest_score_test()
{
    ARENA_TEST_SETUP;
    Str location = z_own_db_location();
    z_Database db = {0};
    eassert(z_init(&location, &db, &arena) == Z_SUCCESS);
    z_add_numbered(0, NCSH_Z_MAX, &db, &arena);
    eassert(db.count == NCSH_Z_MAX);

    db.dirs[3].last_accessed -= 2 * Z_WEEK; // visited often, but long ago
    db.dirs[3].rank = 8;
    db.dirs[7].last_accessed -= 2 * Z_WEEK;
    eassert(z_add(&Str_Lit("/one/more"), &db, &arena) == Z_SUCCESS);
    eassert(db.count == NCSH_Z_MAX);
    eassert(z_has(Str_Lit("/one/more"), &db));
    eassert(!z_has(Str_Lit("/numbered/7"), &db));
    eassert(z_has(Str_Lit("/numbered/3"), &db));

    eassert(z_database_add(&Str_Lit("more"), "/two", sizeof("/two"), &db, &arena) == Z_SUCCESS);
    eassert(db.count == NCSH_Z_MAX);
    eassert(z_has(Str_Lit("/two/more"), &db));
    eassert(!z_has(Str_Lit("/numbered/3"), &db));

    eassert(z_exit(&db, arena) == Z_SUCCESS);
    z_Database read = {0};
    eassert(z_init(&location, &read, &arena) == Z_SUCCESS);
    eassert(read.count == NCSH_Z_MAX);
    for (size_t i = 0; i < db.count; ++i) {
        eassert(z_has(db.dirs[i].path, &read));
    }
    ARENA_TEST_TEARDOWN;
}

void z_max_set_test()
{
    struct {
        char* value;
        size_t expected;
    } values[] = {
        {.value = NULL, .expected = NCSH_Z_MAX}, {.value = "", .expected = NCSH_Z_MAX},
        {.value = "0", .expected = NCSH_Z_MAX},  {.value = "-5", .expected = NCSH_Z_MAX},
        {.value = "-", .expected = NCSH_Z_MAX},  {.value = "many", .expected = NCSH_Z_MAX},
        {.value = "1", .expected = 1},           {.value = "1000", .expected = 1000},
        {.value = "99999999999999999999", .expected = Z_MAX_LIMIT},
    };
    for (size_t i = 0; i < sizeof(values) / sizeof(values[0]); ++i) {
        z_Database db = {0};
        z_max_set(values[i].value ? Str_Get(values[i].value) : Str_Empty, &db);
        eassert(db.max == values[i].expected);
    }
}

void z_max_larger_test()
{
    ARENA_TEST_SETUP;
    Str location = z_own_db_location();
    z_Database db = {0};
    eassert(z_init(&location, &db, &arena) == Z_SUCCESS);
    z_max_set(Str_Lit("1000"), &db);
    z_add_numbered(0, 1001, &db, &arena);
    eassert(db.count == 1000);
    eassert(z_exit(&db, arena) == Z_SUCCESS);

    // a shell with a smaller setting doesn't throw the others away, its entries replace the ones with the lowest score
    z_Database read = {0};
    eassert(z_init(&location, &read, &arena) == Z_SUCCESS);
    eassert(read.count == 1000);
    eassert(z_add(&Str_Lit("/one/more"), &read, &arena) == Z_SUCCESS);
    eassert(read.count == 1000);
    eassert(z_exit(&read, arena) == Z_SUCCESS);
    z_Database again = {0};
    eassert(z_init(&location, &again, &arena) == Z_SUCCESS);
    eassert(again.count == 1000);
    eassert(z_has(Str_Lit("/one/more"), &again));
    ARENA_TEST_TEARDOWN;
}

/* several shells with the same database */

void z_exit_keeps_changes_of_other_shells_test()
{
    ARENA_TEST_SETUP;
    Str location = z_own_db_location();
    z_Database first = {0};
    eassert(z_init(&location, &first, &arena) == Z_SUCCESS);
    eassert(z_add(&Str_Lit("/common"), &first, &arena) == Z_SUCCESS);
    eassert(z_add(&Str_Lit("/removed/by/first"), &first, &arena) == Z_SUCCESS);
    eassert(z_add(&Str_Lit("/removed/by/second"), &first, &arena) == Z_SUCCESS);
    eassert(z_add(&Str_Lit("/removed/and/added"), &first, &arena) == Z_SUCCESS);
    eassert(z_add(&Str_Lit("/removed/and/added"), &first, &arena) == Z_SUCCESS);
    eassert(z_exit(&first, arena) == Z_SUCCESS);
    z_Database second = {0};
    eassert(z_init(&location, &second, &arena) == Z_SUCCESS);

    eassert(z_add(&Str_Lit("/common"), &first, &arena) == Z_SUCCESS);
    eassert(z_add(&Str_Lit("/from/first"), &first, &arena) == Z_SUCCESS);
    eassert(z_remove(&Str_Lit("/removed/by/first"), &first, &arena) == Z_SUCCESS);
    eassert(z_remove(&Str_Lit("/removed/and/added"), &first, &arena) == Z_SUCCESS);
    eassert(z_add(&Str_Lit("/removed/and/added"), &first, &arena) == Z_SUCCESS);
    eassert(z_add(&Str_Lit("/common"), &second, &arena) == Z_SUCCESS);
    eassert(z_add(&Str_Lit("/common"), &second, &arena) == Z_SUCCESS);
    second.dirs[0].last_accessed = first.dirs[0].last_accessed + 50;
    eassert(z_add(&Str_Lit("/from/second"), &second, &arena) == Z_SUCCESS);
    eassert(z_remove(&Str_Lit("/removed/by/second"), &second, &arena) == Z_SUCCESS);
    time_t last_accessed = second.dirs[0].last_accessed;
    eassert(z_exit(&second, arena) == Z_SUCCESS);
    eassert(z_exit(&first, arena) == Z_SUCCESS);

    z_Database read = {0};
    eassert(z_init(&location, &read, &arena) == Z_SUCCESS);
    eassert(read.count == 4);
    eassert(estrcmp(read.dirs[0].path, Str_Lit("/common")));
    eassert(read.dirs[0].rank == 4); // 1 at first, then 1 and 2 more
    eassert(read.dirs[0].last_accessed == last_accessed); // the latest one, not the one of the last shell
    eassert(z_has(Str_Lit("/from/first"), &read));
    eassert(z_has(Str_Lit("/from/second"), &read));
    for (size_t i = 0; i < read.count; ++i) {
        if (estrcmp(read.dirs[i].path, Str_Lit("/removed/and/added"))) {
            eassert(read.dirs[i].rank == 1);
        }
    }

    // what was saved isn't counted again the next time
    eassert(z_add(&Str_Lit("/common"), &first, &arena) == Z_SUCCESS);
    eassert(z_add(&Str_Lit("/removed/by/first"), &second, &arena) == Z_SUCCESS);
    eassert(z_exit(&second, arena) == Z_SUCCESS);
    eassert(z_exit(&first, arena) == Z_SUCCESS);
    z_Database again = {0};
    eassert(z_init(&location, &again, &arena) == Z_SUCCESS);
    eassert(again.dirs[0].rank == 5);
    eassert(z_has(Str_Lit("/removed/by/first"), &again));
    ARENA_TEST_TEARDOWN;
}

/* nothing can be merged with a file that's gone or can't be read: the shell's whole database is saved */
void z_exit_replaces_missing_or_corrupted_file_test()
{
    ARENA_TEST_SETUP;
    Str location = z_own_db_location();
    for (size_t corrupted = 0; corrupted < 2; ++corrupted) {
        z_own_db_location();
        z_Database db = {0};
        eassert(z_init(&location, &db, &arena) == Z_SUCCESS);
        eassert(z_add(&Str_Lit("/first"), &db, &arena) == Z_SUCCESS);
        eassert(z_exit(&db, arena) == Z_SUCCESS);
        remove(own_db_buf);
        if (corrupted) {
            z_own_db_write("abcdefgh", 8);
        }
        eassert(z_add(&Str_Lit("/second"), &db, &arena) == Z_SUCCESS);
        eassert(z_exit(&db, arena) == Z_SUCCESS);

        z_Database read = {0};
        eassert(z_init(&location, &read, &arena) == Z_SUCCESS);
        eassert(read.count == 2);
    }
    ARENA_TEST_TEARDOWN;
}

/* shells that save at the same time wait for each other */
void z_exit_at_the_same_time_test()
{
    constexpr int shells = 8;
    constexpr int rounds = 20;
    ARENA_TEST_SETUP;
    Str location = z_own_db_location();
    z_own_db_write("", 0);
    fflush(stdout);
    for (int shell = 0; shell < shells; ++shell) {
        pid_t pid = fork();
        if (pid) {
            eassert(pid != -1);
            continue;
        }
        int devnull = open("/dev/null", O_WRONLY);
        dup2(devnull, STDOUT_FILENO);
        bool ok = devnull != -1;
        for (int round = 0; round < rounds; ++round) {
            z_Database db = {0};
            char path[64];
            snprintf(path, sizeof(path), "/shell/%d/%d", shell, round);
            ok = ok && z_init(&location, &db, &arena) == Z_SUCCESS;
            z_max_set(Str_Lit("1000"), &db);
            ok = ok && z_add(&Str_Lit("/common"), &db, &arena) == Z_SUCCESS;
            ok = ok && z_add(&Str_Get(path), &db, &arena) == Z_SUCCESS;
            ok = ok && z_exit(&db, arena) == Z_SUCCESS;
        }
        coverage_dump();
        _exit(ok ? EXIT_SUCCESS : EXIT_FAILURE);
    }
    bool all_ok = true;
    int status;
    while (wait(&status) > 0) {
        all_ok = all_ok && !status;
    }
    eassert(all_ok);

    z_Database read = {0};
    eassert(z_init(&location, &read, &arena) == Z_SUCCESS);
    eassert(read.count == shells * rounds + 1);
    for (size_t i = 0; i < read.count; ++i) {
        eassert(read.dirs[i].rank == (estrcmp(read.dirs[i].path, Str_Lit("/common")) ? shells * rounds : 1));
    }
    ARENA_TEST_TEARDOWN;
}

/* however much of the file is missing, the entries before that are kept and the shell can start */
void z_read_truncated_database_test()
{
    ARENA_TEST_SETUP;
    Str location = z_own_db_location();
    Str paths[] = {Str_Lit("/one"), Str_Lit("/second"), Str_Lit("/the/third")};
    char bytes[256];
    size_t ends[4];
    uint32_t count = 3;
    memcpy(bytes, &count, sizeof(count));
    ends[0] = sizeof(count);
    for (size_t i = 0; i < 3; ++i) {
        ends[i + 1] = ends[i] + z_entry_bytes(bytes + ends[i], (uint32_t)paths[i].length, paths[i].value, paths[i].length);
    }

    for (size_t n = 0; n <= ends[3]; ++n) {
        z_own_db_write(bytes, n);
        z_Database db = {0};
        eassert(z_init(&location, &db, &arena) == Z_SUCCESS);
        size_t expected = (size_t)(n >= ends[1]) + (size_t)(n >= ends[2]) + (size_t)(n >= ends[3]);
        eassert(db.count == expected);
        for (size_t i = 0; i < expected; ++i) {
            eassert(estrcmp(db.dirs[i].path, paths[i]));
        }
    }
    ARENA_TEST_TEARDOWN;
}

void z_read_bad_entries_test()
{
    ARENA_TEST_SETUP;
    Str location = z_own_db_location();
    struct {
        uint32_t length;
        const char* path;
    } bad[] = {
        {.length = 0, .path = "/bad"},          {.length = 1, .path = "\0bad"},
        {.length = UINT32_MAX, .path = "/bad"}, {.length = PATH_MAX + 1, .path = "/bad"},
        {.length = 4, .path = "/bad"}, // no null terminator
        {.length = 5, .path = "/b\0d"},
    };
    for (size_t i = 0; i < sizeof(bad) / sizeof(bad[0]); ++i) {
        char bytes[256];
        uint32_t count = 2;
        memcpy(bytes, &count, sizeof(count));
        size_t n = sizeof(count);
        n += z_entry_bytes(bytes + n, sizeof("/good"), "/good", sizeof("/good"));
        n += z_entry_bytes(bytes + n, bad[i].length, bad[i].path, 5);
        z_own_db_write(bytes, n);

        z_Database db = {0};
        eassert(z_init(&location, &db, &arena) == Z_SUCCESS);
        eassert(db.count == 1);
        eassert(estrcmp(db.dirs[0].path, Str_Lit("/good")));
    }
    ARENA_TEST_TEARDOWN;
}

void z_read_count_over_limit_test()
{
    ARENA_TEST_SETUP;
    Str location = z_own_db_location();
    static char bytes[4 + (Z_MAX_LIMIT + 1) * 32];
    uint32_t count = Z_MAX_LIMIT + 1;
    memcpy(bytes, &count, sizeof(count));
    size_t n = sizeof(count);
    for (uint32_t i = 0; i < count; ++i) {
        n += z_entry_bytes(bytes + n, sizeof("/entry"), "/entry", sizeof("/entry"));
    }
    z_own_db_write(bytes, n);

    z_Database db = {0};
    eassert(z_init(&location, &db, &arena) == Z_SUCCESS);
    eassert(db.count == Z_MAX_LIMIT);
    eassert(estrcmp(db.dirs[db.count - 1].path, Str_Lit("/entry")));
    ARENA_TEST_TEARDOWN;
}

void z_init_bad_location_test()
{
    ARENA_TEST_SETUP;
    z_Database db = {0};
    eassert(z_init(&Str_Empty, &db, &arena) == Z_NULL_REFERENCE);
    eassert(!db.database_file);

    Str location = {.value = arena_malloc(&arena, PATH_MAX, char), .length = PATH_MAX};
    memset(location.value, 'a', PATH_MAX - 1);
    eassert(z_init(&location, &db, &arena) == Z_FILE_LENGTH_TOO_LARGE);
    eassert(!db.database_file);

    // the shell works without a database file
    eassert(z_init(&Str_Lit("/nonexistent_ncsh_z_test/"), &db, &arena) == Z_SUCCESS);
    eassert(db.count == 0);
    ARENA_TEST_TEARDOWN;
}

void z_exit_write_errors_test()
{
    ARENA_TEST_SETUP;
    Str location = z_own_db_location();
    z_Database db = {0};
    eassert(z_init(&location, &db, &arena) == Z_SUCCESS);
    eassert(z_add(&repos_path, &db, &arena) == Z_SUCCESS);

    char* file = db.database_file;
    db.database_file = NULL;
    eassert(z_exit(&db, arena) == Z_NULL_REFERENCE);
    db.database_file = "/nonexistent_ncsh_z_test/db";
    eassert(z_exit(&db, arena) == Z_FILE_ERROR);
    db.database_file = shells_path.value; // can't be replaced by a file
    eassert(z_exit(&db, arena) == Z_FILE_ERROR);
    char* too_long = arena_malloc(&arena, PATH_MAX, char);
    memset(too_long, 'a', PATH_MAX - 1);
    db.database_file = too_long;
    eassert(z_exit(&db, arena) == Z_FILE_LENGTH_TOO_LARGE);

    db.database_file = file;
    eassert(z_exit(&db, arena) == Z_SUCCESS); // still has to be saved after the failures
    z_Database read = {0};
    eassert(z_init(&location, &read, &arena) == Z_SUCCESS);
    eassert(read.count == 1);
    ARENA_TEST_TEARDOWN;
}

/* the disk is full: the database file that's there stays */
void z_exit_disk_full_test()
{
    ARENA_TEST_SETUP;
    Str location = z_own_db_location();
    z_Database db = {0};
    eassert(z_init(&location, &db, &arena) == Z_SUCCESS);
    eassert(z_add(&repos_path, &db, &arena) == Z_SUCCESS);
    eassert(z_exit(&db, arena) == Z_SUCCESS);

    char tmp_file[sizeof(own_db_buf) + 32];
    snprintf(tmp_file, sizeof(tmp_file), "%s.%d.tmp", own_db_buf, (int)getpid());
    char path[256] = {0};
    memset(path, 'a', sizeof(path) - 1);
    path[0] = '/';
    for (size_t entries = 1; entries <= 100; entries += 99) { // fails when closing the file, and while writing
        while (db.count <= entries) {
            snprintf(path + 200, 10, "%zu", db.count);
            eassert(z_add(&Str_Get(path), &db, &arena) == Z_SUCCESS);
        }
        eassert(!symlink("/dev/full", tmp_file));
        eassert(z_exit(&db, arena) == Z_FILE_ERROR);
        eassert(access(tmp_file, F_OK));

        z_Database read = {0};
        eassert(z_init(&location, &read, &arena) == Z_SUCCESS);
        eassert(read.count == 1);
    }
    ARENA_TEST_TEARDOWN;
}

/* adding and removing */

void z_add_after_remove_starts_with_new_rank_test()
{
    ARENA_TEST_SETUP;
    z_Database db = {0};
    for (size_t i = 0; i < 3; ++i) {
        eassert(z_add(&Str_Lit("/first"), &db, &arena) == Z_SUCCESS);
        eassert(z_add(&Str_Lit("/second"), &db, &arena) == Z_SUCCESS);
    }
    eassert(z_remove(&Str_Lit("/first"), &db, &arena) == Z_SUCCESS);
    eassert(db.count == 1);
    eassert(estrcmp(db.dirs[0].path, Str_Lit("/second")));
    eassert(db.dirs[0].rank == 3);

    eassert(z_add(&Str_Lit("/third"), &db, &arena) == Z_SUCCESS);
    eassert(db.dirs[1].rank == 1);
    ARENA_TEST_TEARDOWN;
}

void z_remove_bad_parameters_test()
{
    ARENA_TEST_SETUP;
    z_Database db = {0};
    eassert(z_add(&Str_Lit("/first"), &db, &arena) == Z_SUCCESS);
    eassert(z_remove(NULL, &db, &arena) == Z_NULL_REFERENCE);
    eassert(z_remove(&Str_Empty, &db, &arena) == Z_NULL_REFERENCE);
    eassert(z_remove(&Str_Lit(""), &db, &arena) == Z_BAD_STRING);
    eassert(z_remove(&Str("/first", 3), &db, &arena) == Z_BAD_STRING);
    eassert(z_remove(&Str_Lit("/other"), &db, &arena) == Z_MATCH_NOT_FOUND);
    eassert(db.count == 1);
    ARENA_TEST_TEARDOWN;
}

/* z add and z rm find the same entry however its path is written, and never store a path that depends on cwd */
void z_add_and_remove_relative_paths_test()
{
    ARENA_TEST_SETUP;
    char cwd[CWD_LENGTH];
    eassert(getcwd(cwd, CWD_LENGTH));
    eassert(!chdir(shells_path.value));
    Str same[] = {Str_Lit("ncsh"), Str_Lit("./ncsh"), Str_Lit("ncsh/"), Str_Lit("../shells//ncsh/."), ncsh_path};
    for (size_t i = 0; i < sizeof(same) / sizeof(same[0]); ++i) {
        z_Database db = {0};
        eassert(z_add(&same[i], &db, &arena) == Z_SUCCESS);
        eassert(z_add(&ncsh_path, &db, &arena) == Z_SUCCESS);
        eassert(db.count == 1);
        eassert(estrcmp(db.dirs[0].path, ncsh_path));
        eassert(z_remove(&same[i], &db, &arena) == Z_SUCCESS);
        eassert(db.count == 0);
    }

    z_Database db = {0};
    eassert(z_add(&Str_Lit("."), &db, &arena) == Z_SUCCESS);
    eassert(estrcmp(db.dirs[0].path, shells_path));
    eassert(z_add(&Str_Lit("/"), &db, &arena) == Z_SUCCESS);
    eassert(estrcmp(db.dirs[1].path, Str_Lit("/")));
    eassert(z_add(&Str_Lit("../nonexistent"), &db, &arena) == Z_CANNOT_PROCESS);
    eassert(z_remove(&Str_Lit("../nonexistent"), &db, &arena) == Z_MATCH_NOT_FOUND);
    eassert(db.count == 2);
    eassert(!chdir(cwd));
    ARENA_TEST_TEARDOWN;
}

void z_add_keeps_name_of_symlink_test()
{
    ARENA_TEST_SETUP;
    char link[PATH_MAX + 8];
    snprintf(link, sizeof(link), "%s/work", test_root);
    eassert(!symlink(ncsh_path.value, link));
    z_Database db = {0};
    eassert(z_add(&Str_Get(link), &db, &arena) == Z_SUCCESS);
    remove(link);
    eassert(estrcmp(db.dirs[0].path, Str_Get(link)));
    ARENA_TEST_TEARDOWN;
}

/* earlier versions added entries like these, z rm has to be able to remove them */
void z_remove_entry_as_stored_test()
{
    ARENA_TEST_SETUP;
    z_Database db = {.count = 2,
                     .dirs = (z_Directory[]){{.path = Str_Lit("/home//usr/bin")}, {.path = Str_Lit("relative")}}};
    eassert(z_remove(&Str_Lit("/home//usr/bin"), &db, &arena) == Z_SUCCESS);
    eassert(z_remove(&Str_Lit("relative"), &db, &arena) == Z_SUCCESS);
    eassert(db.count == 0);
    ARENA_TEST_TEARDOWN;
}

void z_add_too_long_test()
{
    ARENA_TEST_SETUP;
    z_Database db = {0};
    Str path = {.value = arena_malloc(&arena, PATH_MAX + 1, char), .length = PATH_MAX + 1};
    memset(path.value, 'a', PATH_MAX);
    eassert(z_add(&path, &db, &arena) == Z_CANNOT_PROCESS);
    path.value[0] = '/';
    eassert(z_add(&path, &db, &arena) == Z_CANNOT_PROCESS);
    eassert(z_remove(&path, &db, &arena) == Z_MATCH_NOT_FOUND);
    eassert(z_database_add(&path, "/", sizeof("/"), &db, &arena) == Z_BAD_STRING);
    eassert(db.count == 0);
    ARENA_TEST_TEARDOWN;
}

void z_add_relative_in_removed_directory_test()
{
    ARENA_TEST_SETUP;
    char cwd[CWD_LENGTH];
    eassert(getcwd(cwd, CWD_LENGTH));
    char removed[PATH_MAX + 8];
    snprintf(removed, sizeof(removed), "%s/gone", test_root);
    eassert(!mkdir(removed, 0700) && !chdir(removed) && !rmdir(removed));
    z_Database db = {0};
    enum z_Result relative = z_add(&Str_Lit("dir"), &db, &arena);
    enum z_Result absolute = z_add(&repos_path, &db, &arena);
    eassert(!chdir(cwd));
    eassert(relative == Z_CANNOT_PROCESS);
    eassert(absolute == Z_SUCCESS);
    eassert(db.count == 1);
    ARENA_TEST_TEARDOWN;
}

/* z_score and z_match_find */

void z_score_recency_test()
{
    constexpr time_t now = 1000000000;
    struct {
        time_t age;
        double expected;
    } scores[] = {
        {.age = -100, .expected = 50}, // the clock went back
        {.age = 0, .expected = 50},
        {.age = 60 * 60 - 1, .expected = 50},
        {.age = 60 * 60, .expected = 30},
        {.age = 24 * 60 * 60 - 1, .expected = 30},
        {.age = 24 * 60 * 60, .expected = 15},
        {.age = 7 * 24 * 60 * 60 - 1, .expected = 15},
        {.age = 7 * 24 * 60 * 60, .expected = 12.5},
    };
    for (size_t i = 0; i < sizeof(scores) / sizeof(scores[0]); ++i) {
        z_Directory dir = {.rank = 10, .last_accessed = now - scores[i].age};
        eassert(z_score(&dir, 10, now) == scores[i].expected);
    }
}

void z_match_find_prefers_rank_and_skips_cwd_test()
{
    SCRATCH_ARENA_TEST_SETUP;
    time_t now = time(NULL);
    z_Database db = {.count = 3,
                     .dirs = (z_Directory[]){{.rank = 1, .last_accessed = now, .path = Str_Lit("/a/project")},
                              {.rank = 9, .last_accessed = now, .path = Str_Lit("/b/project")},
                              {.rank = 5, .last_accessed = now, .path = Str_Lit("/c/project")}}};
    Str target = Str_Lit("project");
    eassert(z_match_find(&target, "/", sizeof("/"), &db, &scratch_arena) == &db.dirs[1]);
    eassert(z_match_find(&target, "/b/project", sizeof("/b/project"), &db, &scratch_arena) == &db.dirs[2]);
    SCRATCH_ARENA_TEST_TEARDOWN;
}

void z_match_find_does_not_change_target_test()
{
    SCRATCH_ARENA_TEST_SETUP;
    z_Database db = {.count = 1, .dirs = (z_Directory[]){{.rank = 1, .path = Str_Lit("/a/project")}}};
    char text[] = "project  ";
    eassert(z_match_find(&Str(text, sizeof(text)), "/", sizeof("/"), &db, &scratch_arena) == &db.dirs[0]);
    eassert(!strcmp(text, "project  "));
    SCRATCH_ARENA_TEST_TEARDOWN;
}

/* z_resolve and z */

void z_resolve_absolute_target_is_added_as_is_test()
{
    ARENA_TEST_SETUP;
    SCRATCH_ARENA_TEST_SETUP;
    z_Database db = {0};
    Str output = {0};
    eassert(z_resolve(&ncsh_path, repos_path.value, &db, &arena, scratch_arena, &output) == Z_SUCCESS);
    eassert(!strcmp(output.value, ncsh_path.value));
    eassert(db.count == 1);
    eassert(estrcmp(db.dirs[0].path, ncsh_path));
    ARENA_TEST_TEARDOWN;
    SCRATCH_ARENA_TEST_TEARDOWN;
}

/* z with the exact path of a directory goes there, not to an entry that also matches */
void z_resolve_existing_absolute_target_wins_test()
{
    ARENA_TEST_SETUP;
    SCRATCH_ARENA_TEST_SETUP;
    z_Database db = {0};
    for (size_t i = 0; i < 3; ++i) {
        eassert(z_add(&ncsh_path, &db, &arena) == Z_SUCCESS);
    }
    Str output = {0};
    eassert(z_resolve(&shells_path, "/", &db, &arena, scratch_arena, &output) == Z_SUCCESS);
    eassert(estrcmp(output, shells_path));
    eassert(db.count == 2);
    eassert(z_resolve(&shells_path, "/", &db, &arena, scratch_arena, &output) == Z_SUCCESS);
    eassert(db.count == 2);
    eassert(db.dirs[1].rank == 2);

    // one that doesn't exist is still searched for
    eassert(z_resolve(&Str_Lit("/shells/ncsh"), "/", &db, &arena, scratch_arena, &output) == Z_SUCCESS);
    eassert(estrcmp(output, ncsh_path));
    ARENA_TEST_TEARDOWN;
    SCRATCH_ARENA_TEST_TEARDOWN;
}

void z_resolve_adds_directory_once_test()
{
    ARENA_TEST_SETUP;
    SCRATCH_ARENA_TEST_SETUP;
    z_Database db = {0};
    Str stale = Str_Lit("/nonexistent_ncsh_z_test/shells");
    for (size_t i = 0; i < 5; ++i) { // its score stays the highest
        eassert(z_add(&stale, &db, &arena) == Z_SUCCESS);
    }

    char cwd[CWD_LENGTH];
    eassert(getcwd(cwd, CWD_LENGTH));
    eassert(!chdir(repos_path.value));
    Str output = {0};
    for (size_t i = 0; i < 3; ++i) {
        eassert(z_resolve(&Str_Lit("shells"), repos_path.value, &db, &arena, scratch_arena, &output) == Z_SUCCESS);
        eassert(!strcmp(output.value, "shells"));
    }
    eassert(!chdir(cwd));
    eassert(db.count == 2);
    eassert(estrcmp(db.dirs[1].path, shells_path));
    eassert(db.dirs[1].rank == 3);
    ARENA_TEST_TEARDOWN;
    SCRATCH_ARENA_TEST_TEARDOWN;
}

void z_resolve_from_root_directory_test()
{
    ARENA_TEST_SETUP;
    SCRATCH_ARENA_TEST_SETUP;
    z_Database db = {0};
    char cwd[CWD_LENGTH];
    eassert(getcwd(cwd, CWD_LENGTH));
    eassert(!chdir("/"));
    Str output = {0};
    enum z_Result result = z_resolve(&Str_Lit("tmp"), "/", &db, &arena, scratch_arena, &output);
    eassert(!chdir(cwd));
    eassert(result == Z_SUCCESS);
    eassert(estrcmp(db.dirs[0].path, Str_Lit("/tmp")));
    ARENA_TEST_TEARDOWN;
    SCRATCH_ARENA_TEST_TEARDOWN;
}

void z_resolve_file_is_not_a_directory_test()
{
    ARENA_TEST_SETUP;
    SCRATCH_ARENA_TEST_SETUP;
    z_own_db_location();
    z_own_db_write("", 0);
    z_Database db = {0};
    Str output = {0};
    eassert(z_resolve(&Str_Get(own_db_buf), "/", &db, &arena, scratch_arena, &output) == Z_MATCH_NOT_FOUND);
    eassert(!output.value);
    eassert(db.count == 0);
    ARENA_TEST_TEARDOWN;
    SCRATCH_ARENA_TEST_TEARDOWN;
}

void z_resolve_home_test()
{
    ARENA_TEST_SETUP;
    SCRATCH_ARENA_TEST_SETUP;
    z_Database db = {0};
    char* home = estrnew(getenv("HOME"), &arena)->value;
    Str output = {0};

    setenv("HOME", repos_path.value, 1);
    enum z_Result to_home = z_resolve(&repos_path, "/", &db, &arena, scratch_arena, &output);
    bool is_home = output.value && !strcmp(output.value, repos_path.value);
    size_t count = db.count;

    unsetenv("HOME");
    output = Str_Empty;
    enum z_Result no_home = z_resolve(NULL, "/", &db, &arena, scratch_arena, &output);
    bool no_output = !output.value;
    enum z_Result without_home = z_resolve(&shells_path, "/", &db, &arena, scratch_arena, &output);
    setenv("HOME", home, 1);

    eassert(to_home == Z_SUCCESS && is_home);
    eassert(count == 0);
    eassert(no_home == Z_NULL_REFERENCE && no_output);
    eassert(without_home == Z_SUCCESS);
    ARENA_TEST_TEARDOWN;
    SCRATCH_ARENA_TEST_TEARDOWN;
}

void z_returns_if_directory_changed_test()
{
    ARENA_TEST_SETUP;
    SCRATCH_ARENA_TEST_SETUP;
    z_Database db = {0};
    char cwd[CWD_LENGTH];
    eassert(getcwd(cwd, CWD_LENGTH));
    eassert(z(&Str_Lit("/nonexistent_ncsh_z_test"), cwd, &db, &arena, scratch_arena) == Z_MATCH_NOT_FOUND);

    char* home = estrnew(getenv("HOME"), &arena)->value;
    setenv("HOME", "/nonexistent_ncsh_z_test", 1);
    enum z_Result no_home = z(&Str_Empty, cwd, &db, &arena, scratch_arena);
    setenv("HOME", home, 1);
    eassert(no_home == Z_FAILURE);

    enum z_Result result = z(&shells_path, cwd, &db, &arena, scratch_arena);
    char cwd_after[CWD_LENGTH];
    eassert(getcwd(cwd_after, CWD_LENGTH));
    eassert(!chdir(cwd));
    eassert(result == Z_SUCCESS);
    eassert(!strcmp(cwd_after, shells_path.value));
    ARENA_TEST_TEARDOWN;
    SCRATCH_ARENA_TEST_TEARDOWN;
}

void z_subdirectory_of_subdirectory_and_dotdot_test()
{
    ARENA_TEST_SETUP;
    SCRATCH_ARENA_TEST_SETUP;
    z_Database db = {0};
    char cwd[CWD_LENGTH];
    char after_dirs[CWD_LENGTH] = {0};
    char after_dotdot[CWD_LENGTH] = {0};
    eassert(getcwd(cwd, CWD_LENGTH));
    eassert(!chdir(repos_path.value));
    enum z_Result dirs = z(&Str_Lit("shells/ncsh"), repos_path.value, &db, &arena, scratch_arena);
    bool has_cwd = getcwd(after_dirs, CWD_LENGTH);
    enum z_Result dotdot = z(&Str_Lit(".."), after_dirs, &db, &arena, scratch_arena);
    has_cwd = getcwd(after_dotdot, CWD_LENGTH) && has_cwd;
    eassert(!chdir(cwd));

    eassert(has_cwd);
    eassert(dirs == Z_SUCCESS && !strcmp(after_dirs, ncsh_path.value));
    eassert(dotdot == Z_SUCCESS && !strcmp(after_dotdot, shells_path.value));
    eassert(db.count == 1);
    eassert(estrcmp(db.dirs[0].path, ncsh_path));
    ARENA_TEST_TEARDOWN;
    SCRATCH_ARENA_TEST_TEARDOWN;
}

#ifdef NDEBUG // asserts end debug builds before these
void z_bad_parameters_release_test()
{
    ARENA_TEST_SETUP;
    SCRATCH_ARENA_TEST_SETUP;
    z_Database db = {0};
    Str output = {0};
    eassert(z_init(&config_location, NULL, &arena) == Z_NULL_REFERENCE);
    eassert(z_exit(NULL, arena) == Z_NULL_REFERENCE);
    eassert(z_database_add(&Str_Lit("dir"), NULL, 0, &db, &arena) == Z_NULL_REFERENCE);
    eassert(z_resolve(&Str_Lit("dir"), NULL, &db, &arena, scratch_arena, &output) == Z_BAD_STRING);
    eassert(z_resolve(&Str("dir", 3), "/", &db, &arena, scratch_arena, &output) == Z_BAD_STRING);
    eassert(!output.value);
    ARENA_TEST_TEARDOWN;
    SCRATCH_ARENA_TEST_TEARDOWN;
}
#endif /* ifdef NDEBUG */

/* printing */

void z_print_test()
{
    z_Database db = {.count = 2,
                     .dirs = (z_Directory[]){{.rank = 1, .last_accessed = 1234, .path = Str_Lit("/first")},
                              {.rank = 2.5, .last_accessed = 5678, .path = Str_Lit("/second")}}};
    char out[2048];
    z_output(z_print, &db, out, sizeof(out));
    eassert(strstr(out, "Number of entries in the database is currently: 2"));
    eassert(strstr(out, "z[0].path.value: /first"));
    eassert(strstr(out, "z[0].last_accessed: 1234"));
    eassert(strstr(out, "z[1].path.value: /second"));
    eassert(strstr(out, "z[1].path.length: 8"));
    eassert(strstr(out, "z[1].rank: 2.500000"));

    db.count = 0;
    z_output(z_print, &db, out, sizeof(out));
    eassert(strstr(out, "currently: 0"));
    eassert(!strstr(out, "z[0]"));
}

void z_count_test()
{
    z_Database db = {.count = 7};
    char out[256];
    z_output(z_count, &db, out, sizeof(out));
    eassert(strstr(out, "Number of entries in the database is currently: 7"));
}

void z_tests()
{
    tty_init_caps();
    z_test_dirs_create();
    etest_init(true);
    etest_start();

    etest_run(z_read_empty_database_file_test);
    etest_run(z_add_to_database_empty_database_test);
    etest_run(z_match_find_empty_database_test);
    etest_run(z_write_empty_database_test);
    etest_run(z_read_non_empty_database_test);
    etest_run(z_add_to_database_empty_value_test);
    etest_run(z_write_nonempty_database_test);
    etest_run(z_match_find_finds_exact_match_test);
    etest_run(z_match_find_finds_match_test);
    etest_run(z_match_find_no_match_test);
    etest_run(z_match_find_multiple_matches_test);

    etest_run(z_change_directory_test);
    etest_run(z_home_empty_target_change_directory_test);
    etest_run(z_no_match_change_directory_test);
    etest_run(z_valid_subdirectory_change_directory_test);
    etest_run(z_empty_database_valid_subdirectory_change_directory_test);

    etest_run(z_add_new_entry_test);
    etest_run(z_add_existing_in_database_new_entry);
    etest_run(z_add_null_parameters);
    etest_run(z_add_bad_parameters);
    etest_run(z_add_new_entry_contained_in_another_entry_but_different_test);
    etest_run(z_contains_correct_match_test);
    etest_run(z_crashing_input_test);

    etest_run(z_resolve_database_match_does_not_change_directory_test);
    etest_run(z_resolve_subdirectory_adds_entry_test);
    etest_run(z_resolve_no_match_test);
    etest_run(z_resolve_stale_entry_falls_back_to_target_test);
    etest_run(z_resolve_home_dot_dotdot_test);


    etest_run(z_exit_saves_all_entries_test);
    etest_run(z_exit_saves_removal_of_last_entry_test);
    etest_run(z_exit_without_changes_does_not_write_test);
    etest_run(z_full_database_replaces_lowest_score_test);
    etest_run(z_max_set_test);
    etest_run(z_max_larger_test);
    etest_run(z_exit_keeps_changes_of_other_shells_test);
    etest_run(z_exit_replaces_missing_or_corrupted_file_test);
    etest_run(z_exit_at_the_same_time_test);
    etest_run(z_read_truncated_database_test);
    etest_run(z_read_bad_entries_test);
    etest_run(z_read_count_over_limit_test);
    etest_run(z_init_bad_location_test);
    etest_run(z_exit_write_errors_test);
    etest_run(z_exit_disk_full_test);
    etest_run(z_add_after_remove_starts_with_new_rank_test);
    etest_run(z_remove_bad_parameters_test);
    etest_run(z_add_and_remove_relative_paths_test);
    etest_run(z_add_keeps_name_of_symlink_test);
    etest_run(z_remove_entry_as_stored_test);
    etest_run(z_add_too_long_test);
    etest_run(z_add_relative_in_removed_directory_test);
    etest_run(z_score_recency_test);
    etest_run(z_match_find_prefers_rank_and_skips_cwd_test);
    etest_run(z_match_find_does_not_change_target_test);
    etest_run(z_resolve_absolute_target_is_added_as_is_test);
    etest_run(z_resolve_existing_absolute_target_wins_test);
    etest_run(z_resolve_adds_directory_once_test);
    etest_run(z_resolve_from_root_directory_test);
    etest_run(z_resolve_file_is_not_a_directory_test);
    etest_run(z_resolve_home_test);
    etest_run(z_returns_if_directory_changed_test);
    etest_run(z_subdirectory_of_subdirectory_and_dotdot_test);
#ifdef NDEBUG
    etest_run(z_bad_parameters_release_test);
#endif /* ifdef NDEBUG */
    etest_run(z_print_test);
    etest_run(z_count_test);

    tty_deinit_caps();
    remove(Z_DATABASE_FILE);
    remove(own_db_buf);
    z_test_dirs_remove();
    etest_finish(); // exits when a test failed
}

#ifndef TEST_ALL
int main()
{
    z_tests();

    return EXIT_SUCCESS;
}
#endif /* ifndef TEST_ALL */
