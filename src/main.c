/* Copyright ncsh by Alex Eski 2024 */

#ifndef _POXIC_C_SOURCE
#define _POSIX_C_SOURCE 200809L
#endif /* ifndef _POXIC_C_SOURCE */

#include <assert.h>
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#include "eskilib/str.h"
#include "eskilib/eresult.h"
#include "interpreter/jobs.h"
#include "interpreter/lex.h"
#include "interpreter/parse.h"
#include "interpreter/builtins.h"
#include "interpreter/exec.h"
#include "interpreter/interpreter.h"
#include "interpreter/ps1.h"
#include "interpreter/shopt.h"
#include "interpreter/script.h"
#include "io/ac.h"
#include "io/complete.h"
#include "io/prompt.h"
#include "io/bestline.h"
#include "io/bestout.h"
#include "io/history.h"
#include "ttyio/ttyio.h"
#include "debug.h"
#include "alias.h"
#include "arena.h"
#include "conf.h"
#include "defines.h"
#include "signals.h"
#include "vars.h"
#include "env.h"

/* Global Variables
 * Globals should be minimized as much as possible.
 * These are only used to simplify signal handling and failure cases.
 */
sig_atomic_t vm_child_pid;
volatile int sigwinch_caught;

Input* input_;
Arena* arena_;
Config* conf_;

/* arena_init
 * Initialize arenas used for the lifetime of the shell: a permanent arena and a scratch arena.
 * These are address ranges, they take memory only for what's used. The size of scratch limits how much one command can
 * expand to, it's reset for each command. They're not freed: they last until the process ends.
 * Returns: false when there isn't enough memory.
 */
[[nodiscard]]
static bool arena_init(Shell* restrict shell)
{
    constexpr size_t arena_capacity = (size_t)1 << 28;   // 256 MB
    constexpr size_t scratch_capacity = (size_t)1 << 32; // 4 GB

    return arena_reserve(&shell->arena, arena_capacity) && arena_reserve(&shell->scratch, scratch_capacity);
}

static Shell* shell_; // for tab completion

static void complete_name(const char* name, const char* start, size_t len, Candidates* restrict c, Arena* restrict a)
{
    if (!strncmp(name, start, len)) {
        complete_candidate_add(c, name, strlen(name), false, a);
    }
}

static void complete_commands(const char* start, size_t len, Candidates* restrict c, Arena* restrict a)
{
    const char* name;
    for (size_t i = 0; (name = exec_name(shell_, i)); ++i) {
        complete_name(name, start, len, c, a);
    }
    for (size_t i = 0; (name = builtins_name(i)); ++i) {
        if (builtins_is(Str_Get((char*)name))) { // not disabled
            complete_name(name, start, len, c, a);
        }
    }
    for (size_t i = 0; (name = alias_name(i)); ++i) {
        complete_name(name, start, len, c, a);
    }
}

extern char** environ;

static void complete_variable_names(const char* start, size_t len, Candidates* restrict c, Arena* restrict a)
{
    for (size_t i = 0; i < shell_->vars->capacity; ++i) {
        Var_Entry* entry = shell_->vars->slots[i];
        if (entry && entry->var.type != V_EMPTY) {
            complete_name(entry->name.value, start, len, c, a);
        }
    }
    for (char** env = environ; *env; ++env) {
        const char* end = strchr(*env, '=');
        if (end && (size_t)(end - *env) >= len && !strncmp(*env, start, len)) {
            complete_candidate_add(c, *env, (size_t)(end - *env), false, a);
        }
    }
}

/* tab: complete a command, a variable or a path */
void completion(const char *buf, int pos, bestlineCompletions *lc)
{
    if (!buf || pos < 0) {
        return;
    }

    static const char* const dir_commands[] = {"cd", "z", "rmdir", NULL};
    static const Completion_Source source = {
        .commands = complete_commands, .variables = complete_variable_names, .dir_commands = dir_commands};
    complete_line(buf, (size_t)pos, &source, lc, *input_->scratch);
}

char *hints(const char *buf, const char **ansi1, const char **ansi2)
{
    if (!buf || !*buf) {
        return NULL;
    }

    uint8_t ac_matches_count =
        ac_first((char*)buf, input_->current_autocompletion, input_->autocompletions_tree, *input_->scratch);

    if (!ac_matches_count) {
        if (input_->current_autocompletion[0] == '\0') {
            return NULL;
        }
        input_->current_autocompletion[0] = '\0';
        input_->current_autocompletion_len = 0;
        return NULL;
    }

    if (input_->current_autocompletion) {
        // "\033[2m"
        *ansi1 = "\033[35m"; /* magenta foreground */
        *ansi2 = "\033[39m"; /* reset foreground */
        return input_->current_autocompletion;
    }
    return NULL;
}

/* Load the history file again after lines were removed from it. It has all commands of this session. */
static void history_reload()
{
    bestlineHistoryFree(); // loading an empty file doesn't
    bestlineHistoryLoad(conf_->history_file.value);
}

void history_clean()
{
    tty_print("ncsh history: starting to clean history with %u entries.\n", bestlineHistoryCount());
    if (!history_file_clean(conf_->history_file.value, NULL, NULL)) {
        tty_perror("ncsh history: could not clean the history file");
        return;
    }
    history_reload();
    tty_print("ncsh history: finished cleaning history, history now has %u entries.\n", bestlineHistoryCount());
}

void history_remove(const char* rm)
{
    assert(rm);
    bool found;
    if (!history_file_clean(conf_->history_file.value, rm, &found)) {
        tty_perror("ncsh history: could not change the history file");
        return;
    }
    history_reload();
    if (found) {
        tty_print("ncsh history: removed entry: %s\n", rm);
    }
    else {
        tty_print("ncsh history: entry to remove '%s' was not found\n", rm);
    }
}

void history_add(const char* command)
{
    history_file_append(conf_->history_file.value, command);
}

/* hooks into bestline history loading to populate trie used for autocompletions */
void ac_add_when_history_expanded(const char *in, int n) {
    assert(n > 0);
    ac_add((char *)in, (size_t)n, input_->autocompletions_tree, arena_);
}

/* Join
 * The state of history_join_lines: what's open, for what a newline means there.
 */
typedef struct {
    char* out;
    size_t n;
    char parens[64];   // c: commands, a: the values of an array, p: other parentheses
    size_t depth;
    bool case_word;    // after case, until its in
    bool pattern;      // where a pattern of case can start
    bool after_pattern; // right after the ) of a pattern
} Join;

/* join_word_is
 * Whether what was written so far ends with the word.
 */
[[nodiscard]]
static bool join_word_is(const Join* restrict j, const char* restrict word)
{
    size_t len = strlen(word);
    return j->n >= len && !memcmp(j->out + j->n - len, word, len) &&
           (j->n == len || strchr(" \t;&|()", j->out[j->n - len - 1]));
}

/* join_newline
 * Write what a newline is on one line: "; ", or a space after something that takes a command next.
 */
static void join_newline(Join* restrict j)
{
    while (j->n && (j->out[j->n - 1] == ' ' || j->out[j->n - 1] == '\t')) {
        --j->n;
    }
    if (!j->n) {
        return;
    }
    static const char* continues[] = {"then", "do", "else", "elif", "if", "while", "until", "{", "!"};
    char last = j->out[j->n - 1];
    bool space = j->pattern || j->after_pattern || strchr("|&;(", last) ||
                 (j->depth && j->parens[j->depth - 1] == 'a') ||
                 (j->n > 2 && last == ')' && j->out[j->n - 2] == '('); // f()
    for (size_t i = 0; !space && i < sizeof(continues) / sizeof(continues[0]); ++i) {
        space = join_word_is(j, continues[i]);
    }
    if (!space) {
        j->out[j->n++] = ';';
    }
    j->out[j->n++] = ' ';
}

/* join_same_command
 * Whether the line is the same command as the text it was made from. The text of their syntax trees is compared
 * without blanks and ;, $( ) has them in different places.
 */
[[nodiscard]]
static bool join_same_command(const char* restrict text, char* restrict line, Arena scratch)
{
    char* trees[2];
    const char* sources[] = {text, line};
    for (size_t i = 0; i < 2; ++i) {
        Str source = Str_Get((char*)sources[i]);
        Lexemes lexemes = {0};
        lex(*estrdup(&source, &scratch), &lexemes, &scratch);
        if (lexemes.too_long) {
            return false;
        }
        Parser_Output parsed = parse(&lexemes, &scratch);
        if (parsed.parser_errno) {
            return i == 0 && parsed.parser_errno != PE_INCOMPLETE; // it was an error before too: kept as one line
        }
        trees[i] = ast_text(parsed.root, &scratch);
        size_t n = 0;
        bool comment = false;
        for (const char* c = trees[i]; *c; ++c) {
            comment = *c == '#' && c != trees[i] && strchr(" \n", c[-1]) ? true : comment && *c != '\n';
            if (!comment && !strchr(" \t\n;", *c)) {
                trees[i][n++] = *c;
            }
        }
        trees[i][n] = 0;
    }
    return !strcmp(trees[0], trees[1]);
}

/* history_join_lines
 * A command typed over several lines as one line, without its comments. Newlines in quotes or here-documents can't be
 * joined: then the text is kept as typed and joinable is false.
 */
[[nodiscard]]
static char* history_join_lines(const char* restrict text, bool* restrict joinable, Arena* restrict scratch)
{
    size_t len = strlen(text);
    Join j = {.out = arena_malloc(scratch, len * 2 + 1, char)};
    char quote = 0;
    *joinable = !strstr(text, "<<");
    for (size_t i = 0; i < len && *joinable; ++i) {
        char c = text[i];
        if (quote) {
            if (c == '\n') {
                *joinable = false;
            }
            if (c == '\\' && quote != '\'' && i + 1 < len) {
                j.out[j.n++] = c;
                c = text[++i];
            }
            else if (c == quote) {
                quote = 0;
            }
            j.out[j.n++] = c;
            continue;
        }
        if (c == '#' && (!j.n || strchr(" \t;&|(", j.out[j.n - 1]))) { // a comment: up to the newline
            while (i + 1 < len && text[i + 1] != '\n') {
                ++i;
            }
            continue;
        }
        if (c == '\\' && i + 1 < len) {
            if (text[++i] != '\n') { // a line continuation is nothing
                j.out[j.n++] = c;
                j.out[j.n++] = text[i];
            }
            continue;
        }
        if (strchr(" \t;\n", c)) { // the end of a word
            if (join_word_is(&j, "case")) {
                j.case_word = true;
            }
            else if (j.case_word && join_word_is(&j, "in")) {
                j.case_word = false;
                j.pattern = true;
            }
        }
        else if (j.pattern && join_word_is(&j, "esac")) {
            j.pattern = false;
        }
        if (c == '\n') {
            join_newline(&j);
            while (i + 1 < len && (text[i + 1] == ' ' || text[i + 1] == '\t')) { // the next line's indentation
                ++i;
            }
            continue;
        }
        bool pattern_end = false;
        if (c == '(' && !(j.pattern && (!j.n || j.out[j.n - 1] != '$'))) {
            if (j.depth == sizeof(j.parens)) {
                *joinable = false;
                break;
            }
            j.parens[j.depth++] = j.n && j.out[j.n - 1] == '=' ? 'a' : 'c';
        }
        else if (c == ')' && j.pattern) {
            j.pattern = false;
            pattern_end = true;
        }
        else if (c == ')' && j.depth) {
            --j.depth;
        }
        else if (c == ';' && j.n && j.out[j.n - 1] == ';') { // ;; in a case: a pattern is next, or esac
            j.pattern = true;
        }
        else if (c == '\'' || c == '"' || c == '`') {
            quote = c;
        }
        j.out[j.n++] = c;
        j.after_pattern = pattern_end || (j.after_pattern && (c == ' ' || c == '\t'));
    }
    while (j.n && (j.out[j.n - 1] == ' ' || j.out[j.n - 1] == ';')) {
        --j.n;
    }
    j.out[j.n] = 0;
    if (*joinable && !join_same_command(text, j.out, *scratch)) {
        *joinable = false; // rather a command that can't be recalled than another one
    }
    return *joinable ? j.out : (char*)text;
}

/* history_save
 * Add the command that was read to the history file. Called before it runs (see before_run), so that it's saved when
 * the terminal is closed, or exec replaces the shell, while it runs.
 */
static void history_save(Shell* restrict shell, Arena scratch)
{
    bool joinable = true;
    const char* text = shell->input.buffer;
    if (strchr(text, '\n')) {
        text = history_join_lines(text, &joinable, &scratch);
    }
    history_file_append(shell->config.history_file.value, text);
}

/* rc_translate_line
 * Lines in the older ncshrc format become shell commands: PATH+=DIR adds DIR to PATH, ALIAS NAME=VALUE defines an
 * alias. PATH+=":DIR" is how shells write it, and stays as it is. Returns: the line to run (allocated in scratch), or
 * the line itself.
 */
[[nodiscard]]
static Str rc_translate_line(const char* restrict line, size_t len, Arena* restrict scratch)
{
    const char* prefix = NULL;
    const char* rest = NULL;
    size_t rest_len = 0;
    if (len > 6 && !memcmp(line, "PATH+=", 6)) {
        rest = line + 6;
        rest_len = len - 6;
        if (*rest == ':' || (rest_len > 1 && (*rest == '"' || *rest == '\'') && rest[1] == ':')) {
            return (Str){.value = (char*)line, .length = len + 1};
        }
        prefix = "PATH=\"$PATH\":";
        if (strpbrk(rest, "\"'$~")) { // written for a shell: not quoted again
            Str start = Str_Get((char*)prefix);
            Str end = {.value = (char*)rest, .length = rest_len + 1};
            return *estrcat(&start, &end, scratch);
        }
    }
    else if (len > 6 && !memcmp(line, "ALIAS ", 6)) {
        prefix = "alias ";
        rest = line + 6;
        rest_len = len - 6;
    }
    if (!prefix) {
        return (Str){.value = (char*)line, .length = len + 1};
    }
    // the rest in single quotes, a ' in it as '\''
    size_t plen = strlen(prefix);
    char* out = arena_malloc(scratch, plen + rest_len * 4 + 3, char);
    size_t n = 0;
    memcpy(out, prefix, plen);
    n += plen;
    out[n++] = '\'';
    for (size_t i = 0; i < rest_len; ++i) {
        if (rest[i] == '\'') {
            memcpy(out + n, "'\\''", 4);
            n += 4;
        }
        else {
            out[n++] = rest[i];
        }
    }
    out[n++] = '\'';
    out[n] = 0;
    return (Str){.value = out, .length = n + 1};
}

/* startup_file_run
 * Run a file in the shell when it starts: ncshrc, and the profiles of a login shell. An error in it, or exit, doesn't
 * end the shell: it has to be possible to log in and fix the file.
 * rc: it's ncshrc, lines in the older format (PATH+=, ALIAS) still work.
 */
static void startup_file_run(Shell* restrict shell, const char* restrict path, bool rc)
{
    if (!path) {
        return;
    }
    FILE* file = fopen(path, "r");
    if (!file) {
        return;
    }
    Arena scratch = shell->scratch;
    size_t capacity = 4096, len = 0;
    char* text = arena_malloc(&scratch, capacity, char);
    char line[NCSH_MAX_INPUT];
    while (fgets(line, sizeof(line), file)) {
        size_t line_len = strlen(line);
        bool newline = line_len && line[line_len - 1] == '\n';
        if (newline) {
            line[--line_len] = 0;
        }
        if (line_len && line[line_len - 1] == '\r') {
            line[--line_len] = 0;
        }
        Str translated = rc ? rc_translate_line(line, line_len, &scratch)
                            : (Str){.value = line, .length = line_len + 1};
        size_t need = len + translated.length + 1;
        if (need > capacity) {
            while (capacity < need) {
                capacity *= 2;
            }
            char* grown = arena_malloc(&scratch, capacity, char);
            memcpy(grown, text, len);
            text = grown;
        }
        memcpy(text + len, translated.value, translated.length - 1);
        len += translated.length - 1;
        text[len++] = '\n';
    }
    fclose(file);

    Script script = script_init((Str){.value = text, .length = len});
    while (true) {
        Arena cmd_scratch = scratch;
        Str cmd;
        if (!script_next(&script, &cmd, &cmd_scratch)) {
            break;
        }
        if (script.unterminated) {
            tty_fprintln(stderr, "ncsh: %s: line %zu: unexpected end of file", path, script.cmd_line);
            break;
        }
        shell->input.buffer = cmd.value;
        shell->input.pos = cmd.length;
        shell->line_base = script.cmd_line;
        int rv = interpreter_run(shell, cmd_scratch);
        if (rv == EXIT_SYNTAX_ERROR) {
            tty_fprintln(stderr, "ncsh: %s: line %zu: syntax error", path, script.cmd_line);
        }
        if (rv == EXIT_SUCCESS_END || shell->exit_requested) { // exit in the file: keep the shell running
            shell->exit_requested = false;
            break;
        }
    }
    shell->input.buffer = NULL;
    shell->input.pos = 0;
    shell->line_base = 0;
}

/* Options
 * The shell's command line.
 */
typedef struct {
    const char* command;  // -c
    const char* file;     // the script
    bool interactive;     // -i, or there's nothing to run and stdin is a terminal
    bool login;           // -l, or the shell's name starts with a - (how login starts it)
    bool no_profile;      // --noprofile
    bool no_rc;           // --norc
    const char* name;     // $0
    char** params;        // $1 ...
    size_t params_count;
} Options;

/* profiles_run
 * A login shell sets up the environment: /etc/profile, then ~/.profile. They're for any POSIX shell.
 */
static void profiles_run(Shell* restrict shell, const Options* restrict options)
{
    if (!options->login || options->no_profile) {
        return;
    }
    startup_file_run(shell, "/etc/profile", false);
    const char* home = getenv("HOME");
    if (home) {
        size_t size = strlen(home) + sizeof("/.profile");
        char* path = arena_malloc(&shell->arena, size, char); // not in scratch, the file's commands use that
        snprintf(path, size, "%s/.profile", home);
        startup_file_run(shell, path, false);
    }
}

static void params_init(Shell* restrict shell, const Options* restrict options)
{
    shell->params_count = options->params_count;
    shell->params = options->params_count ? arena_malloc(&shell->arena, options->params_count, Str) : NULL;
    for (size_t i = 0; i < options->params_count; ++i) {
        shell->params[i] = Str_Get(options->params[i]);
    }
}

/* variable_init
 * Set a variable of the shell when it starts: an integer that can't be changed for the ids, in the environment for
 * SHLVL.
 */
static void variable_init(Shell* restrict shell, Str name, long value, bool constant)
{
    char number[32];
    int n = snprintf(number, sizeof(number), "%ld", value);
    (void)vars_unset(shell, name); // from the environment
    (void)vars_set_str(shell, name, (Str){.value = number, .length = (size_t)n + 1});
    Var* var = vars_get(shell->vars, name);
    var->attrs.integer = constant;
    var->readonly = constant;
}

/* shell_init
 * What every shell sets when it starts, before the profiles and ncshrc: options, variables, and functions from the
 * environment.
 */
static void shell_init(Shell* restrict shell, const Options* restrict options)
{
    shopt_init(shell, options->login);
    variable_init(shell, Str_Lit("UID"), (long)getuid(), true);
    variable_init(shell, Str_Lit("EUID"), (long)geteuid(), true);
    variable_init(shell, Str_Lit("PPID"), (long)getppid(), true);
    variable_init(shell, Str_Lit("OPTIND"), 1, false);
    if (!getenv("HOSTNAME")) {
        char host[256] = {0};
        if (!gethostname(host, sizeof(host) - 1)) {
            (void)vars_set_str(shell, Str_Lit("HOSTNAME"), Str_Get(host));
        }
    }

    // PWD from the environment is right when it names this directory
    const char* pwd = getenv("PWD");
    struct stat here, there;
    bool known = !stat(".", &here);
    if (known && !(pwd && *pwd == '/' && !stat(pwd, &there) && here.st_dev == there.st_dev &&
                   here.st_ino == there.st_ino)) {
        char cwd[4096];
        if (getcwd(cwd, sizeof(cwd))) {
            setenv("PWD", cwd, 1);
        }
    }

    // how many shells deep this one is
    const char* level = getenv("SHLVL");
    char* end = NULL;
    long n = level ? strtol(level, &end, 10) : 0;
    n = !level || end == level || *end || n < 0 || n >= 999 ? 0 : n;
    variable_init(shell, Str_Lit("SHLVL"), n + 1, false);
    vars_export(shell, Str_Lit("SHLVL"), true);

    exec_functions_import(shell, shell->scratch);
}

static pid_t terminal_pgrp = -1; // the process group that had the terminal before the shell, given back at the end

/* init
 * Called on startup to allocate memory related to the shells lifetime.
 * Returns: false when the shell can't start (printed).
 */
[[nodiscard]]
static bool init(Shell* restrict shell, const Options* restrict options, char** restrict envp)
{
    if (!arena_init(shell)) {
        tty_color_set(TTYIO_RED_ERROR);
        bestlineWriteStr(STDERR_FILENO, Str_Lit("ncsh: could not start up, not enough memory available.\n"));
        tty_color_reset();
        return false;
    }

    shell->interactive = true;
    shell->pid = getpid();
    shell->start_time = (long)time(NULL);
    shell->name =
        options->params_count || options->command || options->file ? Str_Get((char*)options->name) : Str_Lit("ncsh");
    env_new(shell, envp, &shell->arena);
    vars_new(shell);
    params_init(shell, options);
    shell_init(shell, options);

    if (conf_init(shell) != E_SUCCESS) {
        return false;
    }

    prompt_init();
    Str user_key = Str_Lit(NCSH_USER_VAL);
    shell->input.user = env_add_or_get(shell->env, user_key);
    if (!shell->input.user->value) {
        shell->input.user->length = 0;
    }

    shell->input.current_autocompletion = arena_malloc(&shell->arena, NCSH_MAX_INPUT, char);
    shell->input.autocompletions_tree = ac_alloc(&shell->arena);

    enum z_Result z_result = z_init(&shell->config.location, &shell->z_db, &shell->arena);
    if (z_result != Z_SUCCESS) {
        return false;
    }

    if (!isatty(STDIN_FILENO)) { // ncsh -ic COMMANDS, started by an editor: the shell has no terminal to manage
        shell->no_job_control = true;
        shell->pgid = getpgrp();
    }
    else if (terminal_pgrp = tcgetpgrp(STDIN_FILENO), (shell->pgid = signal_init()) < 0) {
        bestlineWriteStr(STDERR_FILENO, Str_Lit("ncsh: fatal error while initializing signal handlers\n"));
        return false;
    }

    shell_ = shell;
    input_ = &shell->input;
    input_->scratch = &shell->scratch;
    arena_ = &shell->arena;
    conf_ = &shell->config;
    bestlineSetStopFlag(&shell_terminating);
    bestlineSetHintsCallback(hints);
    bestlineSetCompletionCallback(completion);
    bestlineSetOnHistoryLoadedCallback(ac_add_when_history_expanded);
    bestlineHistoryLoad(shell->config.history_file.value);
    bestlineSetOnHistoryCleanCallback(history_clean);
    bestlineSetOnHistoryRemoveCallback(history_remove);
    bestlineSetOnHistoryAddCallback(history_add);

    profiles_run(shell, options);
    if (!options->no_rc) {
        startup_file_run(shell, shell->config.file.value, true);
    }
    shell->arena = *arena_;

    return true;
}

static void cleanup(Shell* restrict shell)
{
    if (shell->input.buffer) {
        free(shell->input.buffer);
    }
    if (shell->z_db.database_file) {
        z_exit(&shell->z_db);
    }
    vars_free(shell);
    exec_free(shell);
    alias_delete();
}

static clock_t start;
static void welcome()
{
#ifdef NCSH_START_TIME
    start = clock();
#endif

#ifdef NCSH_CLEAR_SCREEN_ON_STARTUP
    tty_send(&tcaps.scr_clr);
    tty_send(&tcaps.cursor_home);
#endif

    bestlineWriteStr(STDOUT_FILENO, Str_Lit(NCSH " version: " NCSH_VERSION "\n"));
}

/* tab_accepts
 * If a single tab accepts autocompletions like the right arrow: NCSH_TAB=accept, in ncshrc or at any time.
 */
static bool tab_accepts(Shell* restrict shell)
{
    Var* var = vars_get(shell->vars, Str_Lit("NCSH_TAB"));
    const char* value = var ? (var->type == V_STR ? var->val.s.value : NULL) : getenv("NCSH_TAB");
    return value && !strcmp(value, "accept");
}

static void startup_time()
{
#ifdef NCSH_START_TIME
    clock_t end = clock();
    double elapsed_ms = ((double)(end - start)) / CLOCKS_PER_SEC * 1000;
    tty_print("ncsh startup time: %.2f milliseconds\n", elapsed_ms);
#endif
}

/* noninteractive_usage
 * Usage for the command-line options.
 */
static void noninteractive_usage(FILE* restrict out)
{
    tty_fprint(out,
          "usage: ncsh                      start an interactive shell (when stdin is a terminal)\n"
          "       ncsh -c COMMANDS [NAME [ARGS...]]   run COMMANDS\n"
          "       ncsh FILE [ARGS...]       run the script FILE\n"
          "       ncsh [-s [ARGS...]] < FILE          run the script read from stdin\n"
          "       ncsh --version | --help\n"
          "options: -i             interactive, also with something to run: read ncshrc\n"
          "         -l, --login    login shell: read /etc/profile and ~/.profile\n"
          "         --norc, --noprofile   don't read them\n"
          "         -aefuxC, -o NAME      like set, + turns an option off\n");
}

/* noninteractive_read_all
 * Read everything from fd into a malloc'd buffer.
 * Returns: the buffer (caller frees) or NULL on failure, with errno set.
 */
[[nodiscard]]
static char* noninteractive_read_all(int fd, size_t* restrict len)
{
    size_t capacity = 4096;
    size_t n = 0;
    char* buf = malloc(capacity);
    if (!buf) {
        return NULL;
    }

    while (true) {
        if (n == capacity) {
            capacity *= 2;
            char* bigger = realloc(buf, capacity);
            if (!bigger) {
                free(buf);
                return NULL;
            }
            buf = bigger;
        }
        ssize_t bytes = read(fd, buf + n, capacity - n);
        if (bytes == 0) {
            break;
        }
        if (bytes < 0) {
            if (errno == EINTR) {
                continue;
            }
            int read_errno = errno;
            free(buf);
            errno = read_errno;
            return NULL;
        }
        n += (size_t)bytes;
    }

    *len = n;
    return buf;
}

/* script_run
 * Run a script command by command, like the interactive loop but reading from source.
 * A syntax error stops the script, like other shells.
 * Returns: exit status, the status of the last command or of exit.
 */
[[nodiscard]]
static int script_run(Script* restrict script, const char* restrict name, Shell* restrict shell)
{
    while (true) {
        Arena scratch = shell->scratch; // reset for each command
        Str cmd;
        if (!script_next(script, &cmd, &scratch)) {
            break;
        }

        if (script->unterminated) {
            tty_fprintln(stderr, "ncsh: %s: line %zu: unexpected end of file", name, script->cmd_line);
            return 2;
        }

        shell->input.buffer = cmd.value;
        shell->input.pos = cmd.length;
        shell->line_base = script->cmd_line;
        int rv = interpreter_run(shell, scratch);
        shell->input.buffer = NULL;
        shell->input.pos = 0;

        if (rv == EXIT_SUCCESS_END) {
            break;
        }
        if (rv == EXIT_SYNTAX_ERROR || rv == EXIT_INCOMPLETE) {
            tty_fprintln(stderr, "ncsh: %s: line %zu: syntax error", name, script->cmd_line);
            return 2;
        }
        if (rv == EXIT_FAILURE) {
            return EXIT_FAILURE;
        }
    }

    exec_exit_trap(shell, shell->scratch);
    return shell->status;
}

/* options_letters
 * The letters of one option argument, like -euo or +x. i is its index, moved to the argument of an o.
 * Returns: false when one isn't valid (printed).
 */
[[nodiscard]]
static bool options_letters(int argc, char** restrict argv, int* restrict i, Options* restrict options,
                            bool* restrict has_command, bool* restrict from_stdin, Shell* restrict shell)
{
    const char* arg = argv[*i];
    bool on = arg[0] == '-';
    for (const char* c = arg + 1; *c; ++c) {
        if (on && *c == 'c') {
            *has_command = true;
        }
        else if (on && *c == 's') {
            *from_stdin = true;
        }
        else if (on && *c == 'i') {
            options->interactive = true;
        }
        else if (on && *c == 'l') {
            options->login = true;
        }
        else if (*c == 'o' && *i + 1 < argc) {
            Str option = Str_Get(argv[*i + 1]);
            ++*i;
            if (!builtins_set_option(shell, option, on)) {
                tty_fprint(stderr, "ncsh: %s: invalid option name\n", option.value);
                return false;
            }
        }
        else if (!builtins_set_letter(shell, *c, on)) {
            tty_fprint(stderr, "ncsh: %c%c: invalid option\n", arg[0], *c);
            noninteractive_usage(stderr);
            return false;
        }
    }
    return true;
}

/* options_parse
 * Returns: -1 to start the shell, otherwise the exit status: after --version and --help, or an error (printed).
 */
[[nodiscard]]
static int options_parse(int argc, char** restrict argv, Options* restrict options, Shell* restrict shell)
{
    *options = (Options){.name = argc ? argv[0] : "ncsh", .login = argc && argv[0][0] == '-'};
    bool has_command = false, from_stdin = false;
    int i = 1;
    for (; i < argc && (argv[i][0] == '-' || argv[i][0] == '+') && argv[i][1]; ++i) {
        const char* arg = argv[i];
        if (!strcmp(arg, "--")) {
            ++i;
            break;
        }
        if (!strcmp(arg, "--version")) {
            tty_print(NCSH " version: " NCSH_VERSION "\n");
            return EXIT_SUCCESS;
        }
        if (!strcmp(arg, "--help") || !strcmp(arg, "-h")) {
            noninteractive_usage(stdout);
            return EXIT_SUCCESS;
        }
        if (!strcmp(arg, "--login")) {
            options->login = true;
        }
        else if (!strcmp(arg, "--norc")) {
            options->no_rc = true;
        }
        else if (!strcmp(arg, "--noprofile")) {
            options->no_profile = true;
        }
        else if (!options_letters(argc, argv, &i, options, &has_command, &from_stdin, shell)) {
            return 2;
        }
    }

    // $0 and the positional parameters: ncsh -c CMD NAME ARGS..., ncsh FILE ARGS..., ncsh - ARGS..., ncsh -s ARGS...
    if (has_command) {
        if (i >= argc) {
            tty_fprint(stderr, "ncsh: -c: option requires an argument\n");
            noninteractive_usage(stderr);
            return 2;
        }
        options->command = argv[i++];
        if (i < argc) {
            options->name = argv[i++];
        }
    }
    else if (i < argc && !strcmp(argv[i], "-")) {
        ++i;
    }
    else if (i < argc && !from_stdin) {
        options->file = argv[i++];
        options->name = options->file;
    }
    options->params = argv + i;
    options->params_count = (size_t)(argc - i);
    options->interactive |= !options->command && !options->file && isatty(STDIN_FILENO);
    return -1;
}

/* source_open
 * What the shell runs when it isn't used at a terminal: -c COMMANDS, a file, or stdin. buffer is the file's text, the
 * caller frees it.
 * Returns: 0, or the exit status when the file can't be read (printed).
 */
[[nodiscard]]
static int source_open(const Options* restrict options, Script* restrict script, char** restrict buffer)
{
    *buffer = NULL;
    if (options->command) {
        *script = script_init((Str){.value = (char*)options->command, .length = strlen(options->command)});
        return 0;
    }
    if (!options->file) {
        // stdin is read as the script runs: commands in it can read the lines after them (read, cat)
        *script = script_init_fd(STDIN_FILENO);
        return 0;
    }

    int fd = open(options->file, O_RDONLY | O_CLOEXEC);
    if (fd < 0) {
        int open_errno = errno;
        tty_fprintln(stderr, "ncsh: %s: %s", options->file, strerror(open_errno));
        return open_errno == ENOENT ? 127 : 126;
    }
    size_t len = 0;
    *buffer = noninteractive_read_all(fd, &len);
    int read_errno = errno;
    close(fd);
    if (!*buffer) {
        tty_fprintln(stderr, "ncsh: %s: %s", options->file, strerror(read_errno));
        return 126;
    }
    *script = script_init((Str){.value = *buffer, .length = len});
    return 0;
}

/* noninteractive_init
 * The shell for a script: no job control, history, z, or rc file, like other shells.
 */
[[nodiscard]]
static bool noninteractive_init(Shell* restrict shell, const Options* restrict options, char** restrict envp)
{
    if (!arena_init(shell)) {
        bestlineWriteStr(STDERR_FILENO, Str_Lit("ncsh: could not start up, not enough memory available.\n"));
        return false;
    }
    shell->interactive = false;
    // signals the shell was started with ignored stay ignored, and trap shows them, like bash (CI runners start
    // processes with SIGPIPE ignored)
    for (int sig = 1; sig < 64; ++sig) {
        struct sigaction current;
        if (sig != SIGKILL && sig != SIGSTOP && !sigaction(sig, NULL, &current) && current.sa_handler == SIG_IGN) {
            shell->traps[sig] = Str_Lit("");
            shell->trap_locked |= (uint64_t)1 << sig;
        }
    }
    env_new(shell, envp, &shell->arena);
    vars_new(shell);
    shell->pid = getpid();
    shell->start_time = (long)time(NULL);
    shell->name = Str_Get((char*)options->name);
    params_init(shell, options);
    shell_init(shell, options);
    profiles_run(shell, options);
    return true;
}

/* source_run
 * Runs when ncsh has something to run, or stdin is not a terminal:
 *   ncsh -c 'commands', ncsh script.sh, scripts with #!/bin/ncsh, or ncsh < script.sh.
 * Returns: exit status (0-255)
 */
[[nodiscard]]
static int source_run(Shell* restrict shell, const Options* restrict options, char** restrict envp)
{
    Script script;
    char* buffer;
    int rv = source_open(options, &script, &buffer);
    if (rv) {
        return rv;
    }
    shell->invocation = options->command ? 'c' : options->file ? 0 : 's';
    if (!(options->interactive ? init(shell, options, envp) : noninteractive_init(shell, options, envp))) {
        free(buffer);
        return EXIT_FAILURE;
    }

    if (options->file) {
        exec_script_frame(shell);
    }
    rv = script_run(&script, options->command ? "-c" : options->file ? options->file : "stdin", shell);

    script_free(&script);
    free(buffer);
    shell->input.buffer = NULL;
    cleanup(shell);
    return rv;
}

/* prompt_next
 * The prompt for the next line: PS1, or ncsh's own when it isn't set. more: for the other lines of a command, PS2.
 * What bestline can't draw, like the first lines of a prompt with several, is printed.
 * Returns: the prompt on the heap, the caller frees it. NULL when there's no current directory to show.
 */
[[nodiscard]]
static char* prompt_next(Shell* restrict shell, bool more)
{
    Arena scratch = shell->scratch;
    Var* var = vars_get(shell->vars, more ? Str_Lit("PS2") : Str_Lit("PS1"));
    Str prompt = Str_Lit("> ");
    if (var && var->type == V_STR) {
        prompt = ps1_expand(*estrdup(&var->val.s, &scratch), shell, &scratch);
    }
    else if (!more) {
        prompt = prompt_get(&shell->input, &scratch);
    }
    char* line = prompt.value ? strdup(prompt.value) : NULL;
    if (line) {
        char* direct = arena_malloc(&scratch, strlen(line) + 1, char);
        bestlinePromptSplit(line, direct);
        if (*direct) {
            tty_print("%s", direct);
            fflush(stdout);
        }
    }
    return line;
}

/* interactive_run
 * The main loop: read a command at the prompt, run it.
 *
 * Interactive mode several lifetimes. Examples:
 * 1. The lifetime of the shell, managed through the arena. See init and exit.
 * 2. The lifetime of the main loop of the shell, managed through the scratch arena.
 * 3. different modules like the interpreter have their own lifetime via the scratch arena.
 */
[[nodiscard]]
static int interactive_run(Shell* restrict shell, const Options* restrict options, char** restrict envp)
{
    int rv = EXIT_SUCCESS;
    welcome();
    if (!init(shell, options, envp)) {
        return EXIT_FAILURE;
    }

    startup_time();

    constexpr size_t scratch_keep = (size_t)1 << 22; // 4 MB
    char* prompt;
    while ((prompt = prompt_next(shell, false))) {
        bestlineTabAcceptsMode(tab_accepts(shell));
        errno = 0; // EINTR from something before would make a Ctrl-D look like a Ctrl-C
        shell->input.buffer = bestline(prompt);
        int read_errno = errno;
        free(prompt);
        errno = read_errno;
        if (!shell->input.buffer) {
            if (shell_terminating) {
                break;
            }
            // Check if bestline returned NULL due to interrupt (Ctrl+C)
            if (errno == EINTR) {
                errno = 0;
                continue;  // Continue to next iteration with fresh prompt
            }
            if (isatty(STDIN_FILENO) && jobs_warn_stopped(shell)) {
                shell->exit_warned = 1; // Ctrl-D isn't a command: for the next one
                continue;
            }
            break;  // EOF or other error, exit loop
        }

        shell->input.pos = strlen(shell->input.buffer) + 1;

        shell->before_run = history_save;
        int command_result = interpreter_run(shell, shell->scratch);
        while (command_result == EXIT_INCOMPLETE) { // if without fi, an open quote ...: read more lines
            prompt = prompt_next(shell, true);
            errno = 0;
            char* more = bestline(prompt ? prompt : "> ");
            int more_errno = errno;
            free(prompt);
            errno = more_errno;
            if (!more) { // Ctrl-D or Ctrl-C: the command is dropped
                if (errno != EINTR) {
                    tty_fprintln(stderr, "ncsh: syntax error: unexpected end of file");
                    shell->status = 2;
                }
                errno = 0;
                command_result = EXIT_SYNTAX_ERROR;
                break;
            }
            size_t len = strlen(shell->input.buffer);
            size_t more_len = strlen(more);
            char* joined = malloc(len + more_len + 2);
            if (!joined) {
                free(more);
                command_result = EXIT_FAILURE;
                break;
            }
            memcpy(joined, shell->input.buffer, len);
            joined[len] = '\n';
            memcpy(joined + len + 1, more, more_len + 1);
            free(more);
            free(shell->input.buffer);
            shell->input.buffer = joined;
            shell->input.pos = len + more_len + 2;
            command_result = interpreter_run(shell, shell->scratch);
        }
        if (shell->exit_warned) {
            --shell->exit_warned;
        }
        if (shell->before_run) { // nothing ran: a syntax error
            shell->before_run = NULL;
            history_save(shell, shell->scratch);
        }
        if (command_result == EXIT_FAILURE) {
            rv = EXIT_FAILURE;
            break;
        }
        else if (command_result == EXIT_SUCCESS_END) { // exit builtin: exit with its status
            rv = shell->status;
            break;
        }

        // a command typed over several lines goes in the history as one line, like bash: the line editor shows one
        // line, and history entries and ghost text with newlines in them confuse it
        char* history_text = shell->input.buffer;
        bool joinable = true;
        if (strchr(history_text, '\n')) {
            history_text = history_join_lines(history_text, &joinable, &shell->scratch);
        }
        ++shell->command_number;
        if (!shell->history_skip) {
            bestlineHistoryAdd(history_text);
        }
        shell->history_skip = false;
        if (joinable) {
            ac_add(history_text, strlen(history_text) + 1, shell->input.autocompletions_tree, &shell->arena);
        }
        shell->input.pos = 0;
        free(shell->input.buffer);
        arena_trim(&shell->scratch, scratch_keep); // a large command's memory doesn't stay in use at the prompt
    }

    exec_exit_trap(shell, shell->scratch);
    if (shell->exit_requested) {
        rv = shell->status;
    }
    tty_puts("exit");
    cleanup(shell);
    return rv;
}

/* main
 * Handles the command line, and whether the shell runs interactively.
 */
[[nodiscard]]
int main(int argc, char** argv, char** envp)
{
    debug_argsv(argc, argv);
    Shell shell = {0};
    Options options;
    int rv = options_parse(argc, argv, &options, &shell);
    if (rv >= 0) {
        return rv;
    }

    tty_init_caps(); // tty_fprintln and the other output functions use the terminal capabilities
    bool at_prompt = options.interactive && !options.command && !options.file && isatty(STDIN_FILENO);
    rv = at_prompt ? interactive_run(&shell, &options, envp) : source_run(&shell, &options, envp);
    if (terminal_pgrp > 0) { // the shell that started this one may have no job control: it doesn't take it back
        (void)tcsetpgrp(STDIN_FILENO, terminal_pgrp);
    }
    tty_deinit_caps();
    exec_end_by_signal();
    return rv;
}
