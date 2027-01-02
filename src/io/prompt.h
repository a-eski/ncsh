/* Copyright ncsh (C) by Alex Eski 2025 */

#pragma once

#include "../types.h"

enum Dir_Type {
    DIR_NORMAL,
    DIR_SHORT,
    DIR_NONE,
    DIR_FISH
};

typedef struct {
    bool show_user;
    enum Dir_Type dir_type;
} Prompt_Data;


void prompt_init();

/* prompt_get
 * Returns: the prompt with the user and the directory, as set. Without a value when there's no current directory.
 */
[[nodiscard]]
Str prompt_get(Input* restrict input, Arena* restrict scratch);

int prompt_dir_type_set(Str dir_type);
int prompt_show_user_set(Str show_user);
