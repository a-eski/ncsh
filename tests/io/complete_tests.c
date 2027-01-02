/* Copyright ncsh (C) by Alex Eski 2027 */
/* complete_tests.c: unit tests for tab completion (src/io/complete.c, src/io/complete_programs.c). What's specific to
 * ncsh-bash is in tests/bash/ncsh_bash_tests.c. */

#ifndef _GNU_SOURCE
#define _GNU_SOURCE // mkdtemp, nftw, setenv
#endif /* ifndef _GNU_SOURCE */

#include <assert.h>
#include <fcntl.h>
#include <ftw.h>
#include <linux/limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#include "../../src/arena.h"
#include "../../src/eskilib/str.h"
#include "../../src/io/bestline.h"
#include "../../src/io/complete.h"
#include "../etest.h"

extern long programs_slow_ns; // complete_programs.c

static Arena scratch;
static char test_dir[] = "/tmp/ncsh_complete_tests_XXXXXX";

/* helpers */

static void file_create(const char* path, mode_t mode)
{
    int fd = open(path, O_WRONLY | O_CREAT | O_TRUNC, mode);
    eassert(fd >= 0);
    close(fd);
}

static int file_remove(const char* path, const struct stat* sb, int type, struct FTW* ftw)
{
    (void)sb; (void)type; (void)ftw;
    return remove(path);
}

/* a file's times set back, so that a change after it is seen: the cache of programs doesn't rely on recent times */
static void time_set(const char* path, time_t ago)
{
    struct timespec times[2] = {{.tv_sec = time(NULL) - ago}, {.tv_sec = time(NULL) - ago}};
    eassert(!utimensat(AT_FDCWD, path, times, 0));
}

static void names_add(const char* const* names, Str start, Candidates* restrict c, Arena* restrict a)
{
    for (; *names; ++names) {
        if (!strncmp(*names, start.value, start.length - 1)) {
            complete_candidate_add(c, (Candidate){.value = Str_Get((char*)*names)}, a);
        }
    }
}

static void source_commands(Str start, Candidates* restrict c, Arena* restrict a)
{
    static const char* const names[] = {"ct_builtin", "ct_shared", NULL};
    names_add(names, start, c, a);
}

static void source_variables(Str start, Candidates* restrict c, Arena* restrict a)
{
    static const char* const names[] = {"CT_ONE", "CT_TWO", "CT_TWO", "OTHER", NULL};
    names_add(names, start, c, a);
}

static bool source_arguments(Str line, const Command_Line* restrict command, Candidates* restrict c, Arena* restrict a)
{
    assert(strlen(line.value) + 1 == line.length);
    if (!estrcmp(command->words[0], Str_Lit("tool"))) {
        return false;
    }
    static const char* const names[] = {"--all", "--also", NULL};
    names_add(names, command->words[command->count - 1], c, a);
    return true;
}

static const char* const dir_commands[] = {"cd", "rmdir", NULL};
static const Completion_Source source = {
    .commands = source_commands, .variables = source_variables, .dir_commands = dir_commands};

static bestlineCompletions complete_at(const char* line, size_t pos, const Completion_Source* restrict from)
{
    bestlineCompletions lc = {0};
    complete_line(line, pos, from, &lc, scratch);
    return lc;
}

/* the lines the completions make, joined with | */
static bool completes_to(const char* line, const char* expected)
{
    bestlineCompletions lc = complete_at(line, strlen(line), &source);
    Arena a = scratch;
    Str_Buffer lines = {.arena = &a};
    for (size_t i = 0; i < lc.len; ++i) {
        sbuf_add(&lines, "|", i > 0);
        sbuf_add(&lines, lc.cvec[i], strlen(lc.cvec[i]));
    }
    bestlineFreeCompletions(&lc);
    bool same = !strcmp(sbuf_str(&lines).value, expected);
    if (!same) {
        printf("[%s] completes to [%s] not [%s]\n", line, sbuf_str(&lines).value, expected);
    }
    return same;
}

static bool completes_common(const char* line, const char* expected)
{
    bestlineCompletions lc = complete_at(line, strlen(line), &source);
    bool same = expected ? lc.common && !strcmp(lc.common, expected) : !lc.common;
    if (!same) {
        printf("[%s] common [%s] not [%s]\n", line, lc.common ? lc.common : "", expected ? expected : "");
    }
    bestlineFreeCompletions(&lc);
    return same;
}

/* paths */

void complete_paths_test()
{
    eassert(completes_to("cat uniq", "cat unique.txt "));
    eassert(completes_to("cat sub/in", "cat sub/inside.txt "));
    eassert(completes_to("cat ./sub/in", "cat ./sub/inside.txt "));
    eassert(completes_to("cat su", "cat sub/"));
    eassert(completes_to("cat link_d", "cat link_dir/")); // a link to a directory
    eassert(completes_to("cat link_b", "cat link_broken "));
    eassert(completes_to("cat no_such_dir/a", ""));
    eassert(completes_to("cat nothing", ""));
    eassert(completes_to("sub/in", "sub/inside.txt ")); // a command with a path
}

void complete_paths_empty_line_test()
{
    bestlineCompletions lc = complete_at("", 0, &source); // files, not each command there is
    eassert(lc.len > 5);
    for (size_t i = 0; i < lc.len; ++i) {
        eassert(strcmp(lc.cvec[i], "ct_builtin "));
        eassert(lc.cvec[i][0] != '.');
    }
    bestlineFreeCompletions(&lc);
}

void complete_paths_hidden_test()
{
    eassert(completes_to("cat hid", ""));
    eassert(completes_to("cat .hid", "cat .hidden "));
}

void complete_paths_home_test()
{
    setenv("HOME", test_dir, 1);
    eassert(completes_to("cat ~/uniq", "cat ~/unique.txt "));
    eassert(completes_to("cat ~/sub/in", "cat ~/sub/inside.txt "));
    eassert(completes_to("cat ~uniq", ""));
    unsetenv("HOME"); // not the root directory
    eassert(completes_to("cat ~/us", ""));
}

void complete_paths_labels_test()
{
    bestlineCompletions lc = complete_at("cat ./sub/", strlen("cat ./sub/"), &source);
    eassert(lc.len == 2);
    eassert(!strcmp(lc.labels[0], "deeper/"));
    eassert(!strcmp(lc.labels[1], "inside.txt"));
    bestlineFreeCompletions(&lc);
}

void complete_paths_newline_test()
{
    eassert(completes_to("cat newl", "cat newline_ab ")); // the shell removes an escaped newline
}

void complete_paths_dirs_only_test()
{
    eassert(completes_to("cd s", "cd sub/"));
    eassert(completes_to("cat s", "cat some.txt |cat sub/"));
    eassert(completes_to("cd > som", "cd > some.txt ")); // not its argument
}

// only the first 4096 entries of a directory were used: the common start was wrong then
void complete_paths_large_directory_test()
{
    char path[64];
    eassert(!mkdir("many", 0755));
    for (int i = 0; i < 5000; ++i) {
        snprintf(path, sizeof(path), "many/file_%05d", i);
        file_create(path, 0644);
    }
    file_create("many/fix", 0644);

    bestlineCompletions lc = complete_at("cat many/f", strlen("cat many/f"), &source);
    eassert(lc.len == 5001);
    eassert(lc.common && !strcmp(lc.common, "cat many/fi"));
    bestlineFreeCompletions(&lc);
}

/* the text around it */

void complete_escape_test()
{
    eassert(completes_to("cat dollar", "cat dollar\\$a\\ b\\&c "));
    eassert(completes_to("cat dollar\\$a\\ ", "cat dollar\\$a\\ b\\&c "));
}

void complete_double_quotes_test()
{
    eassert(completes_to("cat \"uniq", "cat \"unique.txt\" "));
    eassert(completes_to("cat \"su", "cat \"sub/"));
    eassert(completes_to("cat \"dollar", "cat \"dollar\\$a b&c\" ")); // $a would be expanded
    eassert(completes_to("cat \"dollar\\$a", "cat \"dollar\\$a b&c\" "));
    eassert(completes_to("cat \"quo", "cat \"quote\\\"\\`\\\\\" "));
    eassert(completes_to("cat \"it", "cat \"it's\" "));
    eassert(completes_to("cat \"back\\xs", "cat \"back\\\\xslash\" ")); // not special before an x
}

void complete_single_quotes_test()
{
    eassert(completes_to("cat 'uniq", "cat 'unique.txt' "));
    eassert(completes_to("cat 'dollar$", "cat 'dollar$a b&c' "));
    eassert(completes_to("cat 'it", "cat 'it'\\''s' "));
}

void complete_expansion_test()
{
    eassert(completes_to("cat $DIR/uniq", "")); // only the shell knows what it is
    eassert(completes_to("cat \"`pwd`/uniq", ""));
}

void complete_after_cursor_test()
{
    bestlineCompletions lc = complete_at("cat uniq | wc", strlen("cat uniq"), &source);
    eassert(lc.len == 1);
    eassert(!strcmp(lc.cvec[0], "cat unique.txt  | wc"));
    bestlineFreeCompletions(&lc);

    lc = complete_at("cat uniq", 1000, &source); // after the end
    eassert(lc.len == 1);
    bestlineFreeCompletions(&lc);
}

// lines over 4096 characters weren't completed
void complete_long_line_test()
{
    Arena a = scratch;
    Str_Buffer line = {.arena = &a};
    sbuf_add(&line, "echo ", 5);
    for (int i = 0; i < 2000; ++i) {
        sbuf_add(&line, "word ", 5);
    }
    sbuf_add(&line, "uniq", 4);
    bestlineCompletions lc = {0};
    complete_line(line.value, line.used, &source, &lc, a);
    eassert(lc.len == 1);
    eassert(!strcmp(lc.cvec[0] + line.used, "ue.txt "));
    bestlineFreeCompletions(&lc);
}

// a name longer than a path can be isn't cut to one that exists
void complete_long_word_test()
{
    Arena a = scratch;
    Str_Buffer line = {.arena = &a};
    sbuf_add(&line, "cat ", 4);
    while (line.used < PATH_MAX * 2) {
        sbuf_add(&line, "./", 2);
    }
    sbuf_add(&line, "uniq", 4);
    bestlineCompletions lc = {0};
    complete_line(line.value, line.used, &source, &lc, a);
    eassert(lc.len == 0);
    bestlineFreeCompletions(&lc);
}

void complete_common_test()
{
    eassert(completes_common("cat pre", "cat prefix_"));
    eassert(completes_common("cat \"pre", "cat \"prefix_"));
    eassert(completes_common("cat prefix_", NULL)); // nothing to add
    eassert(completes_common("cat uniq", NULL));    // only one
    eassert(completes_common("cat ut", "cat utf8_")); // not the first byte of both characters
}

/* the command */

/* the words, and the text to complete, are the ones bash gives completion functions: recorded from bash 5.2 */
void complete_split_command_test()
{
    static const struct {
        const char* line;
        const char* words; // each in < >
        const char* text;
    } cases[] = {
        {"foo a b", "<foo><a><b>", "b"},
        {"foo ", "<foo><>", ""},
        {"foo --x=y", "<foo><--x><=><y>", "y"},
        {"foo --x=", "<foo><--x><=>", ""},
        {"foo h:p", "<foo><h><:><p>", "p"},
        {"foo a::b", "<foo><a><::><b>", "b"},
        {"foo \"q r", "<foo><\"q r>", "q r"},
        {"foo 'q", "<foo><'q>", "q"},
        {"foo pre\"q r", "<foo><pre\"q r>", "q r"},
        {"foo sub\\ d", "<foo><sub\\ d>", "sub\\ d"},
        {"foo u@h", "<foo><u><@><h>", "@h"},
        {"foo $HO", "<foo><$HO>", "$HO"},
        {"foo a>b", "<foo><a><>><b>", "b"},
        {"x=1 foo a", "<foo><a>", "a"},
        {"x='1 2' y[3]+=4 foo a", "<foo><a>", "a"},
        {"cd /; foo a", "<foo><a>", "a"},
        {"foo x | foo y", "<foo><y>", "y"},
        {"foo 2>&1 | foo y", "<foo><y>", "y"},
        {"true && foo y", "<foo><y>", "y"},
        {"if foo a", "<foo><a>", "a"},
        {"while ! time foo a", "<foo><a>", "a"},
        {"{ foo a", "<foo><a>", "a"},
        {"(foo a", "<foo><a>", "a"},
        {"echo $(foo a", "<foo><a>", "a"},
        {"echo \"$(foo a", "<foo><a>", "a"},
        {"echo `foo a", "<foo><a>", "a"},
        {"foo $(true; false) b", "<foo><$(true; false)><b>", "b"},
        {"foo \"$(echo ')') x\" b", "<foo><\"$(echo ')') x\"><b>", "b"},
        {"foo 'a;b' c", "<foo><'a;b'><c>", "c"},
        {"foo a\\;b c", "<foo><a\\;b><c>", "c"},
        {"sudo foo a", "<sudo><foo><a>", "a"},
        {"", "<>", ""},
        {"fo", "<fo>", "fo"},
        {"foo; ", "<>", ""},
        {"foo)", "<>", ""},
        {"foo \\", "<foo><\\>", "\\"},
        {"foo $(echo \\) x) b", "<foo><$(echo \\) x)><b>", "b"},
        {"1x foo a", "<1x><foo><a>", "a"},
        {"x[1 foo a", "<x[1><foo><a>", "a"},
    };
    for (size_t i = 0; i < sizeof(cases) / sizeof(cases[0]); ++i) {
        Arena a = scratch;
        Command_Line c = complete_split_command(Str_Get((char*)cases[i].line), NULL, &a);
        char words[256] = "";
        for (size_t w = 0; w < c.count; ++w) {
            strcat(words, "<");
            strcat(words, c.words[w].value);
            strcat(words, ">");
        }
        if (strcmp(words, cases[i].words) || strcmp(cases[i].line + c.text_start, cases[i].text)) {
            printf("line [%s]: words %s text [%s]\n", cases[i].line, words, cases[i].line + c.text_start);
        }
        eassert(!strcmp(words, cases[i].words));
        eassert(!strcmp(cases[i].line + c.text_start, cases[i].text));
    }
}

/* variables */

void complete_variables_test()
{
    eassert(completes_to("echo $CT_O", "echo $CT_ONE "));
    eassert(completes_to("echo ${CT_O", "echo ${CT_ONE}"));
    eassert(completes_to("echo \"$CT_O", "echo \"$CT_ONE"));
    eassert(completes_to("echo a$CT_O", "echo a$CT_ONE "));
    eassert(completes_to("echo $CT_T", "echo $CT_TWO ")); // added twice
    eassert(completes_common("echo $C", "echo $CT_"));
    eassert(completes_to("$CT_O", "$CT_ONE "));
}

void complete_variables_not_one_test()
{
    eassert(completes_to("echo '$CT_O", ""));
    eassert(completes_to("echo \\$CT_O", ""));
    eassert(completes_to("echo \\\\$CT_O", "echo \\\\$CT_ONE ")); // the backslash is escaped, not the $
    eassert(completes_to("echo {CT_O", ""));
}

/* arguments */

void complete_arguments_test()
{
    static const Completion_Source with_arguments = {.commands = source_commands,
                                                     .variables = source_variables,
                                                     .arguments = source_arguments,
                                                     .word_breaks = "=>"};
    bestlineCompletions lc = complete_at("tool --al", strlen("tool --al"), &with_arguments);
    eassert(lc.len == 2);
    eassert(!strcmp(lc.cvec[0], "tool --all "));
    bestlineFreeCompletions(&lc);

    lc = complete_at("tool uniq", strlen("tool uniq"), &with_arguments); // it has none
    eassert(lc.len == 0);
    bestlineFreeCompletions(&lc);

    lc = complete_at("tool > uniq", strlen("tool > uniq"), &with_arguments); // not an argument
    eassert(lc.len == 1);
    bestlineFreeCompletions(&lc);

    lc = complete_at("other uniq", strlen("other uniq"), &with_arguments); // paths instead
    eassert(lc.len == 1);
    bestlineFreeCompletions(&lc);

    lc = complete_at("tool >", strlen("tool >"), &with_arguments); // right after it
    eassert(lc.len > 5);
    bestlineFreeCompletions(&lc);
}

/* commands */

static void path_set(const char* path)
{
    eassert(!setenv("PATH", path, 1));
}

void complete_commands_test()
{
    path_set("bin:no_such_dir");
    eassert(completes_to("ct_b", "ct_builtin "));
    eassert(completes_to("ct_p", "ct_prog "));
    eassert(completes_to("ct_s", "ct_shared ")); // in both, only once
    eassert(completes_to("ct_l", "ct_link "));
    eassert(completes_to("ct_n", "")); // can't be run, a directory, a broken link
    eassert(completes_to("true | ct_p", "true | ct_prog "));
    eassert(completes_to("CT=1 ct_p", "CT=1 ct_prog "));
    unsetenv("PATH");
    eassert(completes_to("ct_p", ""));
    eassert(completes_to("ct_b", "ct_builtin "));
}

// an empty part is the current directory
void complete_commands_empty_path_test()
{
    path_set("no_such_dir:");
    eassert(completes_to("ct_h", "ct_here "));
    path_set("");
    eassert(completes_to("ct_h", "ct_here "));
}

// programs are remembered, until their directory changes
void complete_commands_changed_test()
{
    eassert(!mkdir("new_bin", 0755));
    path_set("new_bin");
    time_set("new_bin", 100);
    eassert(completes_to("ct_z", ""));
    file_create("new_bin/ct_zero", 0755);
    eassert(completes_to("ct_z", "ct_zero "));

    time_set("new_bin", 50);
    eassert(completes_to("ct_z", "ct_zero "));
    eassert(!remove("new_bin/ct_zero"));
    eassert(completes_to("ct_z", ""));

    file_create("new_bin/ct_zero", 0755);
    time_set("new_bin", 40);
    eassert(completes_to("ct_z", "ct_zero "));
    eassert(!chmod("new_bin/ct_zero", 0644)); // doesn't change the directory
    eassert(completes_to("ct_z", ""));

    eassert(!remove("new_bin/ct_zero") && !rmdir("new_bin"));
    eassert(completes_to("ct_z", ""));
}

// two changes at the same time, for the clock of the file system: the second one is seen as well
void complete_commands_changed_at_once_test()
{
    eassert(!mkdir("busy_bin", 0755));
    path_set("busy_bin");
    struct stat sb;
    eassert(!stat("busy_bin", &sb));
    eassert(completes_to("ct_y", ""));
    file_create("busy_bin/ct_yes", 0755);
    eassert(!utimensat(AT_FDCWD, "busy_bin", (struct timespec[]){sb.st_atim, sb.st_mtim}, 0));
    eassert(completes_to("ct_y", "ct_yes "));
}

// a relative directory in PATH is another one after cd, even when both changed at the same time
void complete_commands_relative_path_test()
{
    eassert(!mkdir("one", 0755) && !mkdir("one/rel", 0755) && !mkdir("two", 0755) && !mkdir("two/rel", 0755));
    file_create("one/rel/ct_r1", 0755);
    file_create("two/rel/ct_r2", 0755);
    struct timespec times[2] = {{.tv_sec = 1'000'000'000}, {.tv_sec = 1'000'000'000}};
    eassert(!utimensat(AT_FDCWD, "one/rel", times, 0) && !utimensat(AT_FDCWD, "two/rel", times, 0));

    path_set("rel");
    eassert(completes_to("ct_r", ""));
    eassert(!chdir("one"));
    eassert(completes_to("ct_r", "ct_r1 "));
    eassert(!chdir("../two"));
    eassert(completes_to("ct_r", "ct_r2 "));
    eassert(!chdir(".."));
    eassert(completes_to("ct_r", ""));
}

// slow directories, like the ones of Windows in WSL, are only looked at again after some time
void complete_commands_slow_directory_test()
{
    char path[PATH_MAX];
    snprintf(path, sizeof(path), "%s/slow_bin", test_dir);
    eassert(!mkdir(path, 0755));
    file_create("slow_bin/ct_x1", 0755);
    file_create("slow_bin/ct_not", 0644);
    long slow_ns = programs_slow_ns;
    programs_slow_ns = 0;

    path_set(path);
    eassert(completes_to("ct_x", "ct_x1 "));
    eassert(completes_to("ct_not", ""));
    file_create("slow_bin/ct_x2", 0755);
    eassert(!chmod("slow_bin/ct_x1", 0644));
    eassert(!chmod("slow_bin/ct_not", 0755));
    eassert(completes_to("ct_x", "ct_x1 "));
    eassert(completes_to("ct_not", ""));

    programs_slow_ns = slow_ns;
}

// with another name, like /bin and /usr/bin
void complete_commands_same_directory_test()
{
    path_set("bin:other_bin:bin/.:bin");
    eassert(completes_to("ct_p", "ct_prog "));
    eassert(completes_to("ct_p", "ct_prog "));
    path_set("other_bin"); // it wasn't read before
    eassert(completes_to("ct_p", "ct_prog "));
}

void complete_commands_same_slow_directory_test()
{
    char both[PATH_MAX * 2 + 32], other[PATH_MAX];
    snprintf(other, sizeof(other), "%s/other_bin", test_dir);
    snprintf(both, sizeof(both), "%s/bin:%s", test_dir, other);
    long slow_ns = programs_slow_ns;
    programs_slow_ns = 0;

    path_set(both);
    eassert(completes_to("ct_p", "ct_prog "));
    eassert(completes_to("ct_p", "ct_prog "));
    path_set(other); // it wasn't read before
    eassert(completes_to("ct_p", "ct_prog "));

    programs_slow_ns = slow_ns;
}

void complete_commands_many_directories_test()
{
    Arena a = scratch;
    Str_Buffer path = {.arena = &a};
    char name[32];
    for (int i = 0; i < 100; ++i) {
        snprintf(name, sizeof(name), "no_such_dir%d:", i);
        sbuf_add(&path, name, strlen(name));
    }
    sbuf_add(&path, "bin", 3);
    path_set(path.value);
    bestlineCompletions lc = {0};
    complete_line("ct_p", 4, &source, &lc, a);
    eassert(lc.len == 1);
    bestlineFreeCompletions(&lc);
}

/* candidates */

void complete_candidate_add_test()
{
    Arena a = scratch;
    Candidates c = {0};
    for (long i = 0; i < 1000; ++i) {
        complete_candidate_add(&c, (Candidate){.value = estrnum(i, &a), .is_dir = i == 999}, &a);
    }
    eassert(c.count == 1000);
    eassert(estrcmp(c.items[0].value, Str_Lit("0")));
    eassert(estrcmp(c.items[999].value, Str_Lit("999")));
    eassert(c.items[999].is_dir && !c.items[998].is_dir);
}

static void files_create()
{
    const char* const files[] = {"unique.txt", "some.txt",   ".hidden",    "prefix_a",   "prefix_b", "newline_a\nb",
                                 "newline_ab", "dollar$a b&c", "quote\"`\\", "it's",      "back\\xslash",
                                 "utf8_\xc3\xa9", "utf8_\xc3\xa8"};
    for (size_t i = 0; i < sizeof(files) / sizeof(files[0]); ++i) {
        file_create(files[i], 0644);
    }
    eassert(!mkdir("sub", 0755) && !mkdir("sub/deeper", 0755) && !mkdir("bin", 0755) && !mkdir("bin/ct_ndir", 0755));
    file_create("sub/inside.txt", 0644);
    file_create("ct_here", 0755);
    file_create("bin/ct_prog", 0755);
    file_create("bin/ct_shared", 0755);
    file_create("bin/ct_notexec", 0644);
    eassert(!symlink("ct_prog", "bin/ct_link"));
    eassert(!symlink("nothing", "bin/ct_nlink"));
    eassert(!symlink("sub", "link_dir"));
    eassert(!symlink("bin", "other_bin"));
    eassert(!symlink("nothing", "link_broken"));
}

int main()
{
    void* start = NULL;
    size_t size = arena_reserve(&scratch, (size_t)1 << 30);
    start = scratch.start;
    if (!size || !mkdtemp(test_dir) || chdir(test_dir)) {
        perror("could not set up the tests");
        return EXIT_FAILURE;
    }
    files_create();

    etest_start();

    etest_run(complete_paths_test);
    etest_run(complete_paths_empty_line_test);
    etest_run(complete_paths_hidden_test);
    etest_run(complete_paths_home_test);
    etest_run(complete_paths_labels_test);
    etest_run(complete_paths_newline_test);
    etest_run(complete_paths_dirs_only_test);
    etest_run(complete_paths_large_directory_test);

    etest_run(complete_escape_test);
    etest_run(complete_double_quotes_test);
    etest_run(complete_single_quotes_test);
    etest_run(complete_expansion_test);
    etest_run(complete_after_cursor_test);
    etest_run(complete_long_line_test);
    etest_run(complete_long_word_test);
    etest_run(complete_common_test);

    etest_run(complete_split_command_test);

    etest_run(complete_variables_test);
    etest_run(complete_variables_not_one_test);
    etest_run(complete_arguments_test);

    etest_run(complete_commands_test);
    etest_run(complete_commands_empty_path_test);
    etest_run(complete_commands_changed_test);
    etest_run(complete_commands_changed_at_once_test);
    etest_run(complete_commands_relative_path_test);
    etest_run(complete_commands_slow_directory_test);
    etest_run(complete_commands_same_directory_test);
    etest_run(complete_commands_same_slow_directory_test);
    etest_run(complete_commands_many_directories_test);

    etest_run(complete_candidate_add_test);

    nftw(test_dir, file_remove, 16, FTW_DEPTH | FTW_PHYS);
    arena_release(start, size);

    etest_finish();

    return EXIT_SUCCESS;
}
