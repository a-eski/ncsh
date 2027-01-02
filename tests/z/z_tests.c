/* Copyright (c) z by Alex Eski 2024 */

#define _DEFAULT_SOURCE // realpath

#include <errno.h>
#include <linux/limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include "../etest.h"
#include "../../src/z/z.h"
#include "../../src/ttyio/ttyio.h"
#include "../lib/arena_test_helper.h"

// TODO: rework these tests since they are order dependent.

#define CWD_LENGTH 528

static Str config_location = {.length = 0, .value = NULL};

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

    eassert(z_exit(&db) == Z_SUCCESS);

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

    z_exit(&db);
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

    z_exit(&db);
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

    z_exit(&db);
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

    z_exit(&db);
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

    z_exit(&db);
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

    eassert(z_exit(&db) == Z_SUCCESS);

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

    eassert(z_exit(&db) == Z_SUCCESS);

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

// multiple dirs i.e. ncsh -> src/z
void z_dir_slash_dir_change_directory_test()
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
    size_t buffer_length = strlen(buffer) + 1;
    Str target = Str_Lit("tests/test_dir");
    z_database_add(&target, buffer, buffer_length, &db, &arena);

    z(&target, buffer, &db, &arena, scratch_arena);

    if (!getcwd(buffer_after, CWD_LENGTH)) {
        ARENA_TEST_TEARDOWN;
        SCRATCH_ARENA_TEST_TEARDOWN;
        eassert(false);
    }

    eassert(strcmp(buffer, buffer_after) != 0);
    eassert(!strstr(buffer_after, "tests/test_dir"));

    if (chdir(buffer) == -1) { // remove when database file location support added
        perror("Couldn't change back to previous directory");
        ARENA_TEST_TEARDOWN;
        SCRATCH_ARENA_TEST_TEARDOWN;
        eassert(false);
    }

    z_exit(&db);
    ARENA_TEST_TEARDOWN;
    SCRATCH_ARENA_TEST_TEARDOWN;
}

// normal things like ..
void z_double_dot_change_directory_test()
{
    ARENA_TEST_SETUP;
    SCRATCH_ARENA_TEST_SETUP;

    z_Database db = {0};
    eassert(z_init(&config_location, &db, &arena) == Z_SUCCESS);
    eassert(db.count == 3);

    char* buffer = arena_malloc(&arena, CWD_LENGTH, char);
    char buffer_after[CWD_LENGTH]; // need to change directory back after test so next tests work

    if (!getcwd(buffer, CWD_LENGTH)) {
        ARENA_TEST_TEARDOWN;
        SCRATCH_ARENA_TEST_TEARDOWN;
        eassert(false);
    }

    Str target = Str_Lit("..");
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

    z_exit(&db);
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
#ifdef NDEBUG
    etest_run(z_dir_slash_dir_change_directory_test);
#endif /* ifdef NDEBUG */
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

    etest_finish();
    tty_deinit_caps();

    remove(Z_DATABASE_FILE);
    z_test_dirs_remove();
}

#ifndef TEST_ALL
int main()
{
    z_tests();

    return EXIT_SUCCESS;
}
#endif /* ifndef TEST_ALL */
