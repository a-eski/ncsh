/* Copyright ncsh (C) by Alex Eski 2025 */

#ifndef _POXIC_C_SOURCE
#define _POSIX_C_SOURCE 200809L
#endif /* ifndef _POXIC_C_SOURCE */

#include <assert.h>
#include <stdlib.h>
#include <string.h>

#include "alias.h"
#include "debug.h"
#include "hash.h"
#include "eskilib/str.h"
#include "ttyio/ttyio.h"

// the command of each alias, on the heap
static Hash aliases = Hash_Init(Str);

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
    Str* command = hash_get(&aliases, alias);
    return command ? *command : Str_Empty;
}

const char* alias_name(size_t i)
{
    return i < aliases.count ? aliases.keys[i].value : NULL;
}

void alias_add(Str alias)
{
    assert(alias.value); assert(strlen(alias.value) + 1 == alias.length);
    debugf("trying to add alias: %s\n", alias.value);

    const char* equals = strchr(alias.value, '=');
    if (!equals || equals == alias.value) { // not in the form alias=command, like 'ALIAS ll' in ncshrc
        return;
    }
    Str name = estrown(alias);
    name.value[equals - alias.value] = '\0';
    name.length = (size_t)(equals - alias.value) + 1;
    alias_set(name, Str_Get((char*)equals + 1));
    free(name.value);
}

bool alias_remove(Str alias)
{
    Str* command = hash_get(&aliases, alias);
    if (!command) {
        return false;
    }
    free(command->value);
    return hash_remove(&aliases, alias);
}

void alias_set(Str name, Str value)
{
    Str copy = estrown(value); // before freeing: it can be the old one
    Str* command = hash_add_or_get(&aliases, name);
    free(command->value);
    *command = copy;
}

void alias_delete()
{
    Str* commands = aliases.values;
    for (size_t i = 0; i < aliases.count; ++i) {
        free(commands[i].value);
    }
    hash_free(&aliases);
}

void alias_print(void)
{
    for (size_t i = 0; i < aliases.count; ++i) {
        (void)alias_print_one(aliases.keys[i]);
    }
}

bool alias_print_one(Str name)
{
    Str value = alias_check(name);
    if (!value.value) {
        return false;
    }
    // alias name='value', with ' written as '\'' like bash
    tty_print("alias %s='", name.value);
    for (const char* c = value.value; *c; ++c) {
        if (*c == '\'') {
            tty_print("'\\''");
        }
        else {
            tty_print("%c", *c);
        }
    }
    tty_print("'\n");
    return true;
}
