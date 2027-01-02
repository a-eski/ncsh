/* Copyright ncsh (C) by Alex Eski 2025 */

#include <assert.h>
#include <linux/limits.h>
#include <stddef.h>
#include <unistd.h>

#include "../defines.h" // used for macros
#include "prompt.h"

static Prompt_Data prompt_data;

/* prompt_short_directory
 * The end of cwd: the last 2 directories when there are more (/alex/dir for /home/alex/dir), otherwise the last one.
 */
[[nodiscard]]
static char* prompt_short_directory(char* restrict cwd)
{
    char* last = strrchr(cwd, '/');
    if (!last || last == cwd) {
        return cwd;
    }
    char* before = last - 1;
    while (before > cwd && *before != '/') {
        --before;
    }
    return before == cwd ? last : before;
}

/* prompt_fish_directory_add
 * Add cwd with only the first character of each directory but the last one: /h/a/dir for /home/alex/dir.
 */
static void prompt_fish_directory_add(char* restrict cwd, Str_Builder* restrict sb, Arena* restrict scratch)
{
    size_t n = strlen(cwd) + 1;
    size_t recent_slash = 0;
    size_t last_slash = 0;
    for (size_t i = n - 1; i > 0; --i) {
        if (cwd[i] == '/') {
            last_slash = i;
            break;
        }
    }
    for (size_t i = 0; i < n; ++i) {
        if (cwd[i] == '/') {
            recent_slash = i;
            continue;
        }
        if (i == recent_slash + 1) {
            if (recent_slash == last_slash) {
                sb_add(&Str_Lit("/"), sb, scratch);
                sb_add(&Str_Get(cwd + i), sb, scratch);
                break;
            }
            char* tmp = arena_malloc(scratch, 3, char);
            tmp[0] = '/';
            tmp[1] = cwd[i];
            tmp[2] = 0;
            sb_add(&Str(tmp, 3), sb, scratch);
        }
    }
}

Str prompt_get(Input* restrict input, Arena* restrict scratch)
{
    assert(input); assert(scratch);

    bool show_directory = prompt_data.dir_type != DIR_NONE;
    char cwd[PATH_MAX];
    if (show_directory && !getcwd(cwd, sizeof(cwd))) {
        return Str_Empty;
    }

    Str_Builder* sb = sb_new(scratch);
    if (prompt_data.show_user) {
        sb_add(&Str_Lit("\033[38;5;147m"), sb, scratch);
        sb_add(input->user, sb, scratch);
    }
    if (show_directory) {
        sb_add(prompt_data.show_user ? &Str_Lit(" \033[92m") : &Str_Lit("\033[92m"), sb, scratch);
        switch (prompt_data.dir_type) {
        case DIR_SHORT: sb_add(&Str_Get(prompt_short_directory(cwd)), sb, scratch); break;
        case DIR_FISH: prompt_fish_directory_add(cwd, sb, scratch); break;
        default: sb_add(&Str_Get(cwd), sb, scratch); break; // DIR_NORMAL
        }
    }
    if (prompt_data.show_user || show_directory) {
        sb_add(&Str_Lit("\033[0m"), sb, scratch);
    }
    sb_add(&Str_Lit(NCSH_PROMPT_ENDING_STRING), sb, scratch);
    return *sb_to_str(sb, scratch);
}

int prompt_dir_type_set(Str dir_type)
{
    if (estrcmp(Str_Lit("short"), dir_type)) {
        prompt_data.dir_type = DIR_SHORT;
        return EXIT_SUCCESS;
    }

    if (estrcmp(Str_Lit("normal"), dir_type)) {
        prompt_data.dir_type = DIR_NORMAL;
        return EXIT_SUCCESS;
    }

    if (estrcmp(Str_Lit("none"), dir_type)) {
        prompt_data.dir_type = DIR_NONE;
        return EXIT_SUCCESS;
    }

    if (estrcmp(Str_Lit("fish"), dir_type)) {
        prompt_data.dir_type = DIR_FISH;
        return EXIT_SUCCESS;
    }

    return EXIT_FAILURE_CONTINUE;
}

int prompt_show_user_set(Str show_user)
{
    if (estrcmp(Str_Lit("true"), show_user)) {
        prompt_data.show_user = true;
        return EXIT_SUCCESS;
    }

    if (estrcmp(Str_Lit("false"), show_user)) {
        prompt_data.show_user = false;
        return EXIT_SUCCESS;
    }
    return EXIT_FAILURE_CONTINUE;
}

void prompt_init()
{
    bool show_user;
#if NCSH_PROMPT_SHOW_USER == NCSH_SHOW_USER_NORMAL
    show_user = true;
#elif NCSH_PROMPT_SHOW_USER == NCSH_SHOW_USER_NONE
    show_user = false;
#else
    show_user = true;
#endif /* if NCSH_PROMPT_SHOW_USER == NCSH_SHOW_USER_NORMAL */

    enum Dir_Type dir_type;
#if NCSH_PROMPT_DIRECTORY == NCSH_DIRECTORY_NORMAL
    dir_type = DIR_NORMAL;
#elif NCSH_PROMPT_DIRECTORY == NCSH_DIRECTORY_SHORT
    dir_type = DIR_SHORT;
#elif NCSH_PROMPT_DIRECTORY == NCSH_DIRECTORY_NONE
    dir_type = DIR_NONE;
#elif NCSH_PROMPT_DIRECTORY == NCSH_DIRECTORY_FISH
    dir_type = DIR_FISH;
#else
    dir_type = DIR_NORMAL;
#endif /* if NCSH_PROMPT_DIRECTORY == NCSH_PROMPT_DIRECTORY */

    prompt_data.show_user = show_user;
    prompt_data.dir_type = dir_type;
}
