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
#include <errno.h>
#include <fcntl.h>
#include <linux/limits.h>
#include <poll.h>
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
#include "../io/complete.h"
#include "../io/history.h"
#include "../perror.h"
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
            shell_perror("ncsh-bash z: could not load cwd information");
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

/* ---------------------------------------------------------------------------------------------------------------- */
/* completion: from bash                                                                                            */
/* ---------------------------------------------------------------------------------------------------------------- */

/* A copy of the user's bash that answers requests (__ncsh_bash_complete_server in ncsh.bash). It's a child of this
 * process: bash started it, then ran exec to become ncsh-bash.
 *
 * Requests and answers are fields that end with a null character. Requests: "v" and the start of a variable's name, or
 * "c", the number of words, the words, the text to complete and the command up to the cursor. An answer has a field of
 * flags that starts with +, the completions, and an empty field. */
static struct {
    pid_t pid;
    int in;
    int out;
    int tty;
} server = {.pid = -1, .in = -1, .out = -1, .tty = -1};

/* commands whose completions the server had to load, for the user's bash to load too */
static char loaded_commands[1024];

/* keys typed while a completion was running. What the line editor doesn't read before enter is for the next prompt. */
static struct {
    size_t start;
    size_t end;
    char keys[4096];
} typed;

static int nb_tty_read(int fd, void* buf, int n)
{
    if (n > 0 && typed.start < typed.end) {
        size_t len = typed.end - typed.start < (size_t)n ? typed.end - typed.start : (size_t)n;
        memcpy(buf, typed.keys + typed.start, len);
        typed.start += len;
        return (int)len;
    }
    return (int)read(fd, buf, (size_t)n);
}

/* those keys are pending input too */
static int nb_tty_poll(int fd, int events, int timeout)
{
    if ((events & POLLIN) && typed.start < typed.end) {
        return 1;
    }
    struct pollfd p = {.fd = fd, .events = (short)events};
    return poll(&p, 1, timeout);
}

static void nb_server_stop(void)
{
    if (server.pid <= 0) {
        return;
    }
    // it has its own process group, with the programs that completions run
    kill(-server.pid, SIGKILL);
    kill(server.pid, SIGKILL);
    while (waitpid(server.pid, NULL, 0) == -1 && errno == EINTR) {
    }
    close(server.in);
    close(server.out);
    server.pid = -1;
}

static void nb_server_init(pid_t pid, int in, int out, int tty)
{
    if (pid <= 0 || fcntl(in, F_SETFD, FD_CLOEXEC) == -1 || fcntl(out, F_SETFD, FD_CLOEXEC) == -1) {
        return;
    }
    server.pid = pid;
    server.in = in;
    server.out = out;
    server.tty = tty;
    setpgid(pid, pid);
    atexit(nb_server_stop);
}

/* nb_server_ask
 * Send a request and wait for the answer. Ctrl-C stops the server and is left to the line editor, other keys are kept
 * for it. Returns: the length of the answer, 0 without one.
 */
[[nodiscard]]
static size_t nb_server_ask(const char* request, size_t len, char** restrict answer)
{
    constexpr size_t max = 1 << 22;
    *answer = NULL;
    if (server.pid <= 0) {
        return 0;
    }
    if (!nb_write_all(server.out, request, len)) {
        nb_server_stop();
        return 0;
    }

    char* buf = NULL;
    size_t size = 0;
    size_t capacity = 0;
    while (size < 2 || buf[size - 1] || buf[size - 2]) {
        if (capacity - size < 4096) {
            capacity = capacity ? capacity * 2 : 1 << 14;
            char* grown = capacity <= max ? realloc(buf, capacity) : NULL;
            if (!grown) {
                break;
            }
            buf = grown;
        }

        if (typed.start == typed.end) {
            typed.start = typed.end = 0;
        }
        size_t room = typed.end < sizeof(typed.keys) ? sizeof(typed.keys) - typed.end : 0;
        struct pollfd fds[2] = {{.fd = server.in, .events = POLLIN},
                                {.fd = room ? server.tty : -1, .events = POLLIN}};
        if (poll(fds, 2, -1) == -1) {
            if (errno == EINTR) {
                continue;
            }
            break;
        }
        if (room && fds[1].revents) {
            ssize_t n = read(server.tty, typed.keys + typed.end, room);
            if (n <= 0) {
                server.tty = -1;
            }
            else if (memchr(typed.keys + typed.end, 'C' - '@', (size_t)n)) {
                typed.keys[0] = 'C' - '@';
                typed.start = 0;
                typed.end = 1;
                break;
            }
            else {
                typed.end += (size_t)n;
            }
        }
        if (fds[0].revents) {
            ssize_t n = read(server.in, buf + size, capacity - size);
            if (n <= 0) {
                if (n < 0 && errno == EINTR) {
                    continue;
                }
                break;
            }
            size += (size_t)n;
        }
    }

    if (size < 2 || buf[size - 1] || buf[size - 2]) {
        free(buf);
        nb_server_stop();
        return 0;
    }
    *answer = buf;
    return size;
}

[[nodiscard]]
static size_t nb_field_add(char* restrict request, size_t pos, const char* restrict value, size_t len)
{
    memcpy(request + pos, value, len);
    request[pos + len] = '\0';
    return pos + len + 1;
}

static void nb_complete_variables(const char* start, size_t len, Candidates* restrict c, Arena* restrict a)
{
    char* request = arena_malloc(a, len + 8, char);
    size_t n = nb_field_add(request, 0, "v", 1);
    n = nb_field_add(request, n, start, len);
    char* answer;
    size_t size = nb_server_ask(request, n, &answer);
    for (size_t i = size ? strlen(answer) + 1 : 0; i < size && answer[i]; i += strlen(answer + i) + 1) {
        // names of ncsh.bash only when asked for
        if (strncmp(answer + i, "__ncsh_bash_", 12) || len >= 3) {
            complete_candidate_add(c, answer + i, strlen(answer + i), false, a);
        }
    }
    free(answer);
}

/* nb_complete_from_bash
 * Ask bash for the completions of the command, like those for git's branches and options.
 * Returns: false when files are to be completed instead.
 */
[[nodiscard]]
static bool nb_complete_from_bash(const char* line, size_t len, const Command_Line* restrict command,
                                  Candidates* restrict c, Arena* restrict a)
{
    if (server.pid <= 0) {
        return false;
    }

    size_t max = 64 + 2 * (len + 1);
    for (size_t i = 0; i < command->count; ++i) {
        max += strlen(command->words[i]) + 1;
    }
    char* request = arena_malloc(a, max, char);
    char count[24];
    int count_len = snprintf(count, sizeof(count), "%zu", command->count);
    size_t n = nb_field_add(request, 0, "c", 1);
    n = nb_field_add(request, n, count, (size_t)count_len);
    for (size_t i = 0; i < command->count; ++i) {
        n = nb_field_add(request, n, command->words[i], strlen(command->words[i]));
    }
    n = nb_field_add(request, n, line + command->text_start, len - command->text_start);
    n = nb_field_add(request, n, line + command->start, len - command->start);

    char* answer;
    size_t size = nb_server_ask(request, n, &answer);
    if (!size) {
        // after Ctrl-C nothing else is completed
        return typed.start < typed.end && typed.keys[typed.start] == 'C' - '@';
    }

    bool filenames = strchr(answer, 'f');
    bool no_space = strchr(answer, 'n');
    bool files = strchr(answer, 'd');
    if (strchr(answer, 'l') && strlen(loaded_commands) + strlen(command->words[0]) + 2 < sizeof(loaded_commands)) {
        strcat(loaded_commands, "\x1e");
        strcat(loaded_commands, command->words[0]);
    }

    for (size_t i = strlen(answer) + 1; i < size && answer[i]; i += strlen(answer + i) + 1) {
        if (c->count >= COMPLETE_MAX) {
            break;
        }
        const char* value = answer + i;
        size_t value_len = strlen(value);
        bool is_dir = false;
        char* copy = arena_malloc(a, value_len + 2, char);
        memcpy(copy, value, value_len);
        if (filenames) {
            char path[PATH_MAX];
            const char* home = value[0] == '~' && value[1] == '/' ? getenv("HOME") : NULL;
            int path_len = snprintf(path, sizeof(path), "%s%s", home ? home : "", home ? value + 1 : value);
            struct stat sb;
            is_dir = path_len > 0 && (size_t)path_len < sizeof(path) && !stat(path, &sb) && S_ISDIR(sb.st_mode);
            if (is_dir && value[value_len - 1] != '/') {
                copy[value_len] = '/';
            }
        }
        bool has_space = !filenames && value[value_len - 1] == ' ';
        c->items[c->count++] = (Candidate){.value = copy, .is_dir = is_dir || no_space || has_space, .as_is = !filenames};
    }
    free(answer);
    return !files;
}

/* ---------------------------------------------------------------------------------------------------------------- */
/* completion: tab                                                                                                  */
/* ---------------------------------------------------------------------------------------------------------------- */

/* functions, aliases, builtins and keywords, passed from bash in NCSH_BASH_CMDS */
static void nb_complete_commands(const char* word, size_t word_len, Candidates* restrict c, Arena* restrict a)
{
    char* cmds = getenv("NCSH_BASH_CMDS");
    if (cmds) {
        for (char* line = cmds; *line;) {
            char* end = strchr(line, '\n');
            size_t len = end ? (size_t)(end - line) : strlen(line);
            // skip helper functions like _git or __ncsh_bash_read unless explicitly asked for
            if (len >= word_len && !strncmp(line, word, word_len) && (line[0] != '_' || word[0] == '_')) {
                complete_candidate_add(c, line, len, false, a);
            }
            if (!end) {
                break;
            }
            line = end + 1;
        }
    }
}

static void nb_completion(const char* buf, int pos, bestlineCompletions* lc)
{
    if (!buf || pos < 0) {
        return;
    }
    Completion_Source source = {.commands = nb_complete_commands,
                                .variables = nb_complete_variables,
                                .arguments = nb_complete_from_bash,
                                .word_breaks = getenv("NCSH_BASH_WORDBREAKS")};
    complete_line(buf, (size_t)pos, &source, lc, shell.scratch);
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

    // each message is "bash: line 1: ...". After a syntax error bash prints the line it's in, that isn't searched.
    bool incomplete = false;
    for (char* line = strtok(output, "\n"); line; line = strtok(NULL, "\n")) {
        char* message = strstr(line, ": line ");
        if (!message) {
            continue;
        }
        message += sizeof(": line ") - 1;
        message += strspn(message, "0123456789");
        if (!strncmp(message, ": syntax error near ", 20)) {
            return false; // more input can't fix it
        }
        if (!strncmp(message, ": syntax error: unexpected end of file", 38) ||
            !strncmp(message, ": unexpected EOF ", 17) || !strncmp(message, ": warning: here-document ", 25)) {
            incomplete = true;
        }
    }
    return incomplete;
}

/* nb_history_append
 * Append a command to the ncsh history file shared with ncsh.
 * Multiline commands aren't saved since the history file is one command per line.
 */
static void nb_history_append(const char* cmd)
{
    if (*cmd != ' ') { // like HISTCONTROL=ignorespace
        history_file_append(shell.config.history_file.value, cmd);
    }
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
    nb_history_append(argv[i]);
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
    pid_t server_pid = -1;
    for (int i = 0; i < argc; ++i) {
        if (!strcmp(argv[i], "--ps2") && i + 1 < argc) {
            ps2 = argv[++i];
        }
        else if (!strcmp(argv[i], "--complete") && i + 1 < argc) { // answers on 3, requests on 4
            server_pid = (pid_t)strtol(argv[++i], NULL, 10);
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

    nb_server_init(server_pid, 3, 4, in_fd);
    bestlineUserIO(nb_tty_read, NULL, nb_tty_poll);
    const char* typed_before = getenv("NCSH_BASH_TYPED");
    if (typed_before) {
        typed.end = strlen(typed_before) < sizeof(typed.keys) ? strlen(typed_before) : sizeof(typed.keys);
        memcpy(typed.keys, typed_before, typed.end);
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
    const char* tab = getenv("NCSH_TAB");
    bestlineTabAcceptsMode(tab && !strcmp(tab, "accept"));

    current_hint = arena_malloc(&shell.arena, NCSH_MAX_INPUT, char);
    ac_tree = ac_alloc(&shell.arena);
    bestlineSetHintsCallback(nb_hints);
    bestlineSetCompletionCallback(nb_completion);
    bestlineSetOnHistoryLoadedCallback(nb_ac_add_on_history_load);
    if (shell.config.history_file.value) {
        bestlineHistoryLoad(shell.config.history_file.value);
    }

    char* prompt = nb_prompt_prepare(ps1, out_fd, &shell.arena);
    char* line = bestlineRaw(prompt, in_fd, out_fd);
    if (!line) {
        return errno == EINTR ? NB_EXIT_INTERRUPT : NB_EXIT_EOF;
    }

    size_t cmd_len = strlen(line);
    char* cmd = line;
    char* continuation_prompt = NULL;
    bool unfinished = false;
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
            unfinished = true;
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

    // pasted text can end with a newline: without it, it's a single line for the history
    while (cmd_len > 1 && cmd[cmd_len - 1] == '\n' && cmd[cmd_len - 2] != '\\') {
        cmd[--cmd_len] = '\0';
    }

    int rv = nb_write_all(STDOUT_FILENO, cmd, cmd_len) ? NB_EXIT_OK : NB_EXIT_ERROR;
    if (unfinished) { // see __ncsh_bash_read
        (void)nb_write_all(STDOUT_FILENO, "\n\x1d", 2);
    }
    if (loaded_commands[0]) { // see __ncsh_bash_read
        (void)nb_write_all(STDOUT_FILENO, "\n", 1);
        (void)nb_write_all(STDOUT_FILENO, loaded_commands, strlen(loaded_commands));
    }
    if (typed.start < typed.end) {
        (void)nb_write_all(STDOUT_FILENO, "\n\x1f", 2);
        (void)nb_write_all(STDOUT_FILENO, typed.keys + typed.start, typed.end - typed.start);
    }
    // with history expansion on, bash may rewrite lines containing !, it adds the expanded line with history add
    char* histexpand = getenv("NCSH_BASH_HISTEXPAND");
    if (!(histexpand && *histexpand && strchr(cmd, '!'))) {
        nb_history_append(cmd);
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
