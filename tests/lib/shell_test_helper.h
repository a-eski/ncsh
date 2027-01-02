#include "../../src/arena.h"
#include "../../src/env.h"
#include "../../src/vars.h"
#include "../../src/types.h"

static inline void shell_init(Shell* restrict shell, Arena* scratch, char** envp)
{
    // the caller's arena starts with the scratch memory, what the shell keeps is in the other half
    char* middle = scratch->start + (scratch->end - scratch->start) / 2;
    shell->scratch = (Arena){.start = scratch->start, .end = middle};
    shell->arena = (Arena){.start = middle, .end = scratch->end};
    env_new(shell, envp, &shell->arena);
    vars_new(shell);
}
