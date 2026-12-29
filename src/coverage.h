/* Copyright ncsh (C) by Alex Eski 2025 */
/* coverage.h: make coverage builds with --coverage -DNCSH_COVERAGE. Forked children end with _exit or exec, which
 * skip writing the coverage counters: coverage_dump writes them first. Nothing in other builds.
 */

#pragma once

#ifdef NCSH_COVERAGE
void __gcov_dump(void);
#define coverage_dump() __gcov_dump()
#else
#define coverage_dump() ((void)0)
#endif /* NCSH_COVERAGE */
