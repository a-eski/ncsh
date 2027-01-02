/* Copyright ncsh by Alex Eski 2024 */

/* Used to build ncsh with a single translation unit, aka a unity build.
 * Try it out with 'make unity_debug' or 'make unity'.
 */

#define _POSIX_C_SOURCE 200809L
#define _DEFAULT_SOURCE
/* With _DEFAULT_SOURCE, glibc's features.h sets _POSIX_C_SOURCE to the newest POSIX version it supports
 * (202405L on newer glibc). The source files included below define it as 200809L, which would then be a
 * conflicting redefinition. Let features.h run first, then set it back to the value the sources use. */
#include <limits.h>
#undef _POSIX_C_SOURCE
#define _POSIX_C_SOURCE 200809L

#ifdef NCSH_DEBUG
#include "debug.h"
#endif /* ifdef NCSH_DEBUG */

#ifndef TERMINFO_DIRS
#define TERMINFO_DIRS "" // this is defined at compile time.
#endif /* ifndef TERMINFO_DIRS */

#include "ttyio/lib/uniutil.c"
#include "ttyio/lib/uninames.c"
#include "ttyio/lib/unibilium.c"
#include "ttyio/terminfo.c"
#include "ttyio/tcaps.c"
#include "ttyio/ttyio.c"

#include "z/fzf.c"
#include "z/z.c"

#include "interpreter/interpreter.c"
#include "interpreter/lex.c"
#include "interpreter/scan.c"
#include "interpreter/parse.c"
#include "interpreter/script.c"
#include "interpreter/word.c"
#include "interpreter/brace.c"
#include "interpreter/arith.c"

#include "io/bestline.c"
#include "io/ac.c"
#include "io/complete.c"
#include "io/complete_programs.c"
#include "io/history.c"
#include "io/prompt.c"

#include "interpreter/builtins.c"
#include "interpreter/test.c"
#include "interpreter/printf.c"
#include "interpreter/jobs.c"
#include "interpreter/exec.c"
#include "interpreter/exec_declare.c"
#include "interpreter/exec_jobs.c"
#include "interpreter/exec_read.c"
#include "interpreter/exec_trap.c"
#include "interpreter/cond.c"
#include "interpreter/fc.c"
#include "interpreter/glob.c"
#include "interpreter/more.c"
#include "interpreter/ps1.c"
#include "interpreter/shopt.c"

#include "alias.c"
#include "arena.c"
#include "conf.c"
#include "env.c"
#include "hash.c"
#include "vars.c"

#include "io/history_join.c"
#include "io/line_callbacks.c"
#include "options.c"
#include "startup.c"
#include "noninteractive.c"
#include "main.c"
