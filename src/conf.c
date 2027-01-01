/* Copyright ncsh (C) by Alex Eski 2024 */
/* config.h: interact and deal with .ncshrc and other configurations for the shell */

#ifndef _DEFAULT_SOURCE
#define _DEFAULT_SOURCE
#endif /* ifndef _DEFAULT_SOURCE */

#ifndef _POXIC_C_SOURCE
#define _POSIX_C_SOURCE 200809L
#endif /* ifndef _POXIC_C_SOURCE */

#include <assert.h>
#include <linux/limits.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include "alias.h"
#include "arena.h"
#include "conf.h"
#include "debug.h"
#include "defines.h" // used for macro NCSH_MAX_INPUT
#include "env.h"
#include "types.h"
#include "eskilib/efile.h"
#include "eskilib/eresult.h"
#include "eskilib/str.h"
// #include "perror.h"
#include "ttyio/ttyio.h"

[[nodiscard]]
enum eresult conf_location_init(Shell* restrict shell)
{
    assert(shell); assert(shell->env);
    if (!shell) {
        return E_FAILURE_NULL_REFERENCE;
    }

    // XDG base directory spec: $XDG_CONFIG_HOME/ncsh, or $HOME/.config/ncsh when XDG_CONFIG_HOME isn't set
    Str* base = env_add_or_get(shell->env, Str_Lit(NCSH_XDG_CONFIG_HOME_VAL));
    Str dir = Str_Lit(NCSH);
    if (!base || !base->value || base->length <= 1) {
        base = env_home_get(shell->env);
        dir = Str_Lit(DOT_CONFIG "/" NCSH);
    }
    if (!base || !base->value || base->length <= 1) {
        return E_FAILURE_NULL_REFERENCE;
    }

    if (base->length + dir.length + 1 > PATH_MAX) {
        return E_FAILURE_OVERFLOW_PROTECTION;
    }

    shell->config.location = *estrjoin(base, &dir, '/', &shell->arena);

    // create the parent too (~/.config on a fresh system), mkdir only creates the last directory
    char* parent_end = strrchr(shell->config.location.value, '/');
    if (parent_end && parent_end != shell->config.location.value) {
        *parent_end = '\0';
        mkdir(shell->config.location.value, 0755);
        *parent_end = '/';
    }
    mkdir(shell->config.location.value, 0755);

    debugf("config location: %s\n", shell->config.location.value);
    return E_SUCCESS;
}

[[nodiscard]]
enum eresult conf_file_set(Shell* restrict shell)
{

    Str rc_file = Str_Lit(RC_FILE);
#if defined(NCSH_IN_PLACE)
    shell->config.file = *estrdup(&rc_file, &shell->arena);
    return E_SUCCESS;
#endif

    if (!shell->config.location.value || !shell->config.location.length) {
        shell->config.file = *estrdup(&rc_file, &shell->arena);
        return E_SUCCESS;
    }

    if (shell->config.location.length + rc_file.length > NCSH_MAX_INPUT) {
        shell->config.file.value = NULL;
        return E_FAILURE_OVERFLOW_PROTECTION;
    }

    shell->config.file = *estrjoin(&shell->config.location, &rc_file, '/', &shell->arena);

    debugf("config file %s\n", shell->config.file.value);
    return E_SUCCESS;
}

enum eresult conf_history_file_set(Shell* restrict shell)
{
#if defined(NCSH_HISTORY_TEST) || defined(NCSH_IN_PLACE)
    shell->config.history_file = *estrdup(&Str_Lit(NCSH_HISTORY_FILE), &shell->arena);
    return E_SUCCESS;
#else
    if (!shell->config.location.value || !shell->config.location.length) {
        shell->config.history_file = Str_Lit(NCSH_HISTORY_FILE);
        return E_SUCCESS;
    }

    if (shell->config.location.length + sizeof(NCSH_HISTORY_FILE) > NCSH_MAX_INPUT) {
        shell->config.history_file = Str_Empty;
        return E_FAILURE_OVERFLOW_PROTECTION;
    }

    shell->config.history_file = *estrcat(&shell->config.location, &Str_Lit(NCSH_HISTORY_FILE), &shell->arena);

    assert(shell->config.history_file.value);
    assert(shell->config.history_file.length == strlen(shell->config.history_file.value) + 1);
    debugf("history->file: %s\n", shell->config.history_file.value);
    return E_SUCCESS;
#endif /* ifdef NCSH_HISTORY_TEST */
}

/* conf_path_add
 * The function which handles config items which add values to PATH.
 */
#define PATH "PATH"
#define PATH_ADD "PATH+="
void conf_path_add(Str* path, char* restrict val, int len, Arena* restrict arena)
{
    assert(val && *val); assert(len > 0); assert(path->value);
    if (len <= 0 || !path->length) {
        return;
    }

    assert(!val[len - 1]);
    debugf("adding to add %s to path\n", val);

    Str new_path = {.length = path->length + (size_t)len};
    new_path.value = arena_realloc(arena, new_path.length, char, path->value, path->length);
    memcpy(new_path.value, path->value, path->length - 1);
    new_path.value[path->length - 1] = ':';
    memcpy(new_path.value + path->length, val, (size_t)len);
    path->value = new_path.value;
    path->length = new_path.length;
    debugf("Got new path to set %s\n", new_path.value);
}

/* conf_process
 * Iterate through the .ncshrc config file and perform any actions needed.
 */
#define PATH_ADD "PATH+="
#define ALIAS_ADD "ALIAS "
void conf_process(FILE* restrict file, Shell* shell)
{
    int buffer_length;
    char buffer[NCSH_MAX_INPUT] = {0};
    bool update_path = false;
    Str path_key = Str_Lit(NCSH_PATH_VAL);
    Str* path = env_add_or_get(shell->env, path_key);

    while ((buffer_length = efgets(buffer, sizeof(buffer), file)) != EOF) {
        // efgets returns the number of bytes read: it counts the newline but not the null terminator, so it only
        // matches the string length plus the null terminator when the line ends with a newline. use the real length.
        int read_length = buffer_length;
        size_t line_length = strlen(buffer);
        if (line_length && buffer[line_length - 1] == '\r') { // ncshrc saved with CRLF line endings
            buffer[--line_length] = '\0';
        }
        buffer_length = (int)line_length + 1;

        // Add to path (6 because PATH+=)
        // > 7: at least one character after PATH+= or ALIAS
        if (buffer_length > 7 && !memcmp(buffer, PATH_ADD, sizeof(PATH_ADD) - 1)) {
            conf_path_add(path, buffer + 6, buffer_length - 6, &shell->arena);
            update_path = true;
        }
        // Aliasing (6 because 'ALIAS aliased=alias')
        else if (buffer_length > 7 && !memcmp(buffer, ALIAS_ADD, sizeof(ALIAS_ADD) - 1)) {
            alias_add(Str(buffer + 6, (size_t)(buffer_length - 6)), &shell->arena);
        }

        memset(buffer, '\0', (size_t)read_length);
    }

    if (path->length && update_path) {
        setenv(PATH, path->value, true);
    }
}

/* conf_file_load
 * Loads the .ncshrc file and processes it by calling conf_process if file could be loaded.
 * Returns: enum eresult, E_SUCCESS if config file loaded or user doesn't want one.
 */
[[nodiscard]]
enum eresult conf_file_load(Shell* restrict shell)
{
    FILE* file = fopen(shell->config.file.value, "r");
    if (!file || ferror(file) || feof(file)) {
        /*tty_print("ncsh: would you like to create a config file '%s'? [Y/n]: ", shell->config.file.value);

        char character;
        if (!read(STDIN_FILENO, &character, 1)) {
            shell_perror(NCSH_ERROR_STDIN);
            return E_FAILURE;
        }

        if (character != 'y' && character != 'Y') {
            if (file) {
                fclose(file);
            }
            return E_SUCCESS;
        }*/

        file = fopen(shell->config.file.value, "w");
        if (!file || ferror(file) || feof(file)) {
            // shell_perror("ncsh: Could not load or create config file");
            if (file) {
                fclose(file);
            }
            return E_FAILURE_FILE_OP;
        }
        // tty_send(&tcaps.newline);
        // tty_puts("ncsh: Created " RC_FILE " config file.");
        fclose(file);
        return E_SUCCESS;
    }

    // the rc file is a script: main.c runs it once the shell is set up (rc_run)
    fclose(file);
    return E_SUCCESS;
}

/* conf_init
 * Allocate memory via the arena bump allocator to store information related to configuration/rc file.
 * Lives for lifetime of the shell.
 * Returns: enum eresult, E_SUCCESS is successful
 */
[[nodiscard]]
enum eresult conf_init(Shell* restrict shell)
{
    assert(shell); assert(shell->arena.start);

    enum eresult result;
    if ((result = conf_location_init(shell)) != E_SUCCESS) {
        debug("failed loading config location");
        return result;
    }

    if ((result = conf_file_set(shell)) != E_SUCCESS) {
        debug("failed setting config file");
        return result;
    }

    if ((result = conf_history_file_set(shell)) != E_SUCCESS) {
        debug("failed setting config file");
        return result;
    }

    if ((result = conf_file_load(shell)) != E_SUCCESS) {
        debug("failed loading config file");
        return result;
    }

    return E_SUCCESS;
}
