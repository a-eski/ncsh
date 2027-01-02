/* Copyright ncsh by Alex Eski 2024 */

#ifndef _POXIC_C_SOURCE
#define _POSIX_C_SOURCE 200809L
#endif /* ifndef _POXIC_C_SOURCE */

#include <assert.h>
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#include "eskilib/str.h"
#include "eskilib/eresult.h"
#include "interpreter/jobs.h"
#include "interpreter/exec.h"
#include "interpreter/interpreter.h"
#include "interpreter/ps1.h"
#include "interpreter/script.h"
#include "io/ac.h"
#include "io/prompt.h"
#include "io/bestline.h"
#include "io/bestout.h"
#include "io/history.h"
#include "io/history_join.h"
#include "io/line_callbacks.h"
#include "ttyio/ttyio.h"
#include "debug.h"
#include "alias.h"
#include "arena.h"
#include "conf.h"
#include "defines.h"
#include "signals.h"
#include "vars.h"
#include "env.h"
#include "noninteractive.h"
#include "options.h"
#include "startup.h"

/* Global Variables
 * Globals should be minimized as much as possible.
 * These are only used to simplify signal handling and failure cases.
 */
sig_atomic_t vm_child_pid;
volatile int sigwinch_caught;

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

static pid_t terminal_pgrp = -1; // the process group that had the terminal before the shell, given back at the end

/* init
 * Called on startup to allocate memory related to the shells lifetime.
 * Returns: false when the shell can't start (printed).
 */
[[nodiscard]]
static bool init(Shell* restrict shell, const Options* restrict options, char** restrict envp)
{
    if (!startup_arenas(shell)) {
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
    startup_shell(shell, options);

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

    shell->input.scratch = &shell->scratch;
    bestlineSetStopFlag(&shell_terminating);
    line_callbacks_init(shell);
    bestlineHistoryLoad(shell->config.history_file.value);

    startup_profiles(shell, options);
    if (!options->no_rc) {
        startup_file_run(shell, shell->config.file.value, true);
    }
    return true;
}

static void cleanup(Shell* restrict shell)
{
    if (shell->input.buffer) {
        free(shell->input.buffer);
    }
    if (shell->z_db.database_file) {
        z_exit(&shell->z_db, shell->arena);
    }
    vars_free(shell);
    env_free(shell);
    exec_free(shell);
    alias_delete();
}

static clock_t welcome_clock;
static void welcome()
{
#ifdef NCSH_START_TIME
    welcome_clock = clock();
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
    double elapsed_ms = ((double)(end - welcome_clock)) / CLOCKS_PER_SEC * 1000;
    tty_print("ncsh startup time: %.2f milliseconds\n", elapsed_ms);
#endif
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
            ac_add(Str_Get(history_text), shell->input.autocompletions_tree, &shell->arena);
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
