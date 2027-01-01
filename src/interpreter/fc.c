/* Copyright ncsh (C) by Alex Eski 2027 */
/* fc.c: the history builtin fc. See fc.h. */

#define _POSIX_C_SOURCE 200809L

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "../io/bestline.h"
#include "../ttyio/ttyio.h"
#include "../vars.h"
#include "fc.h"

[[nodiscard]]
static bool fc_is_number(const char* restrict text)
{
    text += *text == '-' || *text == '+';
    return *text && !text[strspn(text, "0123456789")];
}

/* fc_find
 * The command spec means: see fc_builtin. Returns: its index in the history, -1 when there's none.
 */
[[nodiscard]]
static long fc_find(const char* restrict spec)
{
    long count = (long)bestlineHistoryCount();
    if (fc_is_number(spec)) {
        long n = strtol(spec, NULL, 10);
        n = n > 0 ? n - 1 : n < 0 && *spec == '-' ? count + n : count - 1;
        return n < 0 ? 0 : n >= count ? count - 1 : n; // like bash: the nearest one
    }
    size_t len = strlen(spec);
    for (long i = count - 1; i >= 0; --i) {
        if (!strncmp(bestlineHistory()[i], spec, len)) {
            return i;
        }
    }
    return -1;
}

/* fc_replace
 * text with every old replaced by what follows the = in old=new.
 */
[[nodiscard]]
static const char* fc_replace(const char* restrict text, const char* restrict spec, Arena* restrict scratch)
{
    const char* eq = strchr(spec, '=');
    size_t old_len = (size_t)(eq - spec), new_len = strlen(eq + 1);
    if (!old_len) {
        return text;
    }
    char* out = arena_malloc(scratch, strlen(text) * (new_len + 1) + 1, char);
    size_t n = 0;
    while (*text) {
        if (!strncmp(text, spec, old_len)) {
            memcpy(out + n, eq + 1, new_len);
            n += new_len;
            text += old_len;
        }
        else {
            out[n++] = *text++;
        }
    }
    out[n] = 0;
    return out;
}

/* fc_rerun
 * Show the commands, run them, and have them in the history instead of fc.
 */
[[nodiscard]]
static int fc_rerun(const char* restrict text, FILE* restrict shown, Shell* restrict shell, Fc_Run run, void* context,
                    Arena scratch)
{
    static bool running; // the history can have fc in it: it would run itself forever
    if (running) {
        tty_fprintln(stderr, "ncsh: fc: the command runs fc again");
        return EXIT_FAILURE;
    }
    tty_fprint(shown, "%s", text);
    if (!*text || text[strlen(text) - 1] != '\n') {
        tty_fprint(shown, "\n");
    }
    fflush(shown);
    Str command = {.value = arena_malloc(&scratch, strlen(text) + 1, char), .length = strlen(text) + 1};
    memcpy(command.value, text, command.length);
    while (command.length > 1 && command.value[command.length - 2] == '\n') {
        command.value[--command.length - 1] = 0;
    }
    if (command.length > 1 && !strchr(command.value, '\n')) {
        bestlineHistoryAddSave(command.value);
    }
    shell->history_skip = true;
    running = true;
    int status = run(context, command, scratch);
    running = false;
    return status;
}

[[nodiscard]]
static const char* fc_variable(Shell* restrict shell, Str name)
{
    Var* var = vars_get(shell->vars, name);
    const char* value = var ? (var->type == V_STR ? var->val.s.value : NULL) : vars_env_get(shell->vars, name);
    return value && *value ? value : NULL;
}

/* fc_edit
 * Edit commands first to last in a file, then run it. Nothing runs when the editor fails.
 */
[[nodiscard]]
static int fc_edit(const char* restrict editor, long first, long last, bool reverse, Shell* restrict shell, Fc_Run run,
                   void* context, Arena scratch)
{
    editor = editor ? editor : fc_variable(shell, Str_Lit("FCEDIT"));
    editor = editor ? editor : fc_variable(shell, Str_Lit("EDITOR"));
    editor = editor ? editor : "vi";
    const char* dir = getenv("TMPDIR");
    dir = dir && *dir ? dir : "/tmp";
    size_t path_size = strlen(dir) + sizeof("/ncsh-fc.XXXXXX");
    char* path = arena_malloc(&scratch, path_size, char);
    snprintf(path, path_size, "%s/ncsh-fc.XXXXXX", dir);
    int fd = mkstemp(path);
    FILE* file = fd < 0 ? NULL : fdopen(fd, "w+");
    if (!file) {
        tty_fprintln(stderr, "ncsh: fc: %s: %s", path, strerror(errno));
        return EXIT_FAILURE;
    }
    long step = reverse ? -1 : 1;
    for (long i = reverse ? last : first; i >= first && i <= last; i += step) {
        fprintf(file, "%s\n", bestlineHistory()[i]);
    }
    fclose(file);

    size_t size = strlen(editor) + path_size + 4;
    char* command = arena_malloc(&scratch, size, char);
    snprintf(command, size, "%s '%s'", editor, path);
    int status = run(context, (Str){.value = command, .length = strlen(command) + 1}, scratch);
    file = status ? NULL : fopen(path, "r");
    if (!file) {
        unlink(path);
        shell->history_skip = true;
        return status ? status : EXIT_FAILURE;
    }
    size_t capacity = 4096, len = 0;
    char* text = arena_malloc(&scratch, capacity, char);
    size_t n;
    while ((n = fread(text + len, 1, capacity - len - 1, file)) > 0) {
        len += n;
        if (len + 1 == capacity) {
            char* grown = arena_malloc(&scratch, capacity * 2, char);
            memcpy(grown, text, len);
            text = grown;
            capacity *= 2;
        }
    }
    text[len] = 0;
    fclose(file);
    unlink(path);
    return fc_rerun(text, stderr, shell, run, context, scratch);
}

int fc_builtin(Str* restrict argv, size_t argc, Shell* restrict shell, Fc_Run run, void* context,
               Arena* restrict scratch)
{
    bool list = false, numbers = true, reverse = false, again = false;
    const char* editor = NULL;
    size_t i = 1;
    for (; i < argc && argv[i].value[0] == '-' && argv[i].value[1] && !fc_is_number(argv[i].value); ++i) {
        if (!strcmp(argv[i].value, "--")) {
            ++i;
            break;
        }
        for (const char* c = argv[i].value + 1; *c; ++c) {
            if (*c == 'e' && (c[1] || i + 1 < argc)) {
                editor = c[1] ? c + 1 : argv[++i].value;
                break;
            }
            if (!strchr("lnrs", *c)) {
                tty_fprintln(stderr, "ncsh: fc: -%c: %s", *c, *c == 'e' ? "option requires an argument" : "invalid option");
                return 2;
            }
            list |= *c == 'l';
            numbers &= *c != 'n';
            reverse |= *c == 'r';
            again |= *c == 's';
        }
    }

    long count = (long)bestlineHistoryCount();
    if (again || (editor && !strcmp(editor, "-"))) {
        size_t replacements = i;
        while (i < argc && strchr(argv[i].value, '=')) {
            ++i;
        }
        long k = i < argc ? fc_find(argv[i].value) : count - 1;
        if (k < 0) {
            tty_fprintln(stderr, "ncsh: fc: no command found");
            return EXIT_FAILURE;
        }
        size_t size = strlen(bestlineHistory()[k]) + 1;
        char* copy = arena_malloc(scratch, size, char); // running it changes the history
        memcpy(copy, bestlineHistory()[k], size);
        const char* text = copy;
        for (; replacements < i; ++replacements) {
            text = fc_replace(text, argv[replacements].value, scratch);
        }
        return fc_rerun(text, stderr, shell, run, context, *scratch);
    }

    if (!count) {
        return EXIT_SUCCESS;
    }
    long first = i < argc ? fc_find(argv[i].value) : list ? (count > 16 ? count - 16 : 0) : count - 1;
    long last = i + 1 < argc ? fc_find(argv[i + 1].value) : list ? count - 1 : first;
    if (first < 0 || last < 0) {
        tty_fprintln(stderr, "ncsh: fc: history specification out of range");
        return EXIT_FAILURE;
    }
    if (first > last) {
        long swap = first;
        first = last;
        last = swap;
        reverse = true;
    }
    if (!list) {
        return fc_edit(editor, first, last, reverse, shell, run, context, *scratch);
    }
    long step = reverse ? -1 : 1;
    for (long k = reverse ? last : first; k >= first && k <= last; k += step) {
        if (numbers) {
            tty_print("%ld", k + 1);
        }
        tty_println("\t %s", bestlineHistory()[k]);
    }
    fflush(stdout);
    return EXIT_SUCCESS;
}
