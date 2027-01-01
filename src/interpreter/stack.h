/* Copyright ncsh (C) by Alex Eski 2026 */
/* stack.h: how much of the stack is used. Commands can be nested in each other without a limit, the parser and the
 * executor call themselves for each level: they check it, so that it's an error and not a crash. */

#pragma once

#include <stddef.h>
#include <stdint.h>
#include <sys/resource.h>

/* stack_is_low
 * Whether most of the stack is used (ulimit -s). Counted from the first call in this file, which has to be near the
 * start of the stack.
 */
[[nodiscard]]
static inline bool stack_is_low()
{
    static uintptr_t base;
    static size_t limit;
    void* frame = __builtin_frame_address(0);
    uintptr_t here = (uintptr_t)frame; // not a local's address: sanitizers move those to the heap
    if (!base) {
        constexpr size_t most = (size_t)8 << 20; // also when it's unlimited
        struct rlimit rl;
        bool known = !getrlimit(RLIMIT_STACK, &rl) && rl.rlim_cur != RLIM_INFINITY && rl.rlim_cur < most;
        limit = (known ? (size_t)rl.rlim_cur : most) / 4 * 3;
        base = here;
    }
    return (base > here ? base - here : here - base) > limit;
}
