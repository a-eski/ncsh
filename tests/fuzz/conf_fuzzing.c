/* Fuzzes rc file (ncshrc) processing: PATH+= and ALIAS lines. */

#define _GNU_SOURCE // fmemopen
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "../../src/alias.h"
#include "../../src/conf.h"
#include "../../src/env.h"
#include "../lib/arena_test_helper.h"
#include "../lib/shell_test_helper.h"

extern char** environ;
void conf_process(FILE* restrict file, Shell* shell);

static char* original_path;

int LLVMFuzzerInitialize(int* argc, char*** argv)
{
    (void)argc;
    (void)argv;
    original_path = strdup(getenv("PATH") ? getenv("PATH") : "/usr/bin:/bin");
    return 0;
}

int LLVMFuzzerTestOneInput(const uint8_t* Data, size_t Size)
{
    if (!Size) {
        return 0;
    }
    ARENA_TEST_SETUP;

    Shell shell = {0};
    shell_init(&shell, &arena, environ);

    FILE* file = fmemopen((void*)Data, Size, "r");
    if (file) {
        conf_process(file, &shell);
        fclose(file);
        // look up an alias the input may have added
        (void)alias_check(Str_Lit("ll"));
    }

    alias_delete();                        // the alias table lives in this run's arena
    setenv("PATH", original_path, 1);     // conf_process sets PATH for PATH+= lines
    vars_free(&shell);
    env_free(&shell);
    ARENA_TEST_TEARDOWN;
    return 0;
}
