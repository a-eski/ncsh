/* Copyright ncsh (C) by Alex Eski 2025 */
/* script.c: split a script (a file, stdin, or a -c argument) into complete commands for the interpreter */

#include <assert.h>
#include <string.h>

#include "script.h"

/* Script_State
 * What carries over from one line to the next while scanning a command.
 */
typedef struct {
    char quote;  // the open quote character, 0 outside of quotes. $ for $'...'
    int depth;   // open constructs: if/fi, for/while/until ... done, case/esac, { }
    int subst;   // open parentheses of the innermost $( ... ): newlines inside it are kept, the command inside runs them
    int frames;  // open $( ... ), they can be nested and inside double quotes
    struct {
        char quote;
        int subst;
    } outer[16]; // what to go back to when one closes
} Script_State;

/* subst_open, subst_close
 * At $( and at the ) that closes it.
 */
static void subst_open(Script_State* restrict state)
{
    if (state->frames < (int)(sizeof(state->outer) / sizeof(state->outer[0]))) {
        state->outer[state->frames].quote = state->quote;
        state->outer[state->frames].subst = state->subst;
    }
    ++state->frames;
    state->quote = 0;
    state->subst = 1;
}

static void subst_close(Script_State* restrict state)
{
    --state->frames;
    if (state->frames < (int)(sizeof(state->outer) / sizeof(state->outer[0]))) {
        state->quote = state->outer[state->frames].quote;
        state->subst = state->outer[state->frames].subst;
    }
    else {
        state->quote = 0;
        state->subst = 1;
    }
}

/* Line_Scan
 * The result of scanning one line of a command.
 */
typedef struct {
    size_t length;          // characters to keep: up to a comment, without a trailing backslash or whitespace
    bool continues;         // ends with |, &&, || or a backslash: the command continues on the next line
    bool backslash;         // ends with a backslash: join the next line without a separator
    bool joins_with_space;  // ends with a token the next line can follow without a ';' (then, do, else, {, (, ;)
} Line_Scan;

Script script_init(Str source)
{
    return (Script){.source = source, .pos = 0, .line = 1, .cmd_line = 1, .unterminated = false};
}

[[nodiscard]]
static inline bool script_is_space(char c)
{
    return c == ' ' || c == '\t' || c == '\r';
}

/* script_is_separator
 * Characters that end a word and put the next word in command position.
 */
[[nodiscard]]
static inline bool script_is_separator(char c)
{
    return c == ';' || c == '|' || c == '&' || c == '(' || c == ')';
}

[[nodiscard]]
static bool script_word_is(const char* restrict word, size_t len, const char* restrict keyword)
{
    size_t keyword_len = strlen(keyword);
    return len == keyword_len && !memcmp(word, keyword, len);
}

/* script_keyword
 * Update the depth for a word in command position.
 * Returns: true when the word is a keyword the next word is also in command position after (if, then, do, ...).
 */
static bool script_keyword(const char* restrict word, size_t len, Script_State* restrict state)
{
    // loops open at for/while/until, not at do: do can be on the next line (for i in 1 2\ndo)
    if (script_word_is(word, len, "if") || script_word_is(word, len, "while") || script_word_is(word, len, "until") ||
        script_word_is(word, len, "{")) {
        ++state->depth;
        return true;
    }
    if (script_word_is(word, len, "for") || script_word_is(word, len, "case")) {
        ++state->depth;
        return false; // followed by a name or a word, not a command
    }
    if (script_word_is(word, len, "fi") || script_word_is(word, len, "done") || script_word_is(word, len, "esac") ||
        script_word_is(word, len, "}")) {
        --state->depth;
        return false;
    }
    return script_word_is(word, len, "then") || script_word_is(word, len, "else") ||
           script_word_is(word, len, "elif") || script_word_is(word, len, "do") || script_word_is(word, len, "!");
}

/* script_line_scan
 * Scan one line (without its newline), updating state for quotes and constructs.
 */
[[nodiscard]]
static Line_Scan script_line_scan(const char* restrict line, size_t len, Script_State* restrict state)
{
    Line_Scan scan = {0};
    bool cmd_position = true; // the next word is a command, so it can be a keyword
    size_t word_start = 0;
    bool in_word = false;
    size_t end = len;

    for (size_t i = 0; i < len; ++i) {
        char c = line[i];

        bool opens_subst = c == '$' && i + 1 < len && line[i + 1] == '(';
        if (state->quote) {
            if (c == '\\' && (state->quote == '"' || state->quote == '$') && i + 1 < len) {
                ++i;
            }
            else if (state->quote == '"' && opens_subst) {
                subst_open(state);
                ++i;
            }
            else if (c == (state->quote == '$' ? '\'' : state->quote)) {
                state->quote = 0;
            }
            continue;
        }

        bool ansi = c == '$' && i + 1 < len && line[i + 1] == '\'';
        if (state->frames) {
            if (c == '\\') {
                ++i;
            }
            else if (opens_subst) {
                subst_open(state);
                ++i;
            }
            else if (c == '\'' || c == '"' || ansi) {
                state->quote = ansi ? '$' : c;
                i += ansi;
            }
            else if (c == '(') {
                ++state->subst;
            }
            else if (c == ')' && !--state->subst) {
                subst_close(state);
            }
            continue;
        }

        if (ansi || opens_subst) {
            if (!in_word) {
                in_word = true;
                word_start = i;
            }
            cmd_position = false;
            if (ansi) {
                state->quote = '$';
            }
            else {
                subst_open(state);
            }
            ++i;
            continue;
        }

        if (c == '\\') {
            if (i + 1 == len) { // line continuation
                scan.backslash = true;
                end = i;
                break;
            }
            if (!in_word) {
                in_word = true;
                word_start = i;
            }
            ++i;
            continue;
        }

        if (c == '\'' || c == '"') {
            if (!in_word) {
                in_word = true;
                word_start = i;
            }
            cmd_position = false; // a quoted word is never a keyword
            state->quote = c;
            continue;
        }

        if (c == '#' && !in_word) { // a comment runs to the end of the line
            end = i;
            break;
        }

        if (script_is_space(c) || script_is_separator(c)) {
            if (in_word && cmd_position) {
                cmd_position = script_keyword(line + word_start, i - word_start, state);
            }
            else if (in_word) {
                cmd_position = false;
            }
            in_word = false;
            if (script_is_separator(c)) {
                cmd_position = true;
            }
            continue;
        }

        if (!in_word) {
            in_word = true;
            word_start = i;
        }
    }

    if (in_word && cmd_position && !state->quote && !state->frames && end == len) {
        script_keyword(line + word_start, len - word_start, state);
    }

    // trailing whitespace isn't needed, except inside quotes and before a backslash continuation (it separates words)
    if (!state->quote && !state->frames && !scan.backslash) {
        while (end > 0 && script_is_space(line[end - 1])) {
            --end;
        }
    }
    scan.length = end;

    if (state->quote || state->frames || scan.backslash) {
        scan.continues = scan.backslash;
        return scan;
    }

    // what the line ends with decides whether the next line continues the command and how they're joined
    if (end >= 2 && (!memcmp(line + end - 2, "&&", 2) || !memcmp(line + end - 2, "||", 2))) {
        scan.continues = true;
        scan.joins_with_space = true;
    }
    else if (end >= 1 && (line[end - 1] == '|' || line[end - 1] == ';' || line[end - 1] == '(' ||
                          line[end - 1] == '&')) {
        scan.continues = line[end - 1] == '|';
        scan.joins_with_space = true;
    }
    else {
        size_t last_word = end;
        while (last_word > 0 && !script_is_space(line[last_word - 1]) && !script_is_separator(line[last_word - 1])) {
            --last_word;
        }
        const char* word = line + last_word;
        size_t word_len = end - last_word;
        scan.joins_with_space = script_word_is(word, word_len, "then") || script_word_is(word, word_len, "do") ||
                                script_word_is(word, word_len, "else") || script_word_is(word, word_len, "{");
    }

    return scan;
}

/* script_line_get
 * The line starting at pos, without its newline.
 * Returns: the length of the line, *next is where the line after it starts.
 */
[[nodiscard]]
static size_t script_line_get(Script* restrict script, size_t pos, size_t* restrict next)
{
    const char* start = script->source.value + pos;
    size_t remaining = script->source.length - pos;
    const char* newline = memchr(start, '\n', remaining);
    size_t len = newline ? (size_t)(newline - start) : remaining;
    *next = newline ? pos + len + 1 : script->source.length;
    return len;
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
        if (!script_is_space(line[i])) {
            return false;
        }
    }
    return true;
}

[[nodiscard]]
bool script_next(Script* restrict script, Str* restrict cmd, Arena* restrict scratch)
{
    assert(script); assert(cmd); assert(scratch);

    // skip empty and comment lines
    size_t next;
    while (script->pos < script->source.length) {
        size_t len = script_line_get(script, script->pos, &next);
        if (!script_line_is_empty(script->source.value + script->pos, len)) {
            break;
        }
        script->pos = next;
        ++script->line;
    }
    if (script->pos >= script->source.length) {
        return false;
    }

    // first pass: find where the command ends, so the output can be allocated once.
    // joining adds at most 2 characters ("; ") per line, replacing the newline.
    size_t start = script->pos;
    size_t end = start;
    size_t lines = 0;
    Script_State state = {0};
    bool complete = false;
    while (end < script->source.length) {
        size_t len = script_line_get(script, end, &next);
        Line_Scan scan = script_line_scan(script->source.value + end, len, &state);
        end = next;
        ++lines;
        if (!state.quote && !state.frames && state.depth <= 0 && !scan.continues) {
            complete = true;
            break;
        }
    }

    // second pass: join the lines
    size_t capacity = (end - start) + lines * 2 + 1;
    char* out = arena_malloc(scratch, capacity, char);
    size_t out_len = 0;
    state = (Script_State){0};
    Line_Scan prev = {.joins_with_space = true};
    bool first = true;
    for (size_t pos = start; pos < end; pos = next) {
        size_t len = script_line_get(script, pos, &next);
        const char* line = script->source.value + pos;
        bool in_quote = state.quote != 0 || state.frames > 0;
        Line_Scan scan = script_line_scan(line, len, &state);

        if (in_quote) { // a newline inside quotes or $( ) is part of the string or the command
            out[out_len++] = '\n';
        }
        else if (!scan.length && !scan.backslash) {
            continue; // empty or comment line inside a construct
        }
        else if (!first && !prev.backslash) {
            if (!prev.joins_with_space) {
                out[out_len++] = ';';
            }
            out[out_len++] = ' ';
        }

        // leading whitespace isn't needed, except inside quotes and after a backslash continuation
        size_t skip = 0;
        if (!in_quote && !prev.backslash) {
            while (skip < scan.length && script_is_space(line[skip])) {
                ++skip;
            }
        }
        memcpy(out + out_len, line + skip, scan.length - skip);
        out_len += scan.length - skip;
        prev = scan;
        first = false;
    }
    assert(out_len < capacity);
    out[out_len] = '\0';

    script->cmd_line = script->line;
    script->line += lines;
    script->pos = end;
    script->unterminated = !complete;
    *cmd = (Str){.value = out, .length = out_len + 1};
    return true;
}
