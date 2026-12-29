/* Copyright ncsh (C) by Alex Eski 2025 */
/* script.c: split a script (a file, stdin, or a -c argument) into complete commands for the interpreter.
 * A command is complete when the parser doesn't need more lines for it, so the parser's grammar decides,
 * not a separate set of rules here.
 */

#include <assert.h>
#include <errno.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "lex.h"
#include "parse.h"
#include "script.h"

Script script_init(Str source)
{
    return (Script){.source = source, .pos = 0, .line = 1, .cmd_line = 1, .unterminated = false, .fd = -1};
}

Script script_init_fd(int fd)
{
    Script script = script_init((Str){0});
    script.fd = fd;
    return script;
}

void script_free(Script* restrict script)
{
    if (script->fd >= 0) {
        free(script->source.value);
        script->source = (Str){0};
    }
}

/* script_fill
 * Reading from a file descriptor: make sure the line starting at pos is complete, reading a byte at a time so
 * nothing after the line is taken from the file descriptor.
 */
static void script_fill(Script* restrict script, size_t pos)
{
    if (script->fd < 0 || script->eof) {
        return;
    }
    if (pos < script->source.length && memchr(script->source.value + pos, '\n', script->source.length - pos)) {
        return;
    }
    while (true) {
        if (script->source.length + 1 >= script->capacity) {
            size_t capacity = script->capacity ? script->capacity * 2 : 4096;
            char* grown = realloc(script->source.value, capacity);
            if (!grown) {
                script->eof = true;
                return;
            }
            script->source.value = grown;
            script->capacity = capacity;
        }
        char c;
        ssize_t r = read(script->fd, &c, 1);
        if (r < 0 && errno == EINTR) {
            continue;
        }
        if (r <= 0) {
            script->eof = true;
            return;
        }
        script->source.value[script->source.length++] = c;
        if (c == '\n') {
            return;
        }
    }
}

[[nodiscard]]
static inline bool script_is_space(char c)
{
    return c == ' ' || c == '\t' || c == '\r';
}

/* script_line_end
 * Where the line starting at pos ends: the index after its newline, or the end of the source.
 */
[[nodiscard]]
static size_t script_line_end(Script* restrict script, size_t pos)
{
    script_fill(script, pos);
    const char* start = script->source.value + pos;
    size_t remaining = script->source.length - pos;
    const char* newline = memchr(start, '\n', remaining);
    return newline ? (size_t)(newline - script->source.value) + 1 : script->source.length;
}

/* script_line_is_empty
 * Only whitespace, or a comment.
 */
[[nodiscard]]
static bool script_line_is_empty(const char* restrict line, size_t len)
{
    for (size_t i = 0; i < len; ++i) {
        if (line[i] == '#') {
            return true;
        }
        if (!script_is_space(line[i]) && line[i] != '\n') {
            return false;
        }
    }
    return true;
}

/* script_incomplete
 * Whether the text needs more lines: an unterminated quote, construct, or here-document.
 */
[[nodiscard]]
static bool script_incomplete(const char* restrict text, size_t len, Arena scratch)
{
    char* copy = arena_malloc(&scratch, len + 1, char);
    memcpy(copy, text, len);
    copy[len] = 0;
    Lexemes lexemes = {0};
    lex((Str){.value = copy, .length = len + 1}, &lexemes, &scratch);
    if (lexemes.too_long) {
        return false; // the interpreter reports it
    }
    if (lexemes.incomplete || lexemes.heredoc_eof) {
        return true;
    }
    Parser_Output parsed = parse(&lexemes, &scratch);
    return parsed.parser_errno == PE_INCOMPLETE;
}

/* script_incomplete_not_heredoc
 * Incomplete for a reason other than a here-document without its delimiter.
 */
[[nodiscard]]
static bool script_incomplete_not_heredoc(const char* restrict text, size_t len, Arena scratch)
{
    Lexemes lexemes = {0};
    lex((Str){.value = (char*)text, .length = len + 1}, &lexemes, &scratch);
    if (lexemes.too_long) {
        return false;
    }
    if (lexemes.incomplete) {
        return true;
    }
    return parse(&lexemes, &scratch).parser_errno == PE_INCOMPLETE;
}

[[nodiscard]]
bool script_next(Script* restrict script, Str* restrict cmd, Arena* restrict scratch)
{
    assert(script); assert(cmd); assert(scratch);

    // skip empty and comment lines
    script_fill(script, script->pos);
    while (script->pos < script->source.length) {
        size_t end = script_line_end(script, script->pos);
        if (!script_line_is_empty(script->source.value + script->pos, end - script->pos)) {
            break;
        }
        script->pos = end;
        ++script->line;
        script_fill(script, script->pos);
    }
    if (script->pos >= script->source.length) {
        return false;
    }

    size_t start = script->pos;
    size_t end = script_line_end(script, start);
    size_t lines = 1;
    bool incomplete;
    while ((incomplete = script_incomplete(script->source.value + start, end - start, *scratch)) &&
           (script_fill(script, end), end < script->source.length)) {
        end = script_line_end(script, end);
        ++lines;
    }

    size_t len = end - start;
    while (len && (script->source.value[start + len - 1] == '\n' || script->source.value[start + len - 1] == '\r')) {
        --len; // the last line's newline
    }
    char* out = arena_malloc(scratch, len + 1, char);
    memcpy(out, script->source.value + start, len);
    out[len] = 0;

    script->cmd_line = script->line;
    script->line += lines;
    script->pos = end;
    // a here-document can end at the end of the script, like bash (with a warning)
    script->unterminated = incomplete && script_incomplete_not_heredoc(out, len, *scratch);
    *cmd = (Str){.value = out, .length = len + 1};
    return true;
}
