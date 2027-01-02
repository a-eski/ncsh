/* Copyright ncsh (C) by Alex Eski 2027 */
/* history_join.h: commands typed over several lines as one line */

#pragma once

#include "../arena.h"

/* history_join_lines
 * A command typed over several lines as one line, without its comments. Newlines in quotes or here-documents can't be
 * joined: then the text is kept as typed and joinable is false.
 */
[[nodiscard]]
char* history_join_lines(const char* restrict text, bool* restrict joinable, Arena* restrict scratch);
