/* Copyright ncsh (C) by Alex Eski 2027 */
/* line_callbacks.c: what the line editor asks the shell: completions, hints, and history changes, see its .h */

#define _POSIX_C_SOURCE 200809L

#include <assert.h>
#include <string.h>

#include "../alias.h"
#include "../interpreter/builtins.h"
#include "../interpreter/exec.h"
#include "../ttyio/ttyio.h"
#include "../vars.h"
#include "ac.h"
#include "bestline.h"
#include "complete.h"
#include "history.h"
#include "line_callbacks.h"

extern char** environ;

static Shell* shell_; // for tab completion

static void complete_name(char* name, Str start, Candidates* restrict c, Arena* restrict a)
{
    if (!strncmp(name, start.value, start.length - 1)) {
        complete_candidate_add(c, (Candidate){.value = Str_Get(name)}, a);
    }
}

static void complete_commands(Str start, Candidates* restrict c, Arena* restrict a)
{
    const char* name;
    for (size_t i = 0; (name = exec_name(shell_, i)); ++i) {
        complete_name((char*)name, start, c, a);
    }
    for (size_t i = 0; (name = builtins_name(i)); ++i) {
        if (builtins_is(Str_Get((char*)name))) { // not disabled
            complete_name((char*)name, start, c, a);
        }
    }
    for (size_t i = 0; (name = alias_name(i)); ++i) {
        complete_name((char*)name, start, c, a);
    }
}

static void complete_variable_names(Str start, Candidates* restrict c, Arena* restrict a)
{
    for (size_t i = 0; i < shell_->vars->table.count; ++i) {
        if (vars_at(shell_->vars, i)->type != V_EMPTY) {
            complete_name(shell_->vars->table.keys[i].value, start, c, a);
        }
    }
    for (char** env = environ; *env; ++env) {
        size_t len = strcspn(*env, "=");
        if (len >= start.length - 1 && (*env)[len] && !strncmp(*env, start.value, start.length - 1)) {
            complete_candidate_add(c, (Candidate){.value = estrndup(*env, len, a)}, a);
        }
    }
}

/* tab: complete a command, a variable or a path */
static void completion(const char* buf, int pos, bestlineCompletions* lc)
{
    if (!buf || pos < 0) {
        return;
    }

    static const char* const dir_commands[] = {"cd", "z", "rmdir", NULL};
    static const Completion_Source source = {
        .commands = complete_commands, .variables = complete_variable_names, .dir_commands = dir_commands};
    complete_line(buf, (size_t)pos, &source, lc, *shell_->input.scratch);
}

static char* hints(const char* buf, const char** ansi1, const char** ansi2)
{
    if (!buf || !*buf) {
        return NULL;
    }

    if (!ac_first(buf, shell_->input.current_autocompletion, shell_->input.autocompletions_tree)) {
        return NULL;
    }

    // "\033[2m"
    *ansi1 = "\033[35m"; /* magenta foreground */
    *ansi2 = "\033[39m"; /* reset foreground */
    return shell_->input.current_autocompletion;
}

/* Load the history file again after lines were removed from it. It has all commands of this session. */
static void history_reload()
{
    bestlineHistoryFree(); // loading an empty file doesn't
    // removed lines aren't suggested, and the others are added again
    shell_->input.autocompletions_tree = ac_alloc(&shell_->arena);
    bestlineHistoryLoad(shell_->config.history_file.value);
}

static void history_clean()
{
    tty_print("ncsh history: starting to clean history with %u entries.\n", bestlineHistoryCount());
    if (!history_file_clean(shell_->config.history_file.value, NULL, NULL)) {
        tty_perror("ncsh history: could not clean the history file");
        return;
    }
    history_reload();
    tty_print("ncsh history: finished cleaning history, history now has %u entries.\n", bestlineHistoryCount());
}

static void history_remove(const char* rm)
{
    assert(rm);
    bool found;
    if (!history_file_clean(shell_->config.history_file.value, rm, &found)) {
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

static void history_add(const char* command)
{
    history_file_append(shell_->config.history_file.value, command);
}

/* hooks into bestline history loading to populate trie used for autocompletions */
static void ac_add_when_history_expanded(const char* in, int n)
{
    assert(n > 0);
    ac_add(Str((char*)in, (size_t)n), shell_->input.autocompletions_tree, &shell_->arena);
}

void line_callbacks_init(Shell* restrict shell)
{
    assert(shell); assert(shell->input.autocompletions_tree); assert(shell->input.scratch);

    shell_ = shell;
    bestlineSetHintsCallback(hints);
    bestlineSetCompletionCallback(completion);
    bestlineSetOnHistoryLoadedCallback(ac_add_when_history_expanded);
    bestlineSetOnHistoryCleanCallback(history_clean);
    bestlineSetOnHistoryRemoveCallback(history_remove);
    bestlineSetOnHistoryAddCallback(history_add);
}
