/* Copyright ncsh (C) by Alex Eski 2027 */
/* glob.c: pathname expansion. See glob.h.
 * The pattern is matched a path component at a time. glob of the C library doesn't know extended patterns, ** and the
 * other options.
 */

#define _POSIX_C_SOURCE 200809L
#ifndef _DEFAULT_SOURCE
#define _DEFAULT_SOURCE // d_type
#endif

#include <dirent.h>
#include <fnmatch.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

#include "glob.h"

// flags of glibc and the BSDs, fnmatch.h only has them with _GNU_SOURCE
#ifndef FNM_CASEFOLD
#define FNM_CASEFOLD (1 << 4)
#endif
#ifndef FNM_EXTMATCH
#ifdef __GLIBC__
#define FNM_EXTMATCH (1 << 5)
#else
#define FNM_EXTMATCH 0
#endif
#endif

typedef struct {
    Shell* shell;
    Arena* scratch;
    Str* files;
    size_t count;
    size_t capacity;
    int flags;
} Glob;

int glob_flags(Shell* restrict shell, bool always, bool text)
{
    return (always || shell->shopt[SHOPT_EXTGLOB] ? FNM_EXTMATCH : 0) |
           (text && shell->shopt[SHOPT_NOCASEMATCH] ? FNM_CASEFOLD : 0);
}

static void glob_add(Glob* restrict g, const char* restrict path, size_t len)
{
    if (g->count == g->capacity) {
        size_t capacity = g->capacity ? g->capacity * 2 : 16;
        Str* files = arena_malloc(g->scratch, capacity, Str);
        if (g->count) {
            memcpy(files, g->files, g->count * sizeof(Str));
        }
        g->files = files;
        g->capacity = capacity;
    }
    char* copy = arena_malloc(g->scratch, len + 1, char);
    memcpy(copy, path, len);
    g->files[g->count++] = (Str){.value = copy, .length = len + 1};
}

/* glob_is_pattern
 * Whether a component has characters that aren't matched as they are.
 */
[[nodiscard]]
static bool glob_is_pattern(Glob* restrict g, const char* restrict p, size_t len)
{
    for (size_t i = 0; i < len; ++i) {
        if (p[i] == '\\') {
            ++i;
        }
        else if (p[i] == '*' || p[i] == '?' || p[i] == '[' ||
                 (g->flags && i + 1 < len && p[i + 1] == '(' && strchr("@+!", p[i]))) {
            return true;
        }
    }
    return false;
}

/* glob_component_end
 * The / that ends the component at p, or its end. Not one in an extended pattern.
 */
[[nodiscard]]
static size_t glob_component_end(Glob* restrict g, const char* restrict p)
{
    size_t i = 0;
    int depth = 0;
    for (; p[i] && (p[i] != '/' || depth); ++i) {
        if (p[i] == '\\' && p[i + 1]) {
            ++i;
        }
        else if (g->flags && p[i] == '(' && (depth || (i && strchr("@+!?*", p[i - 1])))) {
            ++depth;
        }
        else if (p[i] == ')' && depth) {
            --depth;
        }
    }
    return i;
}

[[nodiscard]]
static bool glob_is_dir(const char* restrict path, bool follow)
{
    struct stat st;
    return !(follow ? stat(path, &st) : lstat(path, &st)) && S_ISDIR(st.st_mode);
}

static int glob_compare_names(const void* a, const void* b)
{
    return strcmp(((const Str*)a)->value, ((const Str*)b)->value);
}

/* glob_names
 * The names in the directory dir ("" for the current one) that match pattern, NULL for all. Sorted.
 * A name that starts with . needs a . in the pattern, or dotglob. . and .. never match, like bash 5.2.
 */
[[nodiscard]]
static size_t glob_names(Glob* restrict g, const char* restrict dir, const char* restrict pattern,
                         Arena* restrict scratch, Str** restrict names)
{
    DIR* stream = opendir(*dir ? dir : ".");
    if (!stream) {
        return 0;
    }
    bool dots = g->shell->shopt[SHOPT_DOTGLOB] ||
                (pattern && (pattern[0] == '.' || (pattern[0] == '\\' && pattern[1] == '.')));
    bool group = pattern && g->flags && pattern[0] && pattern[1] == '('; // @(.a|b): in the pattern too
    int flags = g->flags | (dots ? 0 : FNM_PERIOD) | (g->shell->shopt[SHOPT_NOCASEGLOB] ? FNM_CASEFOLD : 0);
    size_t count = 0, capacity = 0;
    struct dirent* entry;
    while ((entry = readdir(stream))) {
        const char* name = entry->d_name;
        if (!strcmp(name, ".") || !strcmp(name, "..") || (name[0] == '.' && !dots && !group)) {
            continue;
        }
        if (pattern && fnmatch(pattern, name, flags)) {
            continue;
        }
        if (count == capacity) {
            size_t grown = capacity ? capacity * 2 : 32;
            Str* v = arena_malloc(scratch, grown, Str);
            if (count) {
                memcpy(v, *names, count * sizeof(Str));
            }
            *names = v;
            capacity = grown;
        }
        size_t len = strlen(name);
        char* copy = arena_malloc(scratch, len + 1, char);
        memcpy(copy, name, len);
        (*names)[count++] = (Str){.value = copy, .length = len + 1};
    }
    closedir(stream);
    if (count) {
        qsort(*names, count, sizeof(Str), glob_compare_names);
    }
    return count;
}

/* glob_join
 * dir followed by name.
 */
[[nodiscard]]
static char* glob_join(const char* restrict dir, size_t dir_len, const char* restrict name, size_t name_len,
                       Arena* restrict scratch)
{
    char* path = arena_malloc(scratch, dir_len + name_len + 1, char);
    memcpy(path, dir, dir_len);
    memcpy(path + dir_len, name, name_len);
    return path;
}

static void glob_match(Glob* restrict g, const char* restrict prefix, const char* restrict p, Arena scratch);

/* glob_recursive
 * At ** (globstar): rest is what follows it, NULL at the end of the pattern (then it's every file), "" for a / at the
 * end (every directory). In prefix, and the directories in it. Links to directories aren't followed.
 */
static void glob_recursive(Glob* restrict g, const char* restrict prefix, const char* restrict rest, int depth,
                           Arena scratch)
{
    if (depth > 200) {
        return;
    }
    size_t prefix_len = strlen(prefix);
    if (rest && *rest) {
        glob_match(g, prefix, rest, scratch);
    }
    else if (depth || prefix_len) { // the directory itself
        glob_add(g, prefix, prefix_len - (depth && !rest));
    }
    Str* names = NULL;
    size_t count = glob_names(g, prefix, NULL, &scratch, &names);
    for (size_t i = 0; i < count; ++i) {
        char* path = glob_join(prefix, prefix_len, names[i].value, names[i].length, &scratch);
        size_t len = prefix_len + names[i].length - 1;
        if (glob_is_dir(path, false)) {
            path[len] = '/'; // over its null, glob_join's allocation has room for another
            glob_recursive(g, glob_join(path, len + 1, "", 0, &scratch), rest, depth + 1, scratch);
        }
        else if (!rest) {
            glob_add(g, path, len);
        }
    }
}

/* glob_match
 * Add the files that match p in prefix: "" or a path that ends with /.
 */
static void glob_match(Glob* restrict g, const char* restrict prefix, const char* restrict p, Arena scratch)
{
    size_t prefix_len = strlen(prefix);
    size_t len = glob_component_end(g, p);
    const char* rest = p + len;
    size_t slashes = 0;
    while (rest[slashes] == '/') { // kept: d//*
        ++slashes;
    }

    if (len == 2 && p[0] == '*' && p[1] == '*' && g->shell->shopt[SHOPT_GLOBSTAR]) {
        rest += slashes;
        while (slashes && rest[0] == '*' && rest[1] == '*' && (rest[2] == '/' || !rest[2])) { // **/** is **
            size_t next = 2;
            while (rest[next] == '/') {
                ++next;
            }
            slashes = next - 2;
            rest += next;
        }
        glob_recursive(g, prefix, slashes ? rest : NULL, 0, scratch);
        return;
    }

    Str* names = NULL;
    size_t count;
    char* component = glob_join(p, len, "", 0, &scratch);
    bool pattern = glob_is_pattern(g, p, len);
    if (pattern && len && strcmp(component, ".") && strcmp(component, "..")) {
        count = glob_names(g, prefix, component, &scratch, &names);
    }
    else { // without its backslashes
        pattern = false;
        size_t n = 0;
        for (size_t i = 0; i < len; ++i) {
            if (component[i] == '\\' && i + 1 < len) {
                ++i;
            }
            component[n++] = component[i];
        }
        component[n] = 0;
        names = arena_malloc(&scratch, 1, Str);
        *names = (Str){.value = component, .length = n + 1};
        count = 1;
    }

    for (size_t i = 0; i < count; ++i) {
        size_t name_len = names[i].length - 1;
        Arena loop_scratch = scratch;
        char* path = glob_join(prefix, prefix_len, names[i].value, name_len + slashes, &loop_scratch);
        size_t path_len = prefix_len + name_len;
        path[path_len] = 0;
        if (!*rest) {
            struct stat st;
            if (pattern || !lstat(path, &st)) {
                glob_add(g, path, path_len);
            }
            continue;
        }
        if (len && !glob_is_dir(path, true)) {
            continue;
        }
        for (size_t k = 0; k < slashes; ++k) {
            path[path_len++] = '/';
        }
        path[path_len] = 0;
        if (rest[slashes]) {
            glob_match(g, path, rest + slashes, loop_scratch);
        }
        else {
            glob_add(g, path, path_len);
        }
    }
}

size_t glob_expand(const char* restrict pattern, Shell* restrict shell, Arena* restrict scratch, Str** restrict files)
{
    Glob g = {.shell = shell, .scratch = scratch, .flags = glob_flags(shell, false, false)};
    // what's only needed while matching is in the last part of scratch, the files at its start
    size_t half = (size_t)(scratch->end - scratch->start) / 2;
    Arena work = {.start = scratch->start + half, .end = scratch->end};
    Arena kept = {.start = scratch->start, .end = scratch->start + half};
    g.scratch = &kept;
    glob_match(&g, "", pattern, work);
    scratch->start = kept.start;
    if (g.count) {
        qsort(g.files, g.count, sizeof(Str), glob_compare_names);
    }
    *files = g.files;
    return g.count;
}
