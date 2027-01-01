/* Copyright ncsh (C) by Alex Eski 2024 */
/* config.h: interact and deal with .ncshrc and other configurations for the shell */

#pragma once

#include "types.h"
#include "eskilib/eresult.h"

#define NCSH "ncsh"
#define DOT_CONFIG ".config"
#define RC_FILE "ncshrc"

#ifdef NCSH_HISTORY_TEST
#define NCSH_HISTORY_FILE ".ncsh_history_test" // hidden: tests count the files that ls prints
#else
#define NCSH_HISTORY_FILE "/ncsh_history"
#endif

enum eresult conf_init(Shell* shell);

/* conf_location_init / conf_history_file_set
 * Set only the config location (~/.config/ncsh) and history file without loading the rc file.
 * Used by ncsh-bash, which shares history and the z database with ncsh.
 */
enum eresult conf_location_init(Shell* restrict shell);
enum eresult conf_history_file_set(Shell* restrict shell);
