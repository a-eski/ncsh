/* Tests for the history file shared by all sessions (src/io/history.c) */

#ifndef _DEFAULT_SOURCE
#    define _DEFAULT_SOURCE // mkdtemp, symlink, lstat
#endif /* ifndef _DEFAULT_SOURCE */

#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/file.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

#include "../etest.h"
#include "../../src/io/history.h"

static char dir[] = "/tmp/ncsh_history_tests_XXXXXX";
static char file[128];

static void file_set(const char* text)
{
    unlink(file);
    FILE* f = fopen(file, "w");
    fputs(text, f);
    fclose(f);
}

static char* file_get()
{
    static char text[1 << 20];
    FILE* f = fopen(file, "r");
    size_t n = f ? fread(text, 1, sizeof(text) - 1, f) : 0;
    text[n] = '\0';
    if (f) {
        fclose(f);
    }
    return text;
}

static size_t lines_count(const char* text)
{
    size_t n = 0;
    for (; *text; ++text) {
        n += *text == '\n';
    }
    return n;
}

void history_append_test()
{
    unlink(file);
    eassert(history_file_append(file, "one"));
    eassert(history_file_append(file, "two words"));
    eassert(!strcmp(file_get(), "one\ntwo words\n"));
    struct stat sb;
    eassert(!stat(file, &sb));
    eassert((sb.st_mode & 0777) == 0600);
}

void history_append_same_as_last_test()
{
    file_set("ls\n");
    eassert(history_file_append(file, "ls")); // the only line
    eassert(!strcmp(file_get(), "ls\n"));
    eassert(history_file_append(file, "s")); // the end of the last line isn't the last line
    eassert(history_file_append(file, "s"));
    eassert(history_file_append(file, "echo s"));
    eassert(history_file_append(file, "s"));
    eassert(!strcmp(file_get(), "ls\ns\necho s\ns\n"));
}

void history_append_not_saved_test()
{
    file_set("ls\n");
    eassert(history_file_append(file, ""));
    eassert(history_file_append(file, "cat <<EOF\ntext\nEOF"));
    eassert(!strcmp(file_get(), "ls\n"));
    eassert(!history_file_append(NULL, "ls"));
    eassert(!history_file_append("", "ls"));
    eassert(!history_file_append("/nonexistent/history", "ls"));
}

void history_append_no_newline_at_end_test()
{
    file_set("one\ntwo");
    eassert(history_file_append(file, "two"));
    eassert(!strcmp(file_get(), "one\ntwo"));
    eassert(history_file_append(file, "three"));
    eassert(!strcmp(file_get(), "one\ntwo\nthree\n"));
}

void history_append_makes_private_test()
{
    file_set("one\n");
    eassert(!chmod(file, 0644));
    eassert(history_file_append(file, "two"));
    struct stat sb;
    eassert(!stat(file, &sb));
    eassert((sb.st_mode & 0777) == 0600);
}

void history_append_dev_null_test()
{
    eassert(history_file_append("/dev/null", "one"));
    eassert(!history_file_clean("/dev/null", NULL, NULL));
}

void history_append_compacts_test()
{
    unlink(file);
    FILE* f = fopen(file, "w");
    for (int i = 0; ftell(f) < HISTORY_FILE_MAX_BYTES; ++i) {
        fprintf(f, "command %d\n", i);
    }
    fclose(f);
    eassert(history_file_append(file, "newest"));
    char* text = file_get();
    eassert(lines_count(text) == HISTORY_FILE_KEEP);
    eassert(!strcmp(text + strlen(text) - 8, "\nnewest\n"));

    // long commands: the size is what limits them
    unlink(file);
    f = fopen(file, "w");
    for (int i = 0; i < 600; ++i) {
        fprintf(f, "%d %01000d\n", i, 0);
    }
    fclose(f);
    eassert(history_file_append(file, "newest"));
    text = file_get();
    eassert(strlen(text) <= HISTORY_FILE_MAX_BYTES / 2);
    eassert(strlen(text) > HISTORY_FILE_MAX_BYTES / 4);
    eassert(!strcmp(text + strlen(text) - 8, "\nnewest\n"));
}

void history_clean_test()
{
    file_set("b\na\n\nb\r\nc\na\nb");
    eassert(history_file_clean(file, NULL, NULL));
    eassert(!strcmp(file_get(), "b\na\nc\n"));
    struct stat sb;
    eassert(!stat(file, &sb));
    eassert((sb.st_mode & 0777) == 0600);

    file_set("");
    eassert(history_file_clean(file, NULL, NULL));
    eassert(!strcmp(file_get(), ""));
}

void history_rm_test()
{
    file_set("ls\nls -l\nvim\nls\nvim\n");
    bool found = false;
    eassert(history_file_clean(file, "ls", &found));
    eassert(found);
    eassert(!strcmp(file_get(), "ls -l\nvim\n"));
    eassert(history_file_clean(file, "ls", &found));
    eassert(!found);
    eassert(!strcmp(file_get(), "ls -l\nvim\n"));
}

void history_symlink_test()
{
    char link[160];
    snprintf(link, sizeof(link), "%s/link", dir);
    file_set("a\na\n");
    eassert(!symlink(file, link));
    eassert(history_file_append(link, "b"));
    eassert(history_file_clean(link, NULL, NULL));
    eassert(!strcmp(file_get(), "a\nb\n"));
    struct stat sb;
    eassert(!lstat(link, &sb));
    eassert(S_ISLNK(sb.st_mode));
    unlink(link);
}

// a process that never lets go of the lock: commands are still saved, but lines aren't removed
void history_lock_held_test()
{
    file_set("a\na\n");
    int fd = open(file, O_RDONLY);
    eassert(!flock(fd, LOCK_EX));
    eassert(history_file_append(file, "b"));
    eassert(!history_file_clean(file, NULL, NULL));
    eassert(!strcmp(file_get(), "a\na\nb\n"));
    close(fd);
}

// sessions that add commands while others remove duplicates and the file is compacted: every new command is kept
void history_concurrent_test()
{
    constexpr int writers = 6;
    constexpr int commands = 150; // together less than HISTORY_FILE_KEEP
    unlink(file);
    FILE* f = fopen(file, "w");
    for (int i = 0; ftell(f) < HISTORY_FILE_MAX_BYTES - 1000; ++i) {
        fprintf(f, "old command %d\n", i);
    }
    fclose(f);

    for (int w = 0; w < writers + 1; ++w) {
        if (!fork()) {
            bool ok = true;
            for (int i = 0; i < commands && ok; ++i) {
                char command[64];
                snprintf(command, sizeof(command), "writer %d command %d.", w, i);
                ok = w < writers ? history_file_append(file, command) : i % 5 || history_file_clean(file, NULL, NULL);
            }
            _exit(ok ? 0 : 1);
        }
    }
    int status;
    int ok = 0;
    while (wait(&status) > 0) {
        ok += !status;
    }
    eassert(ok == writers + 1);

    char* text = file_get();
    int found = 0;
    for (int w = 0; w < writers; ++w) {
        for (int i = 0; i < commands; ++i) {
            char command[64];
            snprintf(command, sizeof(command), "\nwriter %d command %d.\n", w, i);
            found += strstr(text, command) != NULL;
        }
    }
    eassert(found == writers * commands);
    eassert(strlen(text) < HISTORY_FILE_MAX_BYTES);
}

int main()
{
    if (!mkdtemp(dir)) {
        return EXIT_FAILURE;
    }
    snprintf(file, sizeof(file), "%s/history", dir);

    etest_start();

    etest_run(history_append_test);
    etest_run(history_append_same_as_last_test);
    etest_run(history_append_not_saved_test);
    etest_run(history_append_no_newline_at_end_test);
    etest_run(history_append_makes_private_test);
    etest_run(history_append_dev_null_test);
    etest_run(history_append_compacts_test);
    etest_run(history_clean_test);
    etest_run(history_rm_test);
    etest_run(history_symlink_test);
    etest_run(history_lock_held_test);
    etest_run(history_concurrent_test);

    unlink(file);
    bool left_over = rmdir(dir) != 0; // temporary files
    etest_finish();
    return left_over ? EXIT_FAILURE : EXIT_SUCCESS;
}
