/* Copyright ncsh (C) by Alex Eski 2027 */
/* line_callbacks.h: what the line editor asks the shell: completions, hints, and changes to the history */

#pragma once

#include "../types.h"

/* line_callbacks_init
 * Give the line editor what it asks the shell for. Before the history is loaded: suggestions come from its lines.
 */
void line_callbacks_init(Shell* restrict shell);
