/* Copyright ncsh (C) by Alex Eski 2025 */
/* expand.h: expand a command's words before the VM runs it */

#pragma once

#include "parse.h"
#include "vm_types.h"

/* expand_variable
 * Value of the variable at cmds->strs[i] (a bare name like i in for ((i = 0; i < 3; i++))), NULL when it isn't set.
 * The ++ and -- of C style for loops are applied here.
 */
Str* expand_variable(Commands* cmds, size_t i, Vars* restrict vars, Arena* restrict scratch);

/* expand
 * Expand the words of vm->cmds (word.h). The parsed commands aren't changed, vm->cmds is set to an expanded copy, so
 * commands in loops are expanded again every time they run. Leading NAME=value assignments stay at the start of the
 * copy as three commands each: NAME, =, and the expanded value.
 * Returns: false when expansion failed (the error was printed), the command shouldn't run.
 */
[[nodiscard]]
bool expand(Vm_Data* restrict vm, Arena* restrict scratch);

/* expand_assignments_count
 * Number of NAME=value assignments at the start of cmds.
 */
[[nodiscard]]
size_t expand_assignments_count(Commands* restrict cmds);

/* expand_assign
 * Set the variables of the first count assignments of cmds.
 */
void expand_assign(Commands* restrict cmds, size_t count, Shell* restrict shell);
