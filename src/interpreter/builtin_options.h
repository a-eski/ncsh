/* Copyright ncsh (C) by Alex Eski 2027 */
/* builtin_options.h: read the options of a builtin, like getopt: -a -b, -ab, -d VALUE, -dVALUE. */

#pragma once

#include <assert.h>
#include <stddef.h>
#include <stdio.h>
#include <string.h>

#include "../eskilib/str.h"
#include "../ttyio/ttyio.h"

/* Builtin_Options
 * The options end after --, or before the first argument that isn't one.
 *
 *     Builtin_Options o = {.argv = argv, .argc = argc, .letters = "ld:", .next = 1};
 *     for (char c; (c = builtin_options_next(&o));) {
 *         ...
 *     }
 *     if (o.failed) {
 *         return 2;
 *     }
 *
 * argv[0] is the name for the errors. After the loop, next is the index of the first argument that isn't an option.
 */
typedef struct {
    Str* argv;
    size_t argc;
    const char* letters; // the options it has, with a : after the ones that take a value
    bool numbers;        // -5 isn't an option
    size_t next;
    const char* rest;    // the letters of the argument that weren't read yet
    Str value;           // of the option that was returned, when it takes one
    bool failed;         // an option that doesn't exist, or without its value (printed)
} Builtin_Options;

/* builtin_options_next
 * Returns: the letter of the next option, 0 after the last one and when one isn't valid.
 */
[[nodiscard]]
static inline char builtin_options_next(Builtin_Options* restrict o)
{
    assert(o); assert(o->argv); assert(o->letters); assert(o->next);
    if (!o->rest || !*o->rest) {
        const char* arg = o->next < o->argc ? o->argv[o->next].value : NULL;
        if (!arg || arg[0] != '-' || !arg[1] || (o->numbers && !arg[1 + strspn(arg + 1, "0123456789")])) {
            return 0;
        }
        ++o->next;
        if (!strcmp(arg, "--")) {
            return 0;
        }
        o->rest = arg + 1;
    }

    char c = *o->rest++;
    const char* letter = c == ':' ? NULL : strchr(o->letters, c);
    if (!letter) {
        tty_fprintln(stderr, "ncsh: %s: -%c: invalid option", o->argv[0].value, c);
        o->failed = true;
        return 0;
    }
    if (letter[1] != ':') {
        return c;
    }
    if (*o->rest) { // the value is the rest of this argument, or the next one
        o->value = Str_Get((char*)o->rest);
    }
    else if (o->next < o->argc) {
        o->value = o->argv[o->next++];
    }
    else {
        tty_fprintln(stderr, "ncsh: %s: -%c: option requires an argument", o->argv[0].value, c);
        o->failed = true;
        return 0;
    }
    o->rest = NULL;
    return c;
}
