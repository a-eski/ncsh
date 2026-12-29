/* globals.c: the globals main.c defines, for unit tests linked with all the shell's objects (make coverage).
 * Weak: tests that define them themselves keep theirs. */

#include <setjmp.h>
#include <signal.h>

__attribute__((weak)) jmp_buf env_jmp_buf;
__attribute__((weak)) sig_atomic_t vm_child_pid;
__attribute__((weak)) volatile int sigwinch_caught;
