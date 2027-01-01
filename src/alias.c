/* Copyright ncsh (C) by Alex Eski 2025 */

#ifndef _POXIC_C_SOURCE
#define _POSIX_C_SOURCE 200809L
#endif /* ifndef _POXIC_C_SOURCE */

#include <assert.h>
#include <stdlib.h>
#include <string.h>

#include "alias.h"
#include "arena.h"
#include "debug.h"
#include "eskilib/str.h"
#include "ttyio/ttyio.h"

// on the heap: aliases are replaced and removed while the shell runs
static size_t aliases_count;
static size_t aliases_cap;
static Alias* aliases;

[[nodiscard]]
static Str alias_copy(const char* restrict text, size_t len)
{
    Str s = {.value = heap_malloc(len + 1, char), .length = len + 1};
    memcpy(s.value, text, len);
    return s;
}

/* alias_check
 * Checks if the input matches to any of the user defined aliases for commands.
 * Returns: the actual command as a Str, a char* value and a size_t length.
 */
[[nodiscard]]
Str alias_check(Str alias)
{
    if (!alias.value || alias.length < 2) {
        return Str_Empty;
    }
    for (size_t i = 0; i < aliases_count; ++i) {
        if (estrcmp(aliases[i].alias, alias)) {
            return aliases[i].actual_command;
        }
    }
    return Str_Empty;
}

const char* alias_name(size_t i)
{
    return i < aliases_count ? aliases[i].alias.value : NULL;
}

void alias_add(Str alias)
{
    assert(alias.value); assert(strlen(alias.value) + 1 == alias.length);
    debugf("trying to add alias: %s\n", alias.value);

    const char* equals = strchr(alias.value, '=');
    if (!equals || equals == alias.value) { // not in the form alias=command, like 'ALIAS ll' in ncshrc
        return;
    }
    Str name = alias_copy(alias.value, (size_t)(equals - alias.value));
    alias_set(name, Str_Get((char*)equals + 1));
    free(name.value);
}

bool alias_remove(Str alias)
{
    for (size_t i = 0; i < aliases_count; ++i) {
        if (estrcmp(alias, aliases[i].alias)) { // by name, not by its command
            free(aliases[i].alias.value);
            free(aliases[i].actual_command.value);
            memmove(aliases + i, aliases + i + 1, (aliases_count - i - 1) * sizeof(Alias));
            --aliases_count;
            return true;
        }
    }
    return false;
}

void alias_set(Str name, Str value)
{
    Str command = alias_copy(value.value, value.length ? value.length - 1 : 0); // before freeing: it can be the old one
    for (size_t i = 0; i < aliases_count; ++i) {
        if (estrcmp(name, aliases[i].alias)) {
            free(aliases[i].actual_command.value);
            aliases[i].actual_command = command;
            return;
        }
    }
    if (aliases_count == aliases_cap) {
        size_t capacity = aliases_cap ? aliases_cap * 2 : 16;
        Alias* grown = heap_malloc(capacity, Alias);
        if (aliases_count) {
            memcpy(grown, aliases, aliases_count * sizeof(Alias));
        }
        free(aliases);
        aliases = grown;
        aliases_cap = capacity;
    }
    aliases[aliases_count++] = (Alias){.alias = alias_copy(name.value, name.length - 1), .actual_command = command};
}

void alias_delete()
{
    for (size_t i = 0; i < aliases_count; ++i) {
        free(aliases[i].alias.value);
        free(aliases[i].actual_command.value);
    }
    free(aliases);
    aliases = NULL;
    aliases_count = 0;
    aliases_cap = 0;
}

void alias_print(int fd)
{
    for (size_t i = 0; i < aliases_count; ++i) {
        alias_print_one(fd, aliases[i].alias);
    }
}

bool alias_print_one(int fd, Str name)
{
    Str value = alias_check(name);
    if (!value.value) {
        return false;
    }
    // alias name='value', with ' written as '\'' like bash
    tty_dprint(fd, "alias %s='", name.value);
    for (const char* c = value.value; *c; ++c) {
        if (*c == '\'') {
            tty_dprint(fd, "'\\''");
        }
        else {
            tty_dprint(fd, "%c", *c);
        }
    }
    tty_dprint(fd, "'\n");
    return true;
}
