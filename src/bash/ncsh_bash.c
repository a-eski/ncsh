/* Copyright ncsh (C) by Alex Eski 2025 */
/* ncsh-bash: use parts of ncsh from bash.
 *
 * Brings ncsh's line editor (bestline + ghost text autocompletions from ncsh history), ncsh history,
 * and z to bash. The bash side lives in src/bash/ncsh.bash and is loaded with:
 *
 *     eval "$(ncsh-bash init bash)"
 *
 * Subcommands:
 *   init bash                        print the bash integration script.
 *   readline [--ps2 PS2] [--] PS1    read a command with ncsh's line editor and print it to stdout.
 *                                    exit 0: command read, 1: EOF (Ctrl-D), 130: interrupted (Ctrl-C), 2: error.
 *   history add [--] CMD             add a command to ncsh history.
 *   z [args]                         z for bash. Prints the directory to change to on stdout, the shell function does
 *                                    the cd since a child process can't change bash's working directory.
 *                                    z print/count/add/rm/remove work like the ncsh builtin.
 */

#ifndef _DEFAULT_SOURCE
#define _DEFAULT_SOURCE
#endif /* ifndef _DEFAULT_SOURCE */
#ifndef _POSIX_C_SOURCE
#define _POSIX_C_SOURCE 200809L
#endif /* ifndef _POSIX_C_SOURCE */

#include <assert.h>
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <linux/limits.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/file.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

#include "../arena.h"
#include "../conf.h"
#include "../defines.h"
#include "../env.h"
#include "../types.h"
#include "../eskilib/str.h"
#include "../io/ac.h"
#include "../io/bestline.h"
#include "../ttyio/ttyio.h"
#include "../z/z.h"
#include "ncsh_bash_init.h" // generated from src/bash/ncsh.bash by the makefile

#define NB_EXIT_OK 0
#define NB_EXIT_EOF 1
#define NB_EXIT_ERROR 2
#define NB_EXIT_INTERRUPT 130

#define NB_ARENA_CAPACITY ((size_t)1 << 26)
#define NB_SCRATCH_CAPACITY ((size_t)1 << 22)

#define NB_HINT_COLOR "\033[35m"       /* magenta foreground, same as ncsh */
#define NB_HINT_COLOR_RESET "\033[39m" /* reset foreground */

/* rewrite the history file from the in memory history once it grows past this size */
#define NB_HISTORY_COMPACT_BYTES (512 * 1024)

#define NB_MAX_COMPLETIONS 256

static Shell shell;
static char* memory;
static char* current_hint;
static Autocompletion_Node* ac_tree;

static void nb_arena_abort(void)
{
    const char msg[] = "ncsh-bash: ran out of memory.\n";
    (void)!write(STDERR_FILENO, msg, sizeof(msg) - 1);
    _exit(NB_EXIT_ERROR);
}

/* nb_init
 * Set up arenas, environment, and config locations (history file, z database location).
 * Doesn't load the rc file, ncsh-bash only needs the locations.
 */
[[nodiscard]]
static bool nb_init(char** envp)
{
    memory = malloc(NB_ARENA_CAPACITY + NB_SCRATCH_CAPACITY);
    if (!memory) {
        nb_arena_abort();
        return false;
    }
    arena_abort_fn_set(nb_arena_abort);
    shell.arena = (Arena){.start = memory, .end = memory + NB_ARENA_CAPACITY};
    shell.scratch = (Arena){.start = memory + NB_ARENA_CAPACITY, .end = memory + NB_ARENA_CAPACITY + NB_SCRATCH_CAPACITY};

    env_new(&shell, envp, &shell.arena);

    // conf_location_init creates ~/.config/ncsh but not ~/.config
    Str* home = env_home_get(shell.env);
    if (home && home->value) {
        char dot_config[PATH_MAX];
        int n = snprintf(dot_config, sizeof(dot_config), "%s/" DOT_CONFIG, home->value);
        if (n > 0 && (size_t)n < sizeof(dot_config)) {
            mkdir(dot_config, 0755);
        }
    }

    if (conf_location_init(&shell) != E_SUCCESS || conf_history_file_set(&shell) != E_SUCCESS) {
        tty_fputs("ncsh-bash: could not determine config location, is HOME set?", stderr);
        return false;
    }
    return true;
}

[[nodiscard]]
static bool nb_write_all(int fd, const char* buf, size_t len)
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

/* ---------------------------------------------------------------------------------------------------------------- */
/* init                                                                                                             */
/* ---------------------------------------------------------------------------------------------------------------- */

static int nb_init_script(int argc, char** argv)
{
    if (argc > 0 && strcmp(argv[0], "bash")) {
        tty_fprintln(stderr, "ncsh-bash: unsupported shell '%s', only bash is supported.", argv[0]);
        return NB_EXIT_ERROR;
    }

    char self[PATH_MAX];
    ssize_t len = readlink("/proc/self/exe", self, sizeof(self) - 1);
    if (len <= 0) {
        memcpy(self, "ncsh-bash", sizeof("ncsh-bash"));
    }
    else {
        self[len] = '\0';
    }

    // single quote the path for bash, ' becomes '\''
    printf("__ncsh_bash_bin='");
    for (char* c = self; *c; ++c) {
        if (*c == '\'') {
            fputs("'\\''", stdout);
        }
        else {
            putchar(*c);
        }
    }
    printf("'\n");
    for (const char* const* line = ncsh_bash_init_script; *line; ++line) {
        fputs(*line, stdout);
    }
    return fflush(stdout) ? NB_EXIT_ERROR : NB_EXIT_OK;
}

/* ---------------------------------------------------------------------------------------------------------------- */
/* z                                                                                                                */
/* ---------------------------------------------------------------------------------------------------------------- */

static int nb_z(int argc, char** argv, char** envp)
{
    // stdout only carries the directory for the z shell function to cd into.
    // everything z prints (messages, z print, errors) goes to stderr so it is shown to the user instead.
    int result_fd = dup(STDOUT_FILENO);
    if (result_fd < 0 || dup2(STDERR_FILENO, STDOUT_FILENO) < 0) {
        perror("ncsh-bash z: could not set up output");
        return NB_EXIT_ERROR;
    }

    if (!nb_init(envp)) {
        return NB_EXIT_ERROR;
    }

    // serialize access to the z database between shells
    char lock_file[PATH_MAX];
    int lock_len = snprintf(lock_file, sizeof(lock_file), "%s/z.lock", shell.config.location.value);
    int lock_fd = -1;
    if (lock_len > 0 && (size_t)lock_len < sizeof(lock_file)) {
        lock_fd = open(lock_file, O_RDWR | O_CREAT | O_CLOEXEC, 0600);
        if (lock_fd >= 0) {
            while (flock(lock_fd, LOCK_EX) == -1 && errno == EINTR) {
            }
        }
    }

    // a missing or empty database is normal for a new user, don't print z's messages about creating it on every call.
    // (path is built the same way as z_database_file_set)
    char db_file[PATH_MAX];
    struct stat db_stat;
    int db_len = snprintf(db_file, sizeof(db_file), "%s" Z_DATABASE_FILE, shell.config.location.value);
    bool fresh_db = db_len > 0 && (size_t)db_len < sizeof(db_file) && (stat(db_file, &db_stat) || !db_stat.st_size);
    int saved_err = -1;
    if (fresh_db) {
        int devnull = open("/dev/null", O_WRONLY | O_CLOEXEC);
        saved_err = dup(STDERR_FILENO);
        if (devnull >= 0 && saved_err >= 0) {
            dup2(devnull, STDOUT_FILENO); // stdout already points at stderr here
            dup2(devnull, STDERR_FILENO);
        }
        if (devnull >= 0) {
            close(devnull);
        }
    }

    z_Database db = {0};
    enum z_Result init_result = z_init(&shell.config.location, &db, &shell.arena);
    if (saved_err >= 0) {
        dup2(saved_err, STDOUT_FILENO);
        dup2(saved_err, STDERR_FILENO);
        close(saved_err);
    }
    if (init_result != Z_SUCCESS) {
        tty_fputs("ncsh-bash z: could not load z database.", stderr);
        return NB_EXIT_ERROR;
    }

    int rv = NB_EXIT_OK;
    bool modified = false;
    Str arg0 = argc > 0 ? Str_Get(argv[0]) : Str_Empty;

    if (argc == 1 && !strcmp(argv[0], "print")) {
        z_print(&db);
    }
    else if (argc == 1 && !strcmp(argv[0], "count")) {
        z_count(&db);
    }
    else if (argc == 2 && !strcmp(argv[0], "add")) {
        Str path = Str_Get(argv[1]);
        rv = z_add(&path, &db, &shell.arena) == Z_SUCCESS ? NB_EXIT_OK : NB_EXIT_EOF;
        modified = rv == NB_EXIT_OK;
    }
    else if (argc == 2 && (!strcmp(argv[0], "rm") || !strcmp(argv[0], "remove"))) {
        Str path = Str_Get(argv[1]);
        rv = z_remove(&path, &db) == Z_SUCCESS ? NB_EXIT_OK : NB_EXIT_EOF;
        modified = rv == NB_EXIT_OK;
    }
    else if (argc <= 1) {
        char cwd[PATH_MAX] = {0};
        if (!getcwd(cwd, sizeof(cwd))) {
            tty_perror("ncsh-bash z: could not load cwd information");
            return NB_EXIT_EOF;
        }

        Str output = {0};
        if (z_resolve(argc ? &arg0 : NULL, cwd, &db, &shell.arena, shell.scratch, &output) == Z_SUCCESS &&
            output.value) {
            modified = true;
            if (!nb_write_all(result_fd, output.value, strlen(output.value)) || !nb_write_all(result_fd, "\n", 1)) {
                rv = NB_EXIT_ERROR;
            }
        }
        else {
            rv = NB_EXIT_EOF;
        }
    }
    else {
        tty_fputs("ncsh-bash z: command not found, options not supported.", stderr);
        rv = NB_EXIT_ERROR;
    }

    if (modified && z_exit(&db) != Z_SUCCESS) {
        rv = NB_EXIT_ERROR;
    }

    if (lock_fd >= 0) {
        close(lock_fd);
    }
    close(result_fd);
    return rv;
}

/* ---------------------------------------------------------------------------------------------------------------- */
/* readline: autocompletions                                                                                        */
/* ---------------------------------------------------------------------------------------------------------------- */

static void nb_ac_add_on_history_load(const char* in, int n)
{
    assert(n > 0);
    ac_add((char*)in, (size_t)n, ac_tree, &shell.arena);
}

/* ghost text: the most used history entry starting with what has been typed so far */
static char* nb_hints(const char* buf, const char** ansi1, const char** ansi2)
{
    if (!buf || !*buf) {
        return NULL;
    }

    if (!ac_first((char*)buf, current_hint, ac_tree, shell.scratch) || !current_hint[0]) {
        current_hint[0] = '\0';
        return NULL;
    }

    *ansi1 = NB_HINT_COLOR;
    *ansi2 = NB_HINT_COLOR_RESET;
    return current_hint;
}

typedef struct {
    char* value;
    bool is_dir;
} Candidate;

typedef struct {
    size_t count;
    Candidate items[NB_MAX_COMPLETIONS];
} Candidates;

[[nodiscard]]
static bool nb_is_word_break(char c)
{
    return c == ' ' || c == '\t' || c == '\n' || c == ';' || c == '|' || c == '&' || c == '(' || c == ')' ||
           c == '<' || c == '>';
}

[[nodiscard]]
static bool nb_needs_escape(char c)
{
    return c && strchr(" \t\n'\"\\$`&;|()<>*?[]!{}#", c);
}

[[nodiscard]]
static char* nb_strndup(const char* s, size_t n, Arena* restrict a)
{
    char* d = arena_malloc(a, n + 1, char);
    memcpy(d, s, n);
    d[n] = '\0';
    return d;
}

static void nb_candidate_add(Candidates* restrict c, const char* value, size_t len, bool is_dir, Arena* restrict a)
{
    if (c->count >= NB_MAX_COMPLETIONS) {
        return;
    }
    c->items[c->count++] = (Candidate){.value = nb_strndup(value, len, a), .is_dir = is_dir};
}

static int nb_candidate_cmp(const void* a, const void* b)
{
    return strcmp(((const Candidate*)a)->value, ((const Candidate*)b)->value);
}

/* commands: executables in PATH, plus functions/aliases/builtins/keywords passed from bash in NCSH_BASH_CMDS */
static void nb_complete_commands(const char* word, size_t word_len, Candidates* restrict c, Arena* restrict a)
{
    char* cmds = getenv("NCSH_BASH_CMDS");
    if (cmds) {
        for (char* line = cmds; *line;) {
            char* end = strchr(line, '\n');
            size_t len = end ? (size_t)(end - line) : strlen(line);
            // skip helper functions like _git or __ncsh_bash_read unless explicitly asked for
            if (len >= word_len && !strncmp(line, word, word_len) && (line[0] != '_' || word[0] == '_')) {
                nb_candidate_add(c, line, len, false, a);
            }
            if (!end) {
                break;
            }
            line = end + 1;
        }
    }

    char* path = getenv("PATH");
    if (!path) {
        return;
    }
    char* paths = nb_strndup(path, strlen(path), a);
    char full[PATH_MAX];
    for (char* dir = strtok(paths, ":"); dir; dir = strtok(NULL, ":")) {
        DIR* d = opendir(dir);
        if (!d) {
            continue;
        }
        struct dirent* ent;
        while ((ent = readdir(d)) && c->count < NB_MAX_COMPLETIONS) {
            if (ent->d_name[0] == '.' || strncmp(ent->d_name, word, word_len)) {
                continue;
            }
            int n = snprintf(full, sizeof(full), "%s/%s", dir, ent->d_name);
            struct stat sb;
            if (n > 0 && (size_t)n < sizeof(full) && !stat(full, &sb) && S_ISREG(sb.st_mode) && !access(full, X_OK)) {
                nb_candidate_add(c, ent->d_name, strlen(ent->d_name), false, a);
            }
        }
        closedir(d);
    }
}

/* paths: entries of the directory part of word starting with the rest of word */
static void nb_complete_paths(const char* word, size_t word_len, Candidates* restrict c, Arena* restrict a)
{
    const char* slash = strrchr(word, '/');
    size_t dir_part_len = slash ? (size_t)(slash - word) + 1 : 0;
    const char* base = word + dir_part_len;
    size_t base_len = word_len - dir_part_len;

    // directory to list, with ~ expanded
    char dir[PATH_MAX];
    if (!dir_part_len) {
        memcpy(dir, ".", 2);
    }
    else if (word[0] == '~' && (word[1] == '/')) {
        char* home = getenv("HOME");
        int n = snprintf(dir, sizeof(dir), "%s%.*s", home ? home : "", (int)(dir_part_len - 1), word + 1);
        if (n < 0 || (size_t)n >= sizeof(dir)) {
            return;
        }
    }
    else {
        if (dir_part_len >= sizeof(dir)) {
            return;
        }
        memcpy(dir, word, dir_part_len);
        dir[dir_part_len] = '\0';
    }

    DIR* d = opendir(dir);
    if (!d) {
        return;
    }

    char full[PATH_MAX];
    char display[PATH_MAX];
    struct dirent* ent;
    while ((ent = readdir(d)) && c->count < NB_MAX_COMPLETIONS) {
        if (!strcmp(ent->d_name, ".") || !strcmp(ent->d_name, "..")) {
            continue;
        }
        if (ent->d_name[0] == '.' && base[0] != '.') {
            continue;
        }
        if (strncmp(ent->d_name, base, base_len)) {
            continue;
        }

        bool is_dir = false;
#ifdef _DIRENT_HAVE_D_TYPE
        if (ent->d_type == DT_DIR) {
            is_dir = true;
        }
        else if (ent->d_type == DT_LNK || ent->d_type == DT_UNKNOWN)
#endif /* ifdef _DIRENT_HAVE_D_TYPE */
        {
            struct stat sb;
            int n = snprintf(full, sizeof(full), "%s/%s", dir, ent->d_name);
            is_dir = n > 0 && (size_t)n < sizeof(full) && !stat(full, &sb) && S_ISDIR(sb.st_mode);
        }

        int n = snprintf(display, sizeof(display), "%.*s%s%s", (int)dir_part_len, word, ent->d_name, is_dir ? "/" : "");
        if (n > 0 && (size_t)n < sizeof(display)) {
            nb_candidate_add(c, display, (size_t)n, is_dir, a);
        }
    }
    closedir(d);
}

/* append s to out, backslash escaping characters special to bash */
static size_t nb_escape(char* restrict out, size_t out_len, size_t pos, const char* s)
{
    for (; *s && pos + 2 < out_len; ++s) {
        if (nb_needs_escape(*s)) {
            out[pos++] = '\\';
        }
        out[pos++] = *s;
    }
    out[pos] = '\0';
    return pos;
}

static void nb_completion_add(bestlineCompletions* lc, const char* buf, size_t word_start, size_t pos,
                              const char* insert, bool add_space)
{
    char line[NCSH_MAX_INPUT * 2];
    if (word_start >= sizeof(line)) {
        return;
    }
    memcpy(line, buf, word_start);
    size_t n = nb_escape(line, sizeof(line), word_start, insert);
    int written = snprintf(line + n, sizeof(line) - n, "%s%s", add_space ? " " : "", buf + pos);
    if (written < 0 || (size_t)written >= sizeof(line) - n) {
        return;
    }
    bestlineAddCompletion(lc, line);
}

/* tab: accept the ghost text if there is one, otherwise complete the word under the cursor as a command or path */
static void nb_completion(const char* buf, int pos, bestlineCompletions* lc)
{
    if (!buf || pos < 0) {
        return;
    }

    size_t len = strlen(buf);
    size_t cursor = (size_t)pos > len ? len : (size_t)pos;

    if (cursor == len && len && ac_first((char*)buf, current_hint, ac_tree, shell.scratch) && current_hint[0]) {
        char line[NCSH_MAX_INPUT * 2];
        int n = snprintf(line, sizeof(line), "%s%s", buf, current_hint);
        if (n > 0 && (size_t)n < sizeof(line)) {
            bestlineAddCompletion(lc, line);
        }
        return;
    }

    // find the start of the word under the cursor, treating backslash escaped breaks as part of the word
    size_t word_start = cursor;
    while (word_start > 0 && !(nb_is_word_break(buf[word_start - 1]) && !(word_start >= 2 && buf[word_start - 2] == '\\'))) {
        --word_start;
    }

    // quoted words and expansions are left alone
    for (size_t i = word_start; i < cursor; ++i) {
        if (buf[i] == '\'' || buf[i] == '"' || buf[i] == '$' || buf[i] == '`') {
            return;
        }
    }

    Arena scratch = shell.scratch;
    char word[PATH_MAX];
    size_t word_len = 0;
    for (size_t i = word_start; i < cursor && word_len + 1 < sizeof(word); ++i) {
        if (buf[i] == '\\' && i + 1 < cursor) {
            ++i;
        }
        word[word_len++] = buf[i];
    }
    word[word_len] = '\0';

    size_t before = word_start;
    while (before > 0 && (buf[before - 1] == ' ' || buf[before - 1] == '\t')) {
        --before;
    }
    bool command_position = !before || strchr(";|&(\n", buf[before - 1]);

    Candidates* c = arena_malloc(&scratch, 1, Candidates);
    if (command_position && word_len && !strchr(word, '/')) {
        nb_complete_commands(word, word_len, c, &scratch);
    }
    else {
        nb_complete_paths(word, word_len, c, &scratch);
    }

    if (!c->count) {
        return;
    }

    qsort(c->items, c->count, sizeof(Candidate), nb_candidate_cmp);
    size_t unique = 1;
    for (size_t i = 1; i < c->count; ++i) {
        if (strcmp(c->items[i].value, c->items[unique - 1].value)) {
            c->items[unique++] = c->items[i];
        }
    }
    c->count = unique;

    if (c->count == 1) {
        nb_completion_add(lc, buf, word_start, cursor, c->items[0].value, !c->items[0].is_dir);
        return;
    }

    // insert the longest common prefix first, if it adds anything
    size_t common = strlen(c->items[0].value);
    for (size_t i = 1; i < c->count; ++i) {
        size_t j = 0;
        while (j < common && c->items[i].value[j] == c->items[0].value[j]) {
            ++j;
        }
        common = j;
    }
    if (common > word_len) {
        char* prefix = nb_strndup(c->items[0].value, common, &scratch);
        nb_completion_add(lc, buf, word_start, cursor, prefix, false);
        return;
    }

    // otherwise cycle through the candidates with tab
    for (size_t i = 0; i < c->count; ++i) {
        nb_completion_add(lc, buf, word_start, cursor, c->items[i].value, !c->items[i].is_dir);
    }
}

/* ---------------------------------------------------------------------------------------------------------------- */
/* readline: prompt, multiline input, history                                                                       */
/* ---------------------------------------------------------------------------------------------------------------- */

/* nb_prompt_prepare
 * bestline draws single line prompts and measures them skipping CSI (color) sequences.
 * Make a bash prompt (from ${PS1@P}) fit that:
 * - everything up to the last newline is printed now, only the last line is given to bestline.
 * - \001 and \002 (readline's invisible markers from \[ \]) are removed.
 * - OSC sequences (like setting the terminal title) are printed now, bestline would count them as visible.
 */
[[nodiscard]]
static char* nb_prompt_prepare(const char* raw, int out_fd, Arena* restrict a)
{
    const char* last_line = strrchr(raw, '\n');
    last_line = last_line ? last_line + 1 : raw;

    size_t raw_len = strlen(raw);
    char* prompt = arena_malloc(a, raw_len + 1, char);
    char* direct = arena_malloc(a, raw_len + 1, char); // printed before bestline takes over
    size_t p = 0;
    size_t d = 0;

    for (const char* c = raw; *c; ++c) {
        bool in_last_line = c >= last_line;
        if (*c == '\001' || *c == '\002') {
            continue;
        }
        if (c[0] == '\033' && c[1] == ']') {
            // OSC: ends with BEL or ST (ESC \)
            const char* end = c + 2;
            while (*end && *end != '\a' && !(end[0] == '\033' && end[1] == '\\')) {
                ++end;
            }
            size_t len = (size_t)(end - c) + (*end == '\a' ? 1 : *end ? 2 : 0);
            memcpy(direct + d, c, len);
            d += len;
            c += len - 1;
            continue;
        }
        if (in_last_line) {
            prompt[p++] = *c;
        }
        else {
            direct[d++] = *c;
        }
    }
    prompt[p] = '\0';

    if (d && !nb_write_all(out_fd, direct, d)) {
        return prompt;
    }
    return prompt;
}

/* nb_needs_more_input
 * Whether cmd is an incomplete bash command (unterminated quote, if without fi, heredoc without terminator, ...)
 * and the user should be prompted with PS2 for more. Asks bash itself via bash -n so the rules match exactly.
 */
[[nodiscard]]
static bool nb_needs_more_input(const char* cmd)
{
    size_t len = strlen(cmd);
    size_t backslashes = 0;
    while (backslashes < len && cmd[len - 1 - backslashes] == '\\') {
        ++backslashes;
    }
    if (backslashes % 2) {
        return true;
    }

    int in[2];
    int err[2];
    if (pipe(in) == -1) {
        return false;
    }
    if (pipe(err) == -1) {
        close(in[0]);
        close(in[1]);
        return false;
    }

    pid_t pid = fork();
    if (pid < 0) {
        close(in[0]);
        close(in[1]);
        close(err[0]);
        close(err[1]);
        return false;
    }
    if (pid == 0) {
        dup2(in[0], STDIN_FILENO);
        dup2(err[1], STDERR_FILENO);
        int devnull = open("/dev/null", O_WRONLY);
        if (devnull >= 0) {
            dup2(devnull, STDOUT_FILENO);
        }
        close(in[0]);
        close(in[1]);
        close(err[0]);
        close(err[1]);
        setenv("LC_ALL", "C", 1);
        unsetenv("BASH_ENV");
        unsetenv("ENV");
        char* bash = getenv("NCSH_BASH_PATH");
        if (!bash || !*bash) {
            bash = "bash";
        }
        execlp(bash, bash, "-O", "extglob", "-n", (char*)NULL);
        _exit(127);
    }

    close(in[0]);
    close(err[1]);
    (void)nb_write_all(in[1], cmd, len);
    (void)nb_write_all(in[1], "\n", 1);
    close(in[1]);

    char output[4096];
    size_t total = 0;
    ssize_t n;
    while (total + 1 < sizeof(output) && (n = read(err[0], output + total, sizeof(output) - 1 - total)) != 0) {
        if (n < 0) {
            if (errno == EINTR) {
                continue;
            }
            break;
        }
        total += (size_t)n;
    }
    output[total] = '\0';
    close(err[0]);

    int status;
    while (waitpid(pid, &status, 0) == -1 && errno == EINTR) {
    }

    return strstr(output, "unexpected end of file") || strstr(output, "unexpected EOF") ||
           strstr(output, "here-document");
}

/* nb_history_append
 * Append a command to the ncsh history file shared with ncsh.
 * Appends instead of rewriting so commands from other open shells aren't lost.
 * Multiline commands aren't saved since the history file is one command per line.
 */
static void nb_history_append(const char* cmd, const char* last_entry)
{
    char* file = shell.config.history_file.value;
    if (!file || !*cmd || *cmd == ' ' || strchr(cmd, '\n') || (last_entry && !strcmp(cmd, last_entry))) {
        return;
    }

    size_t len = strlen(cmd);
    char* line = arena_malloc(&shell.scratch, len + 2, char);
    memcpy(line, cmd, len);
    line[len] = '\n';

    int fd = open(file, O_WRONLY | O_APPEND | O_CREAT | O_CLOEXEC, 0600);
    if (fd < 0) {
        return;
    }
    (void)nb_write_all(fd, line, len + 1);

    struct stat sb;
    bool compact = !fstat(fd, &sb) && sb.st_size > NB_HISTORY_COMPACT_BYTES;
    if (compact && flock(fd, LOCK_EX | LOCK_NB) == 0) {
        // keep the most recent entries (what is loaded in memory) and drop the rest
        bestlineHistoryAdd(cmd);
        char tmp[PATH_MAX];
        int n = snprintf(tmp, sizeof(tmp), "%s.%d.tmp", file, (int)getpid());
        if (n > 0 && (size_t)n < sizeof(tmp) && !bestlineHistorySave(tmp)) {
            if (rename(tmp, file) == -1) {
                remove(tmp);
            }
        }
    }
    close(fd);
}

/* history add [--] CMD: add a command to ncsh history */
static int nb_history(int argc, char** argv, char** envp)
{
    int i = 0;
    if (i < argc && !strcmp(argv[i], "add")) {
        ++i;
    }
    else {
        tty_fputs("ncsh-bash history: usage: ncsh-bash history add [--] COMMAND", stderr);
        return NB_EXIT_ERROR;
    }
    if (i < argc && !strcmp(argv[i], "--")) {
        ++i;
    }
    if (i >= argc) {
        return NB_EXIT_ERROR;
    }

    if (!nb_init(envp)) {
        return NB_EXIT_ERROR;
    }
    if (shell.config.history_file.value) {
        bestlineHistoryLoad(shell.config.history_file.value);
    }
    unsigned count = bestlineHistoryCount();
    nb_history_append(argv[i], count ? bestlineHistory()[count - 1] : NULL);
    return NB_EXIT_OK;
}

static void nb_signal_noop(int sig)
{
    (void)sig;
}

static int nb_readline(int argc, char** argv, char** envp)
{
    const char* ps1 = "$ ";
    const char* ps2 = "> ";
    for (int i = 0; i < argc; ++i) {
        if (!strcmp(argv[i], "--ps2") && i + 1 < argc) {
            ps2 = argv[++i];
        }
        else if (!strcmp(argv[i], "--")) {
            if (i + 1 < argc) {
                ps1 = argv[i + 1];
            }
            break;
        }
        else {
            ps1 = argv[i];
        }
    }

    int tty_fd = open("/dev/tty", O_RDWR | O_CLOEXEC);
    int in_fd = isatty(STDIN_FILENO) ? STDIN_FILENO : tty_fd;
    int out_fd = tty_fd >= 0 ? tty_fd : STDERR_FILENO;
    if (in_fd < 0 || !isatty(in_fd) || !isatty(out_fd)) {
        tty_fputs("ncsh-bash readline: not connected to a terminal.", stderr);
        return NB_EXIT_ERROR;
    }

    if (!nb_init(envp)) {
        return NB_EXIT_ERROR;
    }

    // bestline re-raises SIGINT/SIGQUIT after Ctrl-C/Ctrl-\, catch them so we can exit normally with 130.
    // dying from SIGINT would make bash abort its read/eval loop.
    struct sigaction sa = {0};
    sa.sa_handler = nb_signal_noop;
    sigemptyset(&sa.sa_mask);
    sigaction(SIGINT, &sa, NULL);
    sigaction(SIGQUIT, &sa, NULL);
    signal(SIGPIPE, SIG_IGN);
    // Ctrl-Z would stop this process while bash waits on it in a command substitution
    bestlineNoSuspendMode(1);

    current_hint = arena_malloc(&shell.arena, NCSH_MAX_INPUT, char);
    ac_tree = ac_alloc(&shell.arena);
    bestlineSetHintsCallback(nb_hints);
    bestlineSetCompletionCallback(nb_completion);
    bestlineSetOnHistoryLoadedCallback(nb_ac_add_on_history_load);
    if (shell.config.history_file.value) {
        bestlineHistoryLoad(shell.config.history_file.value);
    }
    unsigned history_count = bestlineHistoryCount();
    char* last_entry = NULL;
    if (history_count) {
        char* last = bestlineHistory()[history_count - 1];
        last_entry = nb_strndup(last, strlen(last), &shell.arena);
    }

    char* prompt = nb_prompt_prepare(ps1, out_fd, &shell.arena);
    char* line = bestlineRaw(prompt, in_fd, out_fd);
    if (!line) {
        return errno == EINTR ? NB_EXIT_INTERRUPT : NB_EXIT_EOF;
    }

    size_t cmd_len = strlen(line);
    char* cmd = line;
    char* continuation_prompt = NULL;
    while (nb_needs_more_input(cmd)) {
        if (!continuation_prompt) {
            continuation_prompt = nb_prompt_prepare(ps2, out_fd, &shell.arena);
        }
        char* next = bestlineRaw(continuation_prompt, in_fd, out_fd);
        if (!next) {
            if (errno == EINTR) {
                free(cmd);
                return NB_EXIT_INTERRUPT;
            }
            break; // EOF: give bash what we have, it reports the syntax error
        }
        size_t next_len = strlen(next);
        char* joined = realloc(cmd, cmd_len + 1 + next_len + 1);
        if (!joined) {
            free(next);
            break;
        }
        cmd = joined;
        cmd[cmd_len] = '\n';
        memcpy(cmd + cmd_len + 1, next, next_len + 1);
        cmd_len += 1 + next_len;
        free(next);
    }

    int rv = nb_write_all(STDOUT_FILENO, cmd, cmd_len) ? NB_EXIT_OK : NB_EXIT_ERROR;
    // with history expansion on, bash may rewrite lines containing !, it adds the expanded line with history add
    char* histexpand = getenv("NCSH_BASH_HISTEXPAND");
    if (!(histexpand && *histexpand && strchr(cmd, '!'))) {
        nb_history_append(cmd, last_entry);
    }
    free(cmd);
    return rv;
}

/* ---------------------------------------------------------------------------------------------------------------- */
/* main                                                                                                             */
/* ---------------------------------------------------------------------------------------------------------------- */

#ifndef NCSH_BASH_TEST /* tests include this file to reach the static functions and provide their own main */
static void nb_usage(FILE* out)
{
    fputs("ncsh-bash " NCSH_VERSION ": use ncsh's line editor, history, and z from bash.\n"
          "\n"
          "Add this to the end of your ~/.bashrc:\n"
          "    eval \"$(ncsh-bash init bash)\"\n"
          "\n"
          "Subcommands:\n"
          "    init bash                       print the bash integration script\n"
          "    readline [--ps2 PS2] [--] PS1   read a command with ncsh's line editor, print it to stdout\n"
          "    z [dir|print|count|add|rm]      z, prints the directory to change to\n"
          "    history add [--] COMMAND        add a command to ncsh history\n",
          out);
}

int main(int argc, char** argv, char** envp)
{
    if (argc < 2) {
        nb_usage(stderr);
        return NB_EXIT_ERROR;
    }

    // older ttyio versions crash printing errors (tty_perror) when the terminal has no colors.
    // fixed in ttyio's tty_color_set, remove once that fix is in the ttyio version ncsh builds with.
    char* term = getenv("TERM");
    if (!term || !*term || !strcmp(term, "dumb")) {
        setenv("TERM", "xterm-256color", 1);
    }

    int rv;
    if (!strcmp(argv[1], "init")) {
        return nb_init_script(argc - 2, argv + 2);
    }
    else if (!strcmp(argv[1], "readline")) {
        tty_init_caps();
        rv = nb_readline(argc - 2, argv + 2, envp);
    }
    else if (!strcmp(argv[1], "history")) {
        tty_init_caps();
        rv = nb_history(argc - 2, argv + 2, envp);
    }
    else if (!strcmp(argv[1], "z")) {
        tty_init_caps();
        rv = nb_z(argc - 2, argv + 2, envp);
    }
    else if (!strcmp(argv[1], "-h") || !strcmp(argv[1], "--help") || !strcmp(argv[1], "help")) {
        nb_usage(stdout);
        return NB_EXIT_OK;
    }
    else if (!strcmp(argv[1], "-v") || !strcmp(argv[1], "--version")) {
        puts("ncsh-bash " NCSH_VERSION);
        return NB_EXIT_OK;
    }
    else {
        nb_usage(stderr);
        return NB_EXIT_ERROR;
    }

    tty_deinit_caps();
    free(memory);
    return rv;
}
#endif /* ifndef NCSH_BASH_TEST */
