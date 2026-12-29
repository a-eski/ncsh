/* Copyright ncsh by Alex Eski 2024 */

#ifndef _POXIC_C_SOURCE
#define _POSIX_C_SOURCE 200809L
#endif /* ifndef _POXIC_C_SOURCE */

#include <assert.h>
#include <errno.h>
#include <fcntl.h>
#include <setjmp.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#include "eskilib/str.h"
#include "eskilib/eresult.h"
#include "interpreter/exec.h"
#include "interpreter/interpreter.h"
#include "interpreter/script.h"
#include "io/ac.h"
#include "io/prompt.h"
#include "io/bestline.h"
#include "io/bestout.h"
#include "io/hashset.h"
#include "ttyio/ttyio.h"
#include "debug.h"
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
jmp_buf env_jmp_buf;
sig_atomic_t vm_child_pid;
volatile int sigwinch_caught;

Input* input_;
Arena* arena_;
Config* conf_;

/* arena_init
 * Initialize arenas used for the lifteim of the shell.
 * A permanent arena and a scratch arena are allocated.
 * Returns: pointer to start of the memory block allocated.
 */
[[nodiscard]]
static char* arena_init(Shell* restrict shell)
{
    constexpr int arena_capacity = 1 << 24;
    // the VM resets half of scratch for every command (loops), the other half holds the parsed line.
    // Untouched pages of the block aren't backed by memory, the size only limits large expansions like $(seq 100000).
    constexpr int scratch_capacity = 1 << 24;
    constexpr int total_capacity = arena_capacity + scratch_capacity;

    char* memory = malloc(total_capacity);
    if (!memory) {
        return NULL;
    }

    shell->arena = (Arena){.start = memory, .end = memory + (arena_capacity)};
    char* scratch_memory_start = memory + arena_capacity; // was + 1: the end was a byte past the block
    shell->scratch =
        (Arena){.start = scratch_memory_start, .end = scratch_memory_start + (scratch_capacity)};

    return memory;
}

void completion(const char *buf, int pos, bestlineCompletions *lc)
{
    if (pos <= 0 || !buf) {
        return;
    }

    uint8_t ac_matches_count =
        ac_first((char*)buf, input_->current_autocompletion, input_->autocompletions_tree, *input_->scratch);

    if (!ac_matches_count) {
        if (input_->current_autocompletion[0] == '\0') {
            return;
        }
        input_->current_autocompletion[0] = '\0';
        input_->current_autocompletion_len = 0;
        return;
    }

    if (input_->current_autocompletion) {
        Str* completion = estrcat(&Str((char*)buf, (size_t)(pos + 1)), &Str_Get(input_->current_autocompletion), input_->scratch);
        bestlineAddCompletion(lc, completion->value);
    }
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

void history_clean(char** history, unsigned count)
{
    if (!history || !count)
        return;

    tty_print("ncsh history: starting to clean history with %u entries.\n", count);

    bestlineHistorySave(conf_->history_file.value);

    Hashset hset = {0};
    hashset_malloc(0, input_->scratch, &hset);

    FILE* file = fopen(conf_->history_file.value, "w");
    if (!file) {
        tty_perror("ncsh: Could not open .ncsh_history file to clean history");
        return;
    }

    for (size_t i = 0; i < count; ++i) {
        if (!history[i] || !*history[i]) {
            continue;
        }

        Str entry = Str_Get(history[i]);
        if (!hashset_exists(entry.value, &hset)) {
            hashset_set(entry, input_->scratch, &hset);

            if (!fputs(entry.value, file)) {
                tty_perror("ncsh history: Error writing to file");
                fclose(file);
                return;
            }
            if (!fputc('\n', file)) {
                tty_perror("ncsh history: Error writing to file");
                fclose(file);
                return;
            }
        }
    }

    fclose(file);

    bestlineHistoryLoad(conf_->history_file.value);
    tty_print("ncsh history: finished cleaning history, history now has %u entries.\n", bestlineHistoryCount());
}

// clean history first so there is just 1 entry to remove after (if the entry is found).
void history_remove(const char* rm, int n, char** history, unsigned count)
{
    assert(rm); assert(n); assert(history); assert(count);

    Str s = *estrdup(&Str((char*)rm, (size_t)n), arena_);

    history_clean(history, count);

    char **h = bestlineHistory(); // get the reloaded history
    for (size_t i = 0; i < bestlineHistoryCount(); ++i) {
        if (estrcmp(Str_Get(h[i]), s)) {
            free(h[i]);
            h[i] = NULL;
            if (i + 1 == count || !count) {
                return;
            }

            for (size_t j = i; j < count - 1; ++j) {
                h[i] = h[i + 1];
            }
            bestlineHistoryCountDecrement();
            tty_print("ncsh history: removed entry: %s\n", s.value);
            return;
        }
    }

    tty_print("ncsh history: entry to remove '%s' was not found\n", s.value);
}

/* hooks into bestline history loading to populate trie used for autocompletions */
void ac_add_when_history_expanded(const char *in, int n) {
    assert(n > 0);
    ac_add((char *)in, (size_t)n, input_->autocompletions_tree, arena_);
}

/* init
 * Called on startup to allocate memory related to the shells lifetime.
 * Returns: exit result, EXIT_SUCCESS or EXIT_FAILURE
 */
/* history_join_lines
 * A command typed over several lines as one line: a newline becomes "; ", or a space after a word or operator that
 * takes a command next (then, do, {, |, && ...). Newlines in quotes or here-documents can't be joined: then the text
 * is kept as typed and joinable is false.
 */
[[nodiscard]]
static char* history_join_lines(const char* restrict text, bool* restrict joinable, Arena* restrict scratch)
{
    size_t len = strlen(text);
    char* out = arena_malloc(scratch, len * 2 + 1, char);
    size_t n = 0;
    char quote = 0;
    *joinable = !strstr(text, "<<");
    for (size_t i = 0; i < len && *joinable; ++i) {
        char c = text[i];
        if (quote) {
            if (c == '\n') {
                *joinable = false;
            }
            if (c == '\\' && quote != '\'' && i + 1 < len) {
                out[n++] = c;
                c = text[++i];
            }
            else if (c == quote) {
                quote = 0;
            }
            out[n++] = c;
            continue;
        }
        if (c == '\'' || c == '"' || c == '`') {
            quote = c;
            out[n++] = c;
            continue;
        }
        if (c == '\\' && i + 1 < len) {
            out[n++] = c;
            out[n++] = text[++i];
            continue;
        }
        if (c != '\n') {
            out[n++] = c;
            continue;
        }
        while (n && (out[n - 1] == ' ' || out[n - 1] == '\t')) {
            --n;
        }
        if (!n) {
            continue;
        }
        size_t w = n;
        while (w && out[w - 1] != ' ' && out[w - 1] != '\t' && out[w - 1] != ';') {
            --w;
        }
        const char* last = out + w;
        size_t last_len = n - w;
        static const char* continues[] = {"then", "do", "else", "elif", "{", "(", "|", "&&", "||", ";", "&", "in"};
        bool space = false;
        for (size_t k = 0; k < sizeof(continues) / sizeof(continues[0]); ++k) {
            size_t klen = strlen(continues[k]);
            if ((last_len == klen && !memcmp(last, continues[k], klen)) ||
                (klen <= 2 && strchr("|&;({", continues[k][0]) && n && out[n - 1] == continues[k][klen - 1] &&
                 klen == 1)) {
                space = true;
            }
        }
        if (n >= 2 && (!memcmp(out + n - 2, "&&", 2) || !memcmp(out + n - 2, "||", 2))) {
            space = true;
        }
        if (space) {
            out[n++] = ' ';
        }
        else {
            out[n++] = ';';
            out[n++] = ' ';
        }
        while (i + 1 < len && (text[i + 1] == ' ' || text[i + 1] == '\t')) { // the next line's indentation
            ++i;
        }
    }
    if (!*joinable) {
        return (char*)text;
    }
    while (n && (out[n - 1] == ' ' || out[n - 1] == ';')) {
        --n;
    }
    out[n] = 0;
    return out;
}

/* rc_translate_line
 * Lines in the older ncshrc format become shell commands: PATH+=DIR adds DIR to PATH, ALIAS NAME=VALUE defines an
 * alias. Returns: the line to run (allocated in scratch), or the line itself.
 */
[[nodiscard]]
static Str rc_translate_line(const char* restrict line, size_t len, Arena* restrict scratch)
{
    const char* prefix = NULL;
    const char* rest = NULL;
    size_t rest_len = 0;
    if (len > 6 && !memcmp(line, "PATH+=", 6)) {
        prefix = "PATH=\"$PATH\":";
        rest = line + 6;
        rest_len = len - 6;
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

/* rc_run
 * Run the rc file (ncshrc) as a script in the interactive shell: alias, export, set, functions ...
 * Lines in the older format (PATH+=, ALIAS) still work.
 */
static void rc_run(Shell* restrict shell)
{
    if (!shell->config.file.value) {
        return;
    }
    FILE* file = fopen(shell->config.file.value, "r");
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
        Str translated = rc_translate_line(line, line_len, &scratch);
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
            tty_fprintln(stderr, "ncsh: %s: line %zu: unexpected end of file", shell->config.file.value,
                         script.cmd_line);
            break;
        }
        shell->input.buffer = cmd.value;
        shell->input.pos = cmd.length;
        shell->line_base = script.cmd_line;
        int rv = interpreter_run(shell, cmd_scratch);
        if (rv == EXIT_SYNTAX_ERROR) {
            tty_fprintln(stderr, "ncsh: %s: line %zu: syntax error", shell->config.file.value, script.cmd_line);
        }
        if (rv == EXIT_SUCCESS_END || shell->exit_requested) { // exit in the rc file: keep the shell running
            shell->exit_requested = false;
            break;
        }
    }
    shell->input.buffer = NULL;
    shell->input.pos = 0;
    shell->line_base = 0;
}

[[nodiscard]]
static char* init(Shell* restrict shell, char** restrict envp)
{
    char* memory = arena_init(shell);
    if (!memory) {
        tty_color_set(TTYIO_RED_ERROR);
        bestlineWriteStr(STDERR_FILENO, Str_Lit("ncsh: could not start up, not enough memory available.\n"));
        tty_color_reset();
        return NULL;
    }

    shell->interactive = true;
    shell->pid = getpid();
    shell->start_time = (long)time(NULL);
    shell->name = Str_Lit("ncsh");
    env_new(shell, envp, &shell->arena);
    vars_new(shell);

    if (conf_init(shell) != E_SUCCESS) {
        return NULL;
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
        return NULL;
    }

    if ((shell->pgid = signal_init()) < 0) {
        bestlineWriteStr(STDERR_FILENO, Str_Lit("ncsh: fatal error while initializing signal handlers\n"));
        return NULL;
    }

    input_ = &shell->input;
    input_->scratch = &shell->scratch;
    arena_ = &shell->arena;
    conf_ = &shell->config;
    bestlineSetHintsCallback(hints);
    bestlineSetCompletionCallback(completion);
    bestlineSetOnHistoryLoadedCallback(ac_add_when_history_expanded);
    bestlineHistoryLoad(shell->config.history_file.value);
    bestlineSetOnHistoryCleanCallback(history_clean);
    bestlineSetOnHistoryRemoveCallback(history_remove);

    rc_run(shell);
    shell->arena = *arena_;

    return memory;
}

static void cleanup(char* restrict shell_memory, Shell* restrict shell)
{
    // don't bother cleaning up if no shell memory allocated
    if (!shell_memory) {
        return;
    }
    if (shell->config.history_file.value) {
        bestlineHistorySave(shell->config.history_file.value);
    }
    if (shell->input.buffer) {
        free(shell->input.buffer);
    }
    if (shell->z_db.database_file) {
        z_exit(&shell->z_db);
    }
    free(shell_memory);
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
    fputs("usage: ncsh                      start an interactive shell (when stdin is a terminal)\n"
          "       ncsh -c COMMANDS [NAME]   run COMMANDS\n"
          "       ncsh FILE [ARGS...]       run the script FILE\n"
          "       ncsh < FILE               run the script read from stdin\n"
          "       ncsh --version | --help\n",
          out);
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

/* noninteractive_run
 * Run a script command by command, like the interactive loop but reading from source.
 * A syntax error stops the script, like other shells.
 * Returns: exit status, the status of the last command or of exit.
 */
[[nodiscard]]
static int noninteractive_run(Script* restrict script, const char* restrict name, Shell* restrict shell)
{

    // builtins longjmp here on unrecoverable write failures
    if (setjmp(env_jmp_buf)) {
        return EXIT_FAILURE;
    }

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
        if (rv == EXIT_SYNTAX_ERROR) {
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

/* noninteractive
 * Runs when ncsh is started with arguments or when stdin is not a terminal:
 *   ncsh -c 'commands', ncsh script.sh, scripts with #!/bin/ncsh, or ncsh < script.sh.
 * No job control, history, z, or rc file, like other shells running a script.
 * Returns: exit status (0-255)
 */
[[nodiscard]]
static int noninteractive_start(int argc, char** restrict argv, char** restrict envp)
{
    assert(argv);

    debug("ncsh running in noninteractive mode.");
    debug_argsv(argc, argv);

    // options
    const char* command = NULL;
    const char* file = NULL;
    int i = 1;
    while (i < argc && argv[i][0] == '-' && argv[i][1]) {
        if (!strcmp(argv[i], "--")) {
            ++i;
            break;
        }
        else if (!strcmp(argv[i], "-c")) {
            if (i + 1 >= argc) {
                fputs("ncsh: -c: option requires an argument\n", stderr);
                noninteractive_usage(stderr);
                return 2;
            }
            command = argv[i + 1];
            i += 2;
            break; // the rest are NAME and arguments
        }
        else if (!strcmp(argv[i], "--version")) {
            puts(NCSH " version: " NCSH_VERSION);
            return EXIT_SUCCESS;
        }
        else if (!strcmp(argv[i], "--help") || !strcmp(argv[i], "-h")) {
            noninteractive_usage(stdout);
            return EXIT_SUCCESS;
        }
        else {
            fprintf(stderr, "ncsh: %s: invalid option\n", argv[i]);
            noninteractive_usage(stderr);
            return 2;
        }
    }
    if (!command && i < argc && strcmp(argv[i], "-")) {
        file = argv[i];
    }

    // $0 and the positional parameters: ncsh -c CMD NAME ARGS..., ncsh FILE ARGS..., ncsh - ARGS...
    const char* param_name = argv[0];
    int params_start = i;
    if (command) {
        if (i < argc) {
            param_name = argv[i];
            params_start = i + 1;
        }
    }
    else if (i < argc) {
        if (file) {
            param_name = file;
        }
        params_start = i + 1;
    }

    // the script
    const char* name = command ? "-c" : file ? file : "stdin";
    char* buffer = NULL;
    Script script;
    char invocation = 0;
    if (command) {
        script = script_init((Str){.value = (char*)command, .length = strlen(command)});
        invocation = 'c';
    }
    else if (file) {
        int fd = open(file, O_RDONLY | O_CLOEXEC);
        if (fd < 0) {
            int open_errno = errno;
            tty_fprintln(stderr, "ncsh: %s: %s", file, strerror(open_errno));
            return open_errno == ENOENT ? 127 : 126;
        }
        size_t len = 0;
        buffer = noninteractive_read_all(fd, &len);
        int read_errno = errno;
        close(fd);
        if (!buffer) {
            tty_fprintln(stderr, "ncsh: %s: %s", name, strerror(read_errno));
            return 126;
        }
        script = script_init((Str){.value = buffer, .length = len});
    }
    else {
        // stdin is read as the script runs: commands in it can read the lines after them (read, cat)
        script = script_init_fd(STDIN_FILENO);
        invocation = 's';
    }

    Shell shell = {0};
    char* memory = arena_init(&shell);
    if (!memory) {
        bestlineWriteStr(STDERR_FILENO, Str_Lit("ncsh: could not start up, not enough memory available.\n"));
        free(buffer);
        return EXIT_FAILURE;
    }

    shell.interactive = false;
    shell.invocation = invocation;
    // signals the shell was started with ignored stay ignored, and trap shows them, like bash (CI runners start
    // processes with SIGPIPE ignored)
    for (int sig = 1; sig < 64; ++sig) {
        struct sigaction current;
        if (sig != SIGKILL && sig != SIGSTOP && !sigaction(sig, NULL, &current) && current.sa_handler == SIG_IGN) {
            shell.traps[sig] = Str_Lit("");
            shell.trap_locked |= (uint64_t)1 << sig;
        }
    }
    env_new(&shell, envp, &shell.arena);
    vars_new(&shell);
    shell.pid = getpid();
    shell.start_time = (long)time(NULL);
    shell.name = Str_Get((char*)param_name);
    if (params_start < argc) {
        shell.params_count = (size_t)(argc - params_start);
        shell.params = arena_malloc(&shell.arena, shell.params_count, Str);
        for (size_t p = 0; p < shell.params_count; ++p) {
            shell.params[p] = Str_Get(argv[params_start + (int)p]);
        }
    }

    int rv = noninteractive_run(&script, name, &shell);

    script_free(&script);
    free(memory);
    free(buffer);
    return rv;
}

[[nodiscard]]
static int noninteractive(int argc, char** restrict argv, char** restrict envp)
{
    tty_init_caps(); // tty_fprintln and the other output functions use the terminal capabilities
    int rv = noninteractive_start(argc, argv, envp);
    tty_deinit_caps();
    return rv;
}

/* main
 * Handles initialization, exit, and the main loop of the shell.
 * Handles whether running interactively or noninteractive.
 *
 * Interactive mode several lifetimes. Examples:
 * 1. The lifetime of the shell, managed through the arena. See init and exit.
 * 2. The lifetime of the main loop of the shell, managed through the scratch arena.
 * 3. different modules like the interpreter have their own lifetime via the scratch arena.
 */
[[nodiscard]]
int main(int argc, char** argv, char** envp)
{
    int rv = EXIT_SUCCESS;
    if (argc > 1 || !isatty(STDIN_FILENO)) {
        rv = noninteractive(argc, argv, envp);
        return rv;
    }

    tty_init_caps();
    welcome();

    Shell shell = {0};
    char* memory = init(&shell, envp);
    if (!memory) {
        return EXIT_FAILURE;
    }

    if (setjmp(env_jmp_buf)) {
        goto exit;
    }

    startup_time();

    Str prompt;
    while ((prompt = prompt_get(&shell.input, &shell.scratch)).value) {
        shell.input.buffer = bestline(prompt.value);
        if (!shell.input.buffer) {
            // Check if bestline returned NULL due to interrupt (Ctrl+C)
            if (errno == EINTR) {
                errno = 0;
                continue;  // Continue to next iteration with fresh prompt
            }
            break;  // EOF or other error, exit loop
        }

        shell.input.pos = strlen(shell.input.buffer) + 1;

        int command_result = interpreter_run(&shell, shell.scratch);
        while (command_result == EXIT_INCOMPLETE) { // if without fi, an open quote ...: read more lines
            char* more = bestline("> ");
            if (!more) { // Ctrl-D or Ctrl-C: the command is dropped
                if (errno != EINTR) {
                    tty_fprintln(stderr, "ncsh: syntax error: unexpected end of file");
                    shell.status = 2;
                }
                errno = 0;
                command_result = EXIT_SYNTAX_ERROR;
                break;
            }
            size_t len = strlen(shell.input.buffer);
            size_t more_len = strlen(more);
            char* joined = malloc(len + more_len + 2);
            if (!joined) {
                free(more);
                command_result = EXIT_FAILURE;
                break;
            }
            memcpy(joined, shell.input.buffer, len);
            joined[len] = '\n';
            memcpy(joined + len + 1, more, more_len + 1);
            free(more);
            free(shell.input.buffer);
            shell.input.buffer = joined;
            shell.input.pos = len + more_len + 2;
            command_result = interpreter_run(&shell, shell.scratch);
        }
        if (command_result == EXIT_FAILURE) {
            rv = EXIT_FAILURE;
            break;
        }
        else if (command_result == EXIT_SUCCESS_END) { // exit builtin: exit with its status
            rv = shell.status;
            break;
        }

        // a command typed over several lines goes in the history as one line, like bash: the line editor shows one
        // line, and history entries and ghost text with newlines in them confuse it
        char* history_text = shell.input.buffer;
        bool joinable = true;
        if (strchr(history_text, '\n')) {
            history_text = history_join_lines(history_text, &joinable, &shell.scratch);
        }
        bestlineHistoryAdd(history_text);
        if (joinable) {
            ac_add(history_text, strlen(history_text) + 1, shell.input.autocompletions_tree, &shell.arena);
        }
        shell.input.pos = 0;
        free(shell.input.buffer);
    }

exit:
    exec_exit_trap(&shell, shell.scratch);
    if (shell.exit_requested) {
        rv = shell.status;
    }
    tty_puts("exit");
    cleanup(memory, &shell);
    tty_deinit_caps();
    return rv;
}
