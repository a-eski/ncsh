/* Copyright ncsh (C) by Alex Eski 2027 */
/* startup.c: what the shell sets up and runs when it starts, see startup.h */

#define _POSIX_C_SOURCE 200809L

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include "defines.h"
#include "interpreter/exec.h"
#include "interpreter/interpreter.h"
#include "interpreter/script.h"
#include "interpreter/shopt.h"
#include "startup.h"
#include "ttyio/ttyio.h"
#include "vars.h"

bool startup_arenas(Shell* restrict shell)
{
    constexpr size_t arena_capacity = (size_t)1 << 28;   // 256 MB
    constexpr size_t scratch_capacity = (size_t)1 << 32; // 4 GB

    return arena_reserve(&shell->arena, arena_capacity) && arena_reserve(&shell->scratch, scratch_capacity);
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
    Str start = Str_Get((char*)prefix);
    Str quoted = estrquote((Str){.value = (char*)rest, .length = rest_len + 1}, scratch);
    return *estrcat(&start, &quoted, scratch);
}

void startup_file_run(Shell* restrict shell, const char* restrict path, bool rc)
{
    if (!path) {
        return;
    }
    FILE* file = fopen(path, "r");
    if (!file) {
        return;
    }
    Arena scratch = shell->scratch;
    Str_Buffer text = {.arena = &scratch};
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
        sbuf_add(&text, translated.value, translated.length - 1);
        sbuf_add(&text, "\n", 1);
    }
    fclose(file);

    Script script = script_init(Str(sbuf_str(&text).value, text.used));
    int rv;
    while (interpreter_run_next(shell, &script, 1, &rv, scratch)) {
        if (rv == EXIT_SYNTAX_ERROR) {
            tty_fprintln(stderr, "ncsh: %s: line %zu: syntax error", path, script.cmd_line);
        }
        if (rv == EXIT_SUCCESS_END || shell->exit_requested) { // exit in the file: keep the shell running
            shell->exit_requested = false;
            return;
        }
    }
    if (script.unterminated) {
        tty_fprintln(stderr, "ncsh: %s: line %zu: unexpected end of file", path, script.cmd_line);
    }
}

void startup_profiles(Shell* restrict shell, const Options* restrict options)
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
    (void)vars_unset(shell, name); // from the environment
    (void)vars_set_num(shell, name, value);
    Var* var = vars_get(shell->vars, name);
    var->attrs.integer = constant;
    var->readonly = constant;
}

void startup_shell(Shell* restrict shell, const Options* restrict options)
{
    params_init(shell, options);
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
