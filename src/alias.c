/* Copyright ncsh (C) by Alex Eski 2025 */

#ifndef _POXIC_C_SOURCE
#define _POSIX_C_SOURCE 200809L
#endif /* ifndef _POXIC_C_SOURCE */

#include <assert.h>
#include <string.h>

#include "alias.h"
#include "arena.h"
#include "debug.h"
#include "eskilib/str.h"
#include "ttyio/ttyio.h"

#define NCSH_DEFAULT_ALIASES 10
#define NCSH_MAX_ALIASES 100
static size_t aliases_count;
static size_t aliases_cap;
static Alias* aliases;

/* alias_check
 * Checks if the input matches to any of the user defined aliases for commands.
 * Returns: the actual command as a Str, a char* value and a size_t length.
 */
[[nodiscard]]
Str alias_check(Str alias)
{
    if (!alias.value || alias.length < 2 || !aliases_count) {
        return Str_Empty;
    }

    for (size_t i = 0; i < aliases_count; ++i) {
        if (estrcmp(*aliases[i].alias, alias)) {
            return *aliases[i].actual_command;
        }
    }

    return Str_Empty;
}

const char* alias_name(size_t i)
{
    return i < aliases_count ? aliases[i].alias->value : NULL;
}

void alias_add(Str alias, Arena* restrict arena)
{
    assert(alias.value); assert(alias.length > 0); assert(*alias.value); assert(strlen(alias.value) + 1 == alias.length);

    if (!alias.length) {
        return;
    }

    debugf("trying to add alias: %s\n", alias.value);

    if (!aliases) {
        aliases_count = 0;
        aliases = arena_malloc(arena, NCSH_DEFAULT_ALIASES, Alias);
        aliases_cap = NCSH_DEFAULT_ALIASES;
    }

    if (aliases_count == aliases_cap) {
        if (aliases_cap * 2 > NCSH_MAX_ALIASES)
            return;
        size_t new_cap = aliases_cap * 2;
        aliases = arena_realloc(arena, new_cap, Alias, aliases, aliases_cap);
        aliases_cap = new_cap;
    }

    Str* vals = estrsplit(alias, '=', arena);
    if (!vals) { // not in the form alias=command, like 'ALIAS ll' in ncshrc
        return;
    }
    aliases[aliases_count].alias = &vals[0];
    aliases[aliases_count].actual_command = &vals[1];
    ++aliases_count;

    debugf("added alias %s with actual command %s\n", aliases[aliases_count - 1].alias->value,
           aliases[aliases_count - 1].actual_command->value);
}

void alias_add_new(Str alias, Str command, Arena* restrict arena)
{
    if (!aliases) {
        aliases_count = 0;
        aliases = arena_malloc(arena, NCSH_DEFAULT_ALIASES, Alias);
        aliases_cap = NCSH_DEFAULT_ALIASES;
    }

    if (aliases_count == aliases_cap) {
        if (aliases_cap * 2 > NCSH_MAX_ALIASES)
            return;
        size_t new_cap = aliases_cap * 2;
        aliases = arena_realloc(arena, new_cap, Alias, aliases, aliases_cap);
        aliases_cap = new_cap;
    }

    aliases[aliases_count].alias = estrdup(&alias, arena);
    aliases[aliases_count].actual_command = estrdup(&command, arena);

    debugf("added alias %s with actual command %s\n", aliases[aliases_count].alias->value,
            aliases[aliases_count].actual_command->value);

    ++aliases_count;
}

bool alias_remove(Str alias)
{
    debugf("removing alias %s %zu\n", alias.value, alias.length);
    for (size_t i = 0; i < aliases_count; ++i) {
        if (estrcmp(alias, *aliases[i].alias)) { // by name, not by its command
            memmove(aliases + i, aliases + i + 1, (aliases_count - i - 1) * sizeof(Alias));
            --aliases_count;
            return true;
        }
    }
    return false;
}

void alias_set(Str name, Str value, Arena* restrict arena)
{
    for (size_t i = 0; i < aliases_count; ++i) {
        if (estrcmp(name, *aliases[i].alias)) {
            aliases[i].actual_command = estrdup(&value, arena);
            return;
        }
    }
    alias_add_new(name, value, arena);
}

void alias_delete()
{
    for (size_t i = 0; i < aliases_count; ++i) {
        aliases[i].alias = NULL;
        aliases[i].actual_command = NULL;
    }
    aliases_count = 0;
}

void alias_reset()
{
    aliases = NULL;
    aliases_count = 0;
    aliases_cap = 0;
}

void alias_print(int fd)
{
    for (size_t i = 0; i < aliases_count; ++i) {
        alias_print_one(fd, *aliases[i].alias);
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
