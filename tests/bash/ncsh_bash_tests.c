/* Copyright ncsh (C) by Alex Eski 2025 */
/* ncsh_bash_tests.c: unit tests for ncsh-bash (src/bash/ncsh_bash.c).
 * Includes the source directly to test its static functions. End to end tests (bash running the integration script in
 * a terminal) are in acceptance_tests/bash_acceptance_test_runner.rb.
 */

#define NCSH_BASH_TEST
#include "../../src/bash/ncsh_bash.c"

#include "../etest.h"

static char test_dir[PATH_MAX];
static char start_dir[PATH_MAX];
static char* start_path;

/* helpers */

static void touch(const char* path)
{
    int fd = open(path, O_WRONLY | O_CREAT | O_TRUNC, 0644);
    if (fd >= 0) {
        close(fd);
    }
}

static void make_executable(const char* path)
{
    int fd = open(path, O_WRONLY | O_CREAT | O_TRUNC, 0755);
    if (fd >= 0) {
        close(fd);
    }
}

static bool completions_contain(bestlineCompletions* lc, const char* value)
{
    for (size_t i = 0; i < lc->len; ++i) {
        if (!strcmp(lc->cvec[i], value)) {
            return true;
        }
    }
    return false;
}

/* complete buf with the cursor at the end */
static bestlineCompletions complete(const char* buf)
{
    bestlineCompletions lc = {0};
    nb_completion(buf, (int)strlen(buf), &lc);
    return lc;
}

/* runs nb_prompt_prepare, returns the prompt for bestline and what was written to the terminal directly */
static char* prompt_prepare(const char* raw, char* direct, size_t direct_len)
{
    int fds[2];
    if (pipe(fds) == -1) {
        return NULL;
    }
    char* prompt = nb_prompt_prepare(raw, fds[1], &shell.scratch);
    close(fds[1]);
    ssize_t n = read(fds[0], direct, direct_len - 1);
    direct[n > 0 ? n : 0] = '\0';
    close(fds[0]);
    return prompt;
}

static void history_reset(void)
{
    bestlineHistoryFree();
}

/* prompt tests */

void prompt_plain_test(void)
{
    char direct[256];
    char* prompt = prompt_prepare("user@host:~$ ", direct, sizeof(direct));
    eassert(prompt && !strcmp(prompt, "user@host:~$ "));
    eassert(!direct[0]);
}

void prompt_strips_readline_invisible_markers_test(void)
{
    char direct[256];
    // ${PS1@P} turns \[ \] into \001 \002
    char* prompt = prompt_prepare("\001\033[32m\002user\001\033[0m\002$ ", direct, sizeof(direct));
    eassert(prompt && !strcmp(prompt, "\033[32muser\033[0m$ "));
    eassert(!direct[0]);
}

void prompt_moves_osc_title_out_test(void)
{
    char direct[256];
    // ubuntu's default PS1 sets the terminal title, bestline would count it as visible characters
    char* prompt = prompt_prepare("\001\033]0;user@host: ~\a\002user$ ", direct, sizeof(direct));
    eassert(prompt && !strcmp(prompt, "user$ "));
    eassert(!strcmp(direct, "\033]0;user@host: ~\a"));

    prompt = prompt_prepare("\033]2;title\033\\$ ", direct, sizeof(direct)); // OSC ended by ST
    eassert(prompt && !strcmp(prompt, "$ "));
    eassert(!strcmp(direct, "\033]2;title\033\\"));
}

void prompt_unterminated_osc_test(void)
{
    char direct[256];
    char* prompt = prompt_prepare("$ \033]0;never ends", direct, sizeof(direct));
    eassert(prompt && !strcmp(prompt, "$ "));
    eassert(!strcmp(direct, "\033]0;never ends"));
}

void prompt_multiline_test(void)
{
    char direct[256];
    char* prompt = prompt_prepare("line one\nline two\n> ", direct, sizeof(direct));
    eassert(prompt && !strcmp(prompt, "> "));
    eassert(!strcmp(direct, "line one\nline two\n"));
}

void prompt_empty_test(void)
{
    char direct[256];
    char* prompt = prompt_prepare("", direct, sizeof(direct));
    eassert(prompt && !prompt[0]);
    eassert(!direct[0]);
}

/* multiline input detection tests, these run bash -n */

void needs_more_input_complete_commands_test(void)
{
    eassert(!nb_needs_more_input("echo hello"));
    eassert(!nb_needs_more_input("for i in 1 2; do echo $i; done"));
    eassert(!nb_needs_more_input("echo 'a b' \"c d\""));
    eassert(!nb_needs_more_input("echo trailing escaped backslash \\\\"));
    eassert(!nb_needs_more_input(""));
}

void needs_more_input_incomplete_commands_test(void)
{
    eassert(nb_needs_more_input("echo 'unterminated"));
    eassert(nb_needs_more_input("echo \"unterminated"));
    eassert(nb_needs_more_input("for i in 1 2; do"));
    eassert(nb_needs_more_input("if true; then"));
    eassert(nb_needs_more_input("f() {"));
    eassert(nb_needs_more_input("ls |"));
    eassert(nb_needs_more_input("true &&"));
    eassert(nb_needs_more_input("cat <<EOF"));
    eassert(nb_needs_more_input("echo line continues \\"));
}

void needs_more_input_heredoc_finished_test(void)
{
    eassert(!nb_needs_more_input("cat <<EOF\nline\nEOF"));
}

void needs_more_input_syntax_error_is_not_incomplete_test(void)
{
    // bash reports these itself, asking for more input would never end
    eassert(!nb_needs_more_input("fi"));
    eassert(!nb_needs_more_input("done"));
    eassert(!nb_needs_more_input("echo )"));
    // bash prints the line with the error in it: what it says doesn't matter
    eassert(!nb_needs_more_input("echo ) here-document"));
    eassert(!nb_needs_more_input("echo ) unexpected end of file"));
    eassert(!nb_needs_more_input("echo ) line 1: unexpected EOF"));
    // more input can't fix it
    eassert(!nb_needs_more_input("cat <<EOF )"));
}

void needs_more_input_extglob_test(void)
{
    eassert(!nb_needs_more_input("ls !(foo)"));
}

/* completion tests, run in test_dir */

void completion_ignores_hint_test(void)
{
    ac_add("git status", sizeof("git status"), ac_tree, &shell.arena);
    bestlineCompletions lc = complete("git st");
    eassert(lc.len == 0);
    bestlineFreeCompletions(&lc);
}

void completion_hint_not_used_when_cursor_not_at_end_test(void)
{
    bestlineCompletions lc = {0};
    nb_completion("git st", 3, &lc);
    eassert(!completions_contain(&lc, "git status"));
    bestlineFreeCompletions(&lc);
}

void completion_single_file_test(void)
{
    bestlineCompletions lc = complete("cat uniq");
    eassert(lc.len == 1);
    eassert(!strcmp(lc.cvec[0], "cat unique_file.txt "));
    bestlineFreeCompletions(&lc);
}

void completion_directory_gets_slash_test(void)
{
    bestlineCompletions lc = complete("cd some");
    eassert(lc.len == 1);
    eassert(!strcmp(lc.cvec[0], "cd somedir/"));
    bestlineFreeCompletions(&lc);
}

void completion_in_subdirectory_test(void)
{
    bestlineCompletions lc = complete("cat somedir/ins");
    eassert(lc.len == 1);
    eassert(!strcmp(lc.cvec[0], "cat somedir/inside.txt "));
    bestlineFreeCompletions(&lc);
}

void completion_common_prefix_test(void)
{
    // prefix_alpha and prefix_beta: the common part is completed
    bestlineCompletions lc = complete("cat pre");
    eassert(lc.len == 2);
    eassert(!strcmp(lc.common, "cat prefix_"));
    bestlineFreeCompletions(&lc);
}

void completion_several_candidates_test(void)
{
    bestlineCompletions lc = complete("cat prefix_");
    eassert(lc.len == 2);
    eassert(!strcmp(lc.cvec[0], "cat prefix_alpha "));
    eassert(!strcmp(lc.cvec[1], "cat prefix_beta "));
    eassert(!strcmp(lc.labels[0], "prefix_alpha"));
    eassert(!lc.common);
    bestlineFreeCompletions(&lc);

    lc = complete("cat ./prefix_"); // the list only has the names
    eassert(lc.len == 2);
    eassert(!strcmp(lc.cvec[1], "cat ./prefix_beta "));
    eassert(!strcmp(lc.labels[1], "prefix_beta"));
    bestlineFreeCompletions(&lc);
}

void completion_skips_names_with_newlines_test(void)
{
    // the shell removes a backslash and newline: it would be another name
    touch("newline_a\nb");
    touch("newline_ab");
    bestlineCompletions lc = complete("cat newl");
    eassert(lc.len == 1);
    eassert(!strcmp(lc.cvec[0], "cat newline_ab "));
    bestlineFreeCompletions(&lc);
}

void completion_escapes_special_characters_test(void)
{
    bestlineCompletions lc = complete("cat with");
    eassert(lc.len == 1);
    eassert(!strcmp(lc.cvec[0], "cat with\\ space\\&amp "));
    bestlineFreeCompletions(&lc);
}

void completion_escaped_word_test(void)
{
    bestlineCompletions lc = complete("cat with\\ sp");
    eassert(lc.len == 1);
    eassert(!strcmp(lc.cvec[0], "cat with\\ space\\&amp "));
    bestlineFreeCompletions(&lc);
}

void completion_hidden_files_test(void)
{
    bestlineCompletions lc = complete("cat hid");
    eassert(lc.len == 0);
    bestlineFreeCompletions(&lc);

    lc = complete("cat .hid");
    eassert(lc.len == 1);
    eassert(!strcmp(lc.cvec[0], "cat .hidden "));
    bestlineFreeCompletions(&lc);
}

void completion_keeps_text_after_cursor_test(void)
{
    bestlineCompletions lc = {0};
    const char* buf = "cat uniq | wc -l";
    nb_completion(buf, (int)strlen("cat uniq"), &lc);
    eassert(lc.len == 1);
    eassert(!strcmp(lc.cvec[0], "cat unique_file.txt  | wc -l"));
    bestlineFreeCompletions(&lc);
}

void completion_quoted_word_test(void)
{
    bestlineCompletions lc = complete("cat 'uniq");
    eassert(lc.len == 1);
    eassert(!strcmp(lc.cvec[0], "cat 'unique_file.txt' "));
    bestlineFreeCompletions(&lc);
    lc = complete("cat \"with s");
    eassert(lc.len == 1);
    eassert(!strcmp(lc.cvec[0], "cat \"with space&amp\" "));
    bestlineFreeCompletions(&lc);
    // only bash knows its variables
    lc = complete("echo $HO");
    eassert(lc.len == 0);
    bestlineFreeCompletions(&lc);
    lc = complete("cat $HOME/uniq");
    eassert(lc.len == 0);
    bestlineFreeCompletions(&lc);
}

void completion_after_redirection_test(void)
{
    const char* lines[] = {"make >uniq", "make 2> uniq", "make --file=uniq"};
    for (size_t i = 0; i < sizeof(lines) / sizeof(lines[0]); ++i) {
        bestlineCompletions lc = complete(lines[i]);
        eassert(lc.len == 1);
        eassert(strstr(lc.cvec[0], "unique_file.txt "));
        bestlineFreeCompletions(&lc);
    }
}

/* the words, and the text to complete, are the ones bash gives completion functions: recorded from bash 5.2 */
void split_command_test(void)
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
    };
    for (size_t i = 0; i < sizeof(cases) / sizeof(cases[0]); ++i) {
        Arena scratch = shell.scratch;
        size_t len = strlen(cases[i].line);
        Command_Line c = complete_split_command(cases[i].line, len, NULL, &scratch);
        char words[256] = "";
        for (size_t w = 0; w < c.count; ++w) {
            strcat(words, "<");
            strcat(words, c.words[w]);
            strcat(words, ">");
        }
        if (strcmp(words, cases[i].words) || strcmp(cases[i].line + c.text_start, cases[i].text)) {
            printf("line [%s]: words %s text [%s]\n", cases[i].line, words, cases[i].line + c.text_start);
        }
        eassert(!strcmp(words, cases[i].words));
        eassert(!strcmp(cases[i].line + c.text_start, cases[i].text));
    }
}

void completion_no_match_test(void)
{
    bestlineCompletions lc = complete("cat zzz_no_such_file");
    eassert(lc.len == 0);
    bestlineFreeCompletions(&lc);
}

void completion_home_test(void)
{
    bestlineCompletions lc = complete("cat ~/uniq");
    eassert(lc.len == 1);
    eassert(!strcmp(lc.cvec[0], "cat ~/unique_file.txt "));
    bestlineFreeCompletions(&lc);
}

void completion_commands_from_path_test(void)
{
    bestlineCompletions lc = complete("nbtest_cm");
    eassert(lc.len == 1);
    eassert(!strcmp(lc.cvec[0], "nbtest_cmd "));
    bestlineFreeCompletions(&lc);

    // after a pipe is also command position
    lc = complete("ls | nbtest_cm");
    eassert(lc.len == 1);
    eassert(!strcmp(lc.cvec[0], "ls | nbtest_cmd "));
    bestlineFreeCompletions(&lc);
}

void completion_non_executable_not_a_command_test(void)
{
    bestlineCompletions lc = complete("nbtest_not");
    eassert(lc.len == 0);
    bestlineFreeCompletions(&lc);
}

void completion_commands_from_bash_test(void)
{
    // functions/aliases/builtins passed from bash
    setenv("NCSH_BASH_CMDS", "nbfunc_one\nnbfunc_two\n_nbfunc_helper\nunrelated", 1);
    bestlineCompletions lc = complete("nbfunc_");
    eassert(lc.len == 2);
    eassert(completions_contain(&lc, "nbfunc_one "));
    eassert(completions_contain(&lc, "nbfunc_two "));
    bestlineFreeCompletions(&lc);

    // helper functions starting with _ only when asked for
    lc = complete("_nbf");
    eassert(lc.len == 1);
    eassert(!strcmp(lc.cvec[0], "_nbfunc_helper "));
    bestlineFreeCompletions(&lc);
    unsetenv("NCSH_BASH_CMDS");
}

/* history tests */

static char history_file[PATH_MAX + 16];

static size_t history_lines(char* lines[], size_t max)
{
    static char buf[1 << 17];
    int fd = open(history_file, O_RDONLY);
    if (fd < 0) {
        return 0;
    }
    ssize_t n = read(fd, buf, sizeof(buf) - 1);
    close(fd);
    buf[n > 0 ? n : 0] = '\0';
    size_t count = 0;
    for (char* line = strtok(buf, "\n"); line && count < max; line = strtok(NULL, "\n")) {
        lines[count++] = line;
    }
    return count;
}

void history_append_test(void)
{
    remove(history_file);
    nb_history_append("echo one");
    nb_history_append("echo two");
    char* lines[8];
    eassert(history_lines(lines, 8) == 2);
    eassert(!strcmp(lines[0], "echo one"));
    eassert(!strcmp(lines[1], "echo two"));
}

void history_append_skips_test(void)
{
    remove(history_file);
    nb_history_append("echo one");
    nb_history_append("echo one");     // same as the last entry
    nb_history_append(" secret");      // leading space, like HISTCONTROL=ignorespace
    nb_history_append("for i in 1\ndo"); // multiline, history is one command per line
    nb_history_append("");
    char* lines[8];
    eassert(history_lines(lines, 8) == 1);
    eassert(!strcmp(lines[0], "echo one"));
}

void history_compacts_large_file_test(void)
{
    remove(history_file);
    FILE* f = fopen(history_file, "w");
    eassert(f);
    for (int i = 0; i < 40000; ++i) {
        fprintf(f, "echo history entry %d\n", i);
    }
    fclose(f);

    history_reset();
    bestlineHistoryLoad(history_file);
    nb_history_append("echo newest");

    struct stat sb;
    eassert(!stat(history_file, &sb));
    eassert(sb.st_size < HISTORY_FILE_MAX_BYTES);

    char* lines[2048];
    size_t count = history_lines(lines, 2048);
    eassert(count > 0 && count <= 1024); // BESTLINE_MAX_HISTORY
    eassert(!strcmp(lines[count - 1], "echo newest"));
    history_reset();
}

/* subcommand tests: each subcommand runs in a child process with stdout captured, like bash runs it */

extern char** environ;

typedef int (*Subcommand)(int argc, char** argv, char** envp);

/* runs subcommand in a child, returns its exit status and stdout */
static int run_subcommand(Subcommand fn, int argc, char** argv, char* out, size_t out_len)
{
    int fds[2];
    if (pipe(fds) == -1) {
        return -1;
    }
    fflush(stdout);
    pid_t pid = fork();
    if (pid == 0) {
        close(fds[0]);
        dup2(fds[1], STDOUT_FILENO);
        int devnull = open("/dev/null", O_WRONLY);
        dup2(devnull, STDERR_FILENO); // messages, z print, etc.
        int rv = fn(argc, argv, environ); // environ, not main's envp: HOME was changed to test_dir
        fflush(stdout);
        _exit(rv);
    }
    close(fds[1]);
    size_t total = 0;
    ssize_t n;
    while (total + 1 < out_len && (n = read(fds[0], out + total, out_len - 1 - total)) > 0) {
        total += (size_t)n;
    }
    out[total] = '\0';
    close(fds[0]);
    int status;
    waitpid(pid, &status, 0);
    return WIFEXITED(status) ? WEXITSTATUS(status) : -1;
}

static int init_script_fn(int argc, char** argv, char** envp)
{
    (void)envp;
    return nb_init_script(argc, argv);
}

void init_script_test(void)
{
    static char out[65536];
    eassert(run_subcommand(init_script_fn, 1, (char*[]){"bash", NULL}, out, sizeof(out)) == NB_EXIT_OK);
    eassert(!strncmp(out, "__ncsh_bash_bin='", sizeof("__ncsh_bash_bin='") - 1));
    eassert(strstr(out, "\nz() {"));
    eassert(strstr(out, "__ncsh_bash_loop='"));
    eassert(strstr(out, "PROMPT_COMMAND"));
}

void init_script_default_shell_test(void)
{
    static char out[65536];
    eassert(run_subcommand(init_script_fn, 0, (char*[]){NULL}, out, sizeof(out)) == NB_EXIT_OK);
    eassert(strstr(out, "__ncsh_bash_loop='"));
}

void init_script_unsupported_shell_test(void)
{
    char out[256];
    eassert(run_subcommand(init_script_fn, 1, (char*[]){"zsh", NULL}, out, sizeof(out)) == NB_EXIT_ERROR);
    eassert(!out[0]);
}

void z_subdirectory_test(void)
{
    char out[PATH_MAX];
    eassert(run_subcommand(nb_z, 1, (char*[]){"somedir", NULL}, out, sizeof(out)) == NB_EXIT_OK);
    eassert(!strcmp(out, "somedir\n"));

    char cwd[PATH_MAX];
    eassert(getcwd(cwd, sizeof(cwd)) && !strcmp(cwd, test_dir)); // ncsh-bash z never changes directory itself
}

void z_database_match_test(void)
{
    // somedir was added to the database by z_subdirectory_test, now it is found from anywhere by a partial name
    char out[PATH_MAX];
    char expected[PATH_MAX + 16];
    snprintf(expected, sizeof(expected), "%s/somedir\n", test_dir);
    eassert(!chdir("/"));
    int rv = run_subcommand(nb_z, 1, (char*[]){"somed", NULL}, out, sizeof(out));
    eassert(!chdir(test_dir));
    eassert(rv == NB_EXIT_OK);
    eassert(!strcmp(out, expected));
}

void z_no_match_test(void)
{
    char out[PATH_MAX];
    eassert(run_subcommand(nb_z, 1, (char*[]){"zzz_no_such_dir", NULL}, out, sizeof(out)) == NB_EXIT_EOF);
    eassert(!out[0]);
}

void z_no_args_goes_home_test(void)
{
    char out[PATH_MAX];
    char expected[PATH_MAX + 1];
    snprintf(expected, sizeof(expected), "%s\n", test_dir); // HOME is test_dir
    eassert(run_subcommand(nb_z, 0, (char*[]){NULL}, out, sizeof(out)) == NB_EXIT_OK);
    eassert(!strcmp(out, expected));
}

void z_add_rm_print_count_test(void)
{
    char out[PATH_MAX];
    char added[PATH_MAX + 16];
    snprintf(added, sizeof(added), "%s/bin", test_dir);
    eassert(run_subcommand(nb_z, 2, (char*[]){"add", added, NULL}, out, sizeof(out)) == NB_EXIT_OK);
    eassert(!out[0]); // messages go to stderr, stdout is only for the directory to cd to
    eassert(run_subcommand(nb_z, 1, (char*[]){"print", NULL}, out, sizeof(out)) == NB_EXIT_OK);
    eassert(!out[0]);
    eassert(run_subcommand(nb_z, 1, (char*[]){"count", NULL}, out, sizeof(out)) == NB_EXIT_OK);
    eassert(!out[0]);
    eassert(run_subcommand(nb_z, 2, (char*[]){"rm", added, NULL}, out, sizeof(out)) == NB_EXIT_OK);
    eassert(run_subcommand(nb_z, 2, (char*[]){"remove", added, NULL}, out, sizeof(out)) == NB_EXIT_EOF);
}

static size_t z_saved_count(void)
{
    z_Database db = {0};
    return z_init(&shell.config.location, &db, &shell.arena) == Z_SUCCESS ? db.count : 0;
}

void z_max_test(void)
{
    char out[PATH_MAX];
    size_t count = z_saved_count();
    eassert(count);
    char max[32];
    snprintf(max, sizeof(max), "%zu", count + 1);
    setenv("NCSH_Z_MAX", max, 1);
    int first = run_subcommand(nb_z, 2, (char*[]){"add", "/max/1", NULL}, out, sizeof(out));
    int second = run_subcommand(nb_z, 2, (char*[]){"add", "/max/2", NULL}, out, sizeof(out));
    unsetenv("NCSH_Z_MAX");
    eassert(first == NB_EXIT_OK && second == NB_EXIT_OK);
    eassert(z_saved_count() == count + 1);
}

void z_bad_args_test(void)
{
    char out[PATH_MAX];
    eassert(run_subcommand(nb_z, 3, (char*[]){"a", "b", "c", NULL}, out, sizeof(out)) == NB_EXIT_ERROR);
    eassert(!out[0]);
}

void history_subcommand_test(void)
{
    char out[64];
    char file[PATH_MAX + 64];
    snprintf(file, sizeof(file), "%s/.config/ncsh/ncsh_history", test_dir);
    remove(file);
    eassert(run_subcommand(nb_history, 3, (char*[]){"add", "--", "echo from history add", NULL}, out, sizeof(out)) ==
            NB_EXIT_OK);
    eassert(run_subcommand(nb_history, 2, (char*[]){"add", "echo from history add", NULL}, out, sizeof(out)) ==
            NB_EXIT_OK); // duplicate of the last entry, skipped
    eassert(run_subcommand(nb_history, 1, (char*[]){"bad", NULL}, out, sizeof(out)) == NB_EXIT_ERROR);

    char buf[256] = {0};
    int fd = open(file, O_RDONLY);
    eassert(fd >= 0);
    ssize_t n = read(fd, buf, sizeof(buf) - 1);
    close(fd);
    eassert(n > 0 && !strcmp(buf, "echo from history add\n"));
}

/* setup */

static void setup(void)
{
    char tmp[] = "/tmp/ncsh_bash_tests_XXXXXX";
    if (!mkdtemp(tmp) || !realpath(tmp, test_dir) || !getcwd(start_dir, sizeof(start_dir))) {
        perror("ncsh_bash_tests: setup failed");
        exit(EXIT_FAILURE);
    }

    char path[PATH_MAX + 64];
#define TEST_PATH(name) (snprintf(path, sizeof(path), "%s/%s", test_dir, name), path)
    touch(TEST_PATH("unique_file.txt"));
    touch(TEST_PATH("prefix_alpha"));
    touch(TEST_PATH("prefix_beta"));
    touch(TEST_PATH("with space&amp"));
    touch(TEST_PATH(".hidden"));
    mkdir(TEST_PATH("somedir"), 0755);
    touch(TEST_PATH("somedir/inside.txt"));
    mkdir(TEST_PATH("bin"), 0755);
    make_executable(TEST_PATH("bin/nbtest_cmd"));
    touch(TEST_PATH("bin/nbtest_not_executable"));
    snprintf(history_file, sizeof(history_file), "%s/history", test_dir);

    setenv("HOME", test_dir, 1);
    unsetenv("XDG_CONFIG_HOME"); // the config location prefers XDG_CONFIG_HOME over HOME
    start_path = strdup(getenv("PATH") ? getenv("PATH") : "/usr/bin:/bin");
    snprintf(path, sizeof(path), "%s/bin", test_dir);
    setenv("PATH", path, 1);
    if (chdir(test_dir) == -1) {
        perror("ncsh_bash_tests: chdir failed");
        exit(EXIT_FAILURE);
    }

    tty_init_caps();
    if (!nb_init(environ)) {
        exit(EXIT_FAILURE);
    }
    // never touch the real history file or z database
    if (strncmp(shell.config.location.value, test_dir, strlen(test_dir))) {
        fprintf(stderr, "ncsh_bash_tests: config location %s is outside of the test directory, aborting.\n",
                shell.config.location.value);
        exit(EXIT_FAILURE);
    }
    shell.config.history_file = Str_Get(history_file);
    current_hint = arena_malloc(&shell.arena, NCSH_MAX_INPUT, char);
    ac_tree = ac_alloc(&shell.arena);
}

static void teardown(void)
{
    if (chdir(start_dir) == -1) {
        perror("ncsh_bash_tests: chdir failed");
    }
    setenv("PATH", start_path, 1); // PATH points at the test's bin directory
    free(start_path);
    char cmd[PATH_MAX + 16];
    snprintf(cmd, sizeof(cmd), "rm -rf '%s'", test_dir);
    if (system(cmd)) {
        perror("ncsh_bash_tests: cleanup failed");
    }
    tty_deinit_caps();
    env_free(&shell);
    free(memory);
}

int main(void)
{
    (void)nb_readline; // needs a terminal, covered by the end to end tests
    // bash -n checks use NCSH_BASH_PATH or bash from PATH, find it before PATH is changed for the command tests
    if (!getenv("NCSH_BASH_PATH")) {
        setenv("NCSH_BASH_PATH", access("/bin/bash", X_OK) ? "bash" : "/bin/bash", 1);
    }
    setup();

    etest_init(false);
    etest_start();

    etest_run(prompt_plain_test);
    etest_run(prompt_strips_readline_invisible_markers_test);
    etest_run(prompt_moves_osc_title_out_test);
    etest_run(prompt_unterminated_osc_test);
    etest_run(prompt_multiline_test);
    etest_run(prompt_empty_test);

    etest_run(needs_more_input_complete_commands_test);
    etest_run(needs_more_input_incomplete_commands_test);
    etest_run(needs_more_input_heredoc_finished_test);
    etest_run(needs_more_input_syntax_error_is_not_incomplete_test);
    etest_run(needs_more_input_extglob_test);

    etest_run(completion_ignores_hint_test);
    etest_run(completion_hint_not_used_when_cursor_not_at_end_test);
    etest_run(completion_single_file_test);
    etest_run(completion_directory_gets_slash_test);
    etest_run(completion_in_subdirectory_test);
    etest_run(completion_common_prefix_test);
    etest_run(completion_several_candidates_test);
    etest_run(completion_skips_names_with_newlines_test);
    etest_run(completion_escapes_special_characters_test);
    etest_run(completion_escaped_word_test);
    etest_run(completion_hidden_files_test);
    etest_run(completion_keeps_text_after_cursor_test);
    etest_run(completion_quoted_word_test);
    etest_run(completion_after_redirection_test);
    etest_run(split_command_test);
    etest_run(completion_no_match_test);
    etest_run(completion_home_test);
    etest_run(completion_commands_from_path_test);
    etest_run(completion_non_executable_not_a_command_test);
    etest_run(completion_commands_from_bash_test);

    etest_run(history_append_test);
    etest_run(history_append_skips_test);
    etest_run(history_compacts_large_file_test);

    etest_run(init_script_test);
    etest_run(init_script_default_shell_test);
    etest_run(init_script_unsupported_shell_test);
    etest_run(z_subdirectory_test);
    etest_run(z_database_match_test);
    etest_run(z_no_match_test);
    etest_run(z_no_args_goes_home_test);
    etest_run(z_add_rm_print_count_test);
    etest_run(z_max_test);
    etest_run(z_bad_args_test);
    etest_run(history_subcommand_test);

    teardown(); // before etest_finish, it exits when a test failed
    etest_finish();
    return EXIT_SUCCESS;
}
