/* Copyright ncsh (C) by Alex Eski 2026 */
/* complete.c: tab completion, for ncsh and ncsh-bash */

#ifndef _DEFAULT_SOURCE
#define _DEFAULT_SOURCE
#endif /* ifndef _DEFAULT_SOURCE */
#ifndef _POSIX_C_SOURCE
#define _POSIX_C_SOURCE 200809L
#endif /* ifndef _POSIX_C_SOURCE */

#include <assert.h>
#include <ctype.h>
#include <dirent.h>
#include <fcntl.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

#include "../arena.h"
#include "../eskilib/str.h"
#include "bestline.h"
#include "complete.h"

#define COMPLETE_WORD_BREAKS "@><=;|&(:" // bash's, without the quotes and blanks
#define COMPLETE_ESCAPED " \t\n'\"\\$`&;|()<>*?[]!{}#"
#define COMPLETE_ESCAPED_IN_QUOTES "\"$`\\" // the characters a backslash is special before in double quotes

/* Candidates */

void complete_candidate_add(Candidates* restrict c, Candidate candidate, Arena* restrict a)
{
    assert(c); assert(a); assert(candidate.value.value); assert(candidate.value.length);
    if (!candidate.value.value || !candidate.value.length) {
        return;
    }

    if (c->count == c->capacity) {
        size_t capacity = c->capacity ? c->capacity * 2 : 64;
        Candidate* grown = arena_malloc(a, capacity, Candidate);
        if (c->count) {
            memcpy(grown, c->items, c->count * sizeof(Candidate));
        }
        c->items = grown;
        c->capacity = capacity;
    }
    c->items[c->count++] = candidate;
}

/* complete_dir_open
 * Open the directory part of a path, the one before its last /, with ~ expanded.
 * Returns: NULL when it can't be opened
 */
[[nodiscard]]
static DIR* complete_dir_open(const char* path, size_t dir_len, Arena scratch)
{
    if (!dir_len) {
        return opendir(".");
    }

    Str_Buffer dir = {.arena = &scratch};
    if (path[0] == '~' && path[1] == '/') {
        const char* home = getenv("HOME");
        if (!home) {
            return NULL;
        }
        sbuf_add(&dir, home, strlen(home));
        ++path;
        --dir_len;
    }
    sbuf_add(&dir, path, dir_len);
    return opendir(dir.value);
}

[[nodiscard]]
static bool complete_entry_is_dir(DIR* restrict dir, const struct dirent* restrict entry)
{
#ifdef _DIRENT_HAVE_D_TYPE
    if (entry->d_type != DT_LNK && entry->d_type != DT_UNKNOWN) {
        return entry->d_type == DT_DIR;
    }
#endif /* ifdef _DIRENT_HAVE_D_TYPE */
    struct stat sb;
    return !fstatat(dirfd(dir), entry->d_name, &sb, 0) && S_ISDIR(sb.st_mode);
}

/* complete_paths
 * Add the entries of the directory part of word that start with the rest of word. Hidden ones only when the rest starts
 * with a dot.
 */
static void complete_paths(Str word, bool dirs_only, Candidates* restrict c, Arena* restrict a)
{
    const char* slash = strrchr(word.value, '/');
    size_t dir_len = slash ? (size_t)(slash - word.value) + 1 : 0;
    const char* base = word.value + dir_len;
    size_t base_len = word.length - 1 - dir_len;

    DIR* dir = complete_dir_open(word.value, dir_len, *a);
    if (!dir) {
        return;
    }

    struct dirent* entry;
    while ((entry = readdir(dir))) {
        const char* name = entry->d_name;
        if (strncmp(name, base, base_len) || (name[0] == '.' && !base_len) || !strcmp(name, ".") ||
            !strcmp(name, "..")) {
            continue;
        }
        bool is_dir = complete_entry_is_dir(dir, entry);
        if (dirs_only && !is_dir) {
            continue;
        }

        size_t name_len = strlen(name);
        Str value = {.length = dir_len + name_len + is_dir + 1};
        value.value = arena_malloc(a, value.length, char);
        memcpy(value.value, word.value, dir_len);
        memcpy(value.value + dir_len, name, name_len);
        if (is_dir) {
            value.value[value.length - 2] = '/';
        }
        complete_candidate_add(c, (Candidate){.value = value, .is_dir = is_dir}, a);
    }
    closedir(dir);
}

/* The command being typed */

[[nodiscard]]
static bool complete_is_space(char c)
{
    return c == ' ' || c == '\t' || c == '\n';
}

/* characters that are words by themselves, like the = in --file=name */
[[nodiscard]]
static bool complete_is_break(char c, const char* breaks)
{
    return c && !complete_is_space(c) && c != '"' && c != '\'' && strchr(breaks, c);
}

/* complete_command_start
 * Find where the command at the end of the line starts: after ; | & or in $( ).
 */
[[nodiscard]]
static size_t complete_command_start(const char* line, size_t len)
{
    enum { max_depth = 32 };
    struct {
        size_t start;
        char quote;
        char opened_by;
    } outer[max_depth]; // the commands around a $( ), ( ) or ` `
    size_t depth = 0;
    size_t start = 0;
    char quote = 0;

    for (size_t i = 0; i < len; ++i) {
        char c = line[i];
        if (quote == '\'') {
            if (c == '\'') {
                quote = 0;
            }
            continue;
        }
        if (c == '\\') {
            ++i;
            continue;
        }
        if (c == '"') {
            quote = quote ? 0 : '"';
            continue;
        }

        bool substitution = c == '$' && i + 1 < len && line[i + 1] == '(';
        if (c == '`' && depth && outer[depth - 1].opened_by == '`') {
            --depth;
            start = outer[depth].start;
            quote = outer[depth].quote;
        }
        else if (substitution || c == '`' || (!quote && c == '(')) {
            if (depth < max_depth) {
                outer[depth].start = start;
                outer[depth].quote = quote;
                outer[depth].opened_by = c == '`' ? '`' : '(';
                ++depth;
            }
            i += substitution;
            quote = 0;
            start = i + 1;
        }
        else if (quote) {
            continue;
        }
        else if (c == '\'') {
            quote = '\'';
        }
        else if (c == ')') {
            if (depth && outer[depth - 1].opened_by == '(') {
                --depth;
                start = outer[depth].start;
                quote = outer[depth].quote;
            }
            else {
                start = i + 1; // a case pattern
            }
        }
        else if (c == ';' || c == '\n' || c == '|' || c == '&') {
            bool redirection = (i && (line[i - 1] == '>' || line[i - 1] == '<')) || // >& <& >|
                               (c == '&' && i + 1 < len && line[i + 1] == '>');
            if (!redirection) {
                start = i + 1;
            }
        }
    }
    return start < len ? start : len;
}

/* complete_word_end
 * Find the end of the word that starts at i: at a space, or at one of the characters in breaks (NULL without any).
 * Quotes, escaped characters and $( ) are part of the word.
 * quote: set to the quote that's still open at the end of the line and quote_start to where it is.
 */
[[nodiscard]]
static size_t complete_word_end(const char* line, size_t i, size_t len, const char* breaks, char* restrict quote,
                                size_t* restrict quote_start)
{
    size_t parens = 0;
    *quote = 0;
    for (; i < len; ++i) {
        char c = line[i];
        if (*quote == '\'') {
            if (c == '\'') {
                *quote = 0;
            }
        }
        else if (c == '\\') {
            ++i;
        }
        else if (c == '$' && i + 1 < len && line[i + 1] == '(') {
            // to the end of it, with quotes and more of them in it
            char inner = 0;
            parens = 0;
            for (++i; i < len; ++i) {
                c = line[i];
                if (inner != '\'' && c == '\\') {
                    ++i;
                }
                else if (inner) {
                    inner = c == inner ? 0 : inner;
                }
                else if (c == '\'' || c == '"') {
                    inner = c;
                }
                else if (c == '(') {
                    ++parens;
                }
                else if (c == ')' && !--parens) {
                    break;
                }
            }
        }
        else if (*quote) {
            if (c == *quote) {
                *quote = 0;
            }
        }
        else if (c == '\'' || c == '"') {
            *quote = c;
            *quote_start = i;
        }
        else if (complete_is_space(c) || (breaks && complete_is_break(c, breaks))) {
            return i;
        }
    }
    return len;
}

/* what can be before a command: NAME=value and words like if and ! */
[[nodiscard]]
static bool complete_is_command_prefix(const char* word, size_t len)
{
    static const Str prefixes[] = {Str_Init("if"),    Str_Init("then"),  Str_Init("elif"), Str_Init("else"),
                                   Str_Init("while"), Str_Init("until"), Str_Init("do"),   Str_Init("!"),
                                   Str_Init("time"),  Str_Init("{")};
    for (size_t i = 0; i < sizeof(prefixes) / sizeof(prefixes[0]); ++i) {
        if (prefixes[i].length - 1 == len && !memcmp(prefixes[i].value, word, len)) {
            return true;
        }
    }

    size_t n = 0;
    while (n < len && (isalnum((unsigned char)word[n]) || word[n] == '_')) {
        ++n;
    }
    if (!n || isdigit((unsigned char)word[0])) {
        return false;
    }
    if (n < len && word[n] == '[') {
        const char* close = memchr(word + n, ']', len - n);
        if (!close) {
            return false;
        }
        n = (size_t)(close - word) + 1;
    }
    if (n < len && word[n] == '+') {
        ++n;
    }
    return n < len && word[n] == '=';
}

Command_Line complete_split_command(Str text, const char* breaks, Arena* restrict scratch)
{
    assert(text.value); assert(text.length); assert(scratch);

    const char* line = text.value;
    size_t len = text.length - 1;
    breaks = breaks && *breaks ? breaks : COMPLETE_WORD_BREAKS;
    Command_Line c = {.start = complete_command_start(line, len)};
    size_t quote_start = 0;
    for (;;) {
        while (c.start < len && complete_is_space(line[c.start])) {
            ++c.start;
        }
        size_t end = complete_word_end(line, c.start, len, NULL, &c.quote, &quote_start);
        if (end >= len || !complete_is_command_prefix(line + c.start, end - c.start)) {
            break;
        }
        c.start = end;
    }

    c.words = arena_malloc(scratch, len - c.start + 1, Str);
    c.quote = 0;
    c.text_start = len;
    size_t i = c.start;
    while (i < len) {
        if (complete_is_space(line[i])) {
            ++i;
            continue;
        }
        size_t start = i;
        if (complete_is_break(line[i], breaks)) {
            while (i < len && complete_is_break(line[i], breaks)) {
                ++i;
            }
            c.quote = 0;
            c.text_start = len; // what's after it
        }
        else {
            i = complete_word_end(line, i, len, breaks, &c.quote, &quote_start);
            c.text_start = c.quote ? quote_start + 1 : start;
        }
        c.words[c.count++] = estrndup(line + start, i - start, scratch);
        // readline has the @ of user@host in the text
        if (!c.quote && c.text_start && line[c.text_start - 1] == '@' && c.text_start > c.start) {
            --c.text_start;
        }
    }
    if (!c.count || (len > c.start && complete_is_space(line[len - 1]) && !c.quote &&
                     !(len >= 2 && line[len - 2] == '\\'))) {
        c.words[c.count++] = Str_Lit("");
        c.text_start = len;
    }
    return c;
}

/* Completing it */

/* complete_is_escaped
 * Whether the character at i has an odd number of backslashes before it.
 */
[[nodiscard]]
static bool complete_is_escaped(const char* line, size_t i)
{
    size_t start = i;
    while (start && line[start - 1] == '\\') {
        --start;
    }
    return (i - start) % 2;
}

/* complete_variables
 * Complete $NAME or ${NAME at the cursor. text_start: set to where it starts.
 * Returns: false when there isn't one.
 */
[[nodiscard]]
static bool complete_variables(Str line, char quote, const Completion_Source* restrict source,
                               size_t* restrict text_start, Candidates* restrict c, Arena* restrict a)
{
    size_t name = line.length - 1;
    while (name && (isalnum((unsigned char)line.value[name - 1]) || line.value[name - 1] == '_')) {
        --name;
    }
    bool braces = name && line.value[name - 1] == '{';
    size_t after_dollar = name - braces;
    if (!after_dollar || line.value[after_dollar - 1] != '$' || complete_is_escaped(line.value, after_dollar - 1) ||
        quote == '\'') {
        return false;
    }
    *text_start = after_dollar - 1;

    source->variables(Str_Get(line.value + name), c, a);
    for (size_t i = 0; i < c->count; ++i) {
        Str_Buffer value = {.arena = a};
        sbuf_add(&value, "${", 1 + braces);
        sbuf_add(&value, c->items[i].value.value, c->items[i].value.length - 1);
        sbuf_add(&value, "}", braces);
        c->items[i] = (Candidate){.value = sbuf_str(&value), .is_dir = braces || quote, .as_is = true};
    }
    return true;
}

/* complete_text_unescape
 * The text at the cursor as the shell reads it: without the backslashes.
 * expansion: set to whether it has a variable or a command substitution, only the shell knows what those are.
 */
[[nodiscard]]
static Str complete_text_unescape(const char* text, char quote, bool* restrict expansion, Arena* restrict a)
{
    *expansion = false;
    Str_Buffer out = {.arena = a};
    for (; *text; ++text) {
        bool backslash = *text == '\\' && text[1] && quote != '\'';
        if (backslash && (!quote || strchr(COMPLETE_ESCAPED_IN_QUOTES, text[1]))) {
            ++text;
        }
        else if ((*text == '$' || *text == '`') && quote != '\'') {
            *expansion = true;
        }
        sbuf_add(&out, text, 1);
    }
    return sbuf_str(&out);
}

/* complete_text_escape
 * Add text to out, so that the shell reads it as it is in the quote.
 */
static void complete_text_escape(Str text, char quote, Str_Buffer* restrict out)
{
    const char* escaped = quote == '"' ? COMPLETE_ESCAPED_IN_QUOTES : quote ? "'" : COMPLETE_ESCAPED;
    for (const char* rest = text.value; *rest;) {
        size_t n = strcspn(rest, escaped);
        sbuf_add(out, rest, n);
        rest += n;
        if (!*rest) {
            break;
        }
        if (quote == '\'') {
            sbuf_add(out, "'\\''", 4); // out of the quotes and in again
        }
        else {
            sbuf_add(out, (char[]){'\\', *rest}, 2);
        }
        ++rest;
    }
}

/* Completion
 * The line, and the part of it that the candidates replace.
 */
typedef struct {
    Str line; // up to the cursor
    Str text; // what's replaced, without its backslashes
    const char* after; // the line from the cursor on
    size_t text_start;
    char quote;
} Completion;

/* complete_replace
 * The line with the candidate in it. whole: it's not just the common start of several, the quote it's in is closed and
 * it's followed by a space.
 */
[[nodiscard]]
static Str complete_replace(const Completion* restrict completion, const Candidate* restrict candidate, bool whole,
                            Arena* restrict scratch)
{
    Str_Buffer line = {.arena = scratch};
    sbuf_add(&line, completion->line.value, completion->text_start);
    if (candidate->as_is) {
        sbuf_add(&line, candidate->value.value, candidate->value.length - 1);
    }
    else {
        complete_text_escape(candidate->value, completion->quote, &line);
    }
    if (whole && !candidate->is_dir) {
        sbuf_add(&line, &completion->quote, completion->quote ? 1 : 0);
        sbuf_add(&line, " ", 1);
    }
    sbuf_add(&line, completion->after, strlen(completion->after));
    return sbuf_str(&line);
}

static void complete_add(const Completion* restrict completion, const Candidate* restrict candidate,
                         bestlineCompletions* restrict lc, Arena scratch)
{
    // the list has the names without the directory they're all in
    const char* label = candidate->value.value;
    for (const char* s = label; !candidate->as_is && *s; ++s) {
        if (*s == '/' && s[1]) {
            label = s + 1;
        }
    }
    bestlineAddCompletionLabel(lc, complete_replace(completion, candidate, true, &scratch).value, label);
}

/* complete_add_common
 * Add what all candidates start with, if that's more than the text there is. They're sorted: it's what the first and
 * the last one start with.
 */
static void complete_add_common(const Completion* restrict completion, const Candidates* restrict c,
                                bestlineCompletions* restrict lc, Arena scratch)
{
    Candidate common = c->items[0];
    const char* first = common.value.value;
    const char* last = c->items[c->count - 1].value.value;
    size_t n = 0;
    while (first[n] && first[n] == last[n]) {
        ++n;
    }
    while (n && ((unsigned char)first[n] & 0xC0) == 0x80) { // not a part of a character
        --n;
    }
    if (n <= completion->text.length - 1) {
        return;
    }

    common.value = estrndup(first, n, &scratch);
    bestlineSetCompletionCommon(lc, complete_replace(completion, &common, false, &scratch).value);
}

/* complete_sort
 * Sort the candidates and remove the ones that can't be used: duplicates, and names with a newline. Escaped, the shell
 * would remove it.
 */
static void complete_sort(Candidates* restrict c)
{
    size_t usable = 0;
    for (size_t i = 0; i < c->count; ++i) {
        if (!strchr(c->items[i].value.value, '\n')) {
            c->items[usable++] = c->items[i];
        }
    }
    c->count = usable;
    if (!usable) {
        return;
    }

    qsort(c->items, c->count, sizeof(Candidate), estrorder); // a Candidate starts with its Str
    size_t unique = 1;
    for (size_t i = 1; i < c->count; ++i) {
        if (!estrcmp(c->items[i].value, c->items[unique - 1].value)) {
            c->items[unique++] = c->items[i];
        }
    }
    c->count = unique;
}

/* whether the command only takes directories, like cd */
[[nodiscard]]
static bool complete_wants_dirs(const Completion_Source* restrict source, const Command_Line* restrict command)
{
    for (const char* const* name = source->dir_commands; name && *name; ++name) {
        if (command->count > 1 && !strcmp(command->words[0].value, *name)) {
            return true;
        }
    }
    return false;
}

/* complete_command
 * Add the commands that start with the text, files when it's empty: that would be each command there is.
 */
static void complete_command(Str text, const Completion_Source* restrict source, Candidates* restrict c,
                             Arena* restrict a)
{
    if (text.length == 1) {
        complete_paths(text, false, c, a);
        return;
    }
    source->commands(text, c, a);
    complete_programs(text, c, a);
}

/* complete_argument
 * Add the arguments that start with the text: what the shell knows about the command, or paths.
 * before: the word before the text, expansion: the text has one.
 */
static void complete_argument(const Completion* restrict completion, const Command_Line* restrict command,
                              const Completion_Source* restrict source, Str before, bool expansion,
                              Candidates* restrict c, Arena* restrict a)
{
    char before_end = before.length > 1 ? before.value[before.length - 2] : '\0';
    bool redirection = before_end == '>' || before_end == '<';
    if (command->count > 1 && !redirection && source->arguments && source->arguments(completion->line, command, c, a)) {
        return;
    }
    if (!c->count && !expansion) {
        complete_paths(completion->text, !redirection && complete_wants_dirs(source, command), c, a);
    }
}

void complete_line(const char* buf, size_t pos, const Completion_Source* restrict source,
                   bestlineCompletions* restrict lc, Arena scratch)
{
    assert(buf); assert(source); assert(source->commands); assert(source->variables); assert(lc);
    if (!buf || !source || !lc) {
        return;
    }

    const char* breaks = source->word_breaks && *source->word_breaks ? source->word_breaks : COMPLETE_WORD_BREAKS;
    size_t cursor = strnlen(buf, pos);
    Str line = estrndup(buf, cursor, &scratch);
    Command_Line command = complete_split_command(line, breaks, &scratch);

    bool expansion;
    Completion completion = {.line = line, .after = buf + cursor, .quote = command.quote};
    completion.text_start = command.text_start;
    completion.text = complete_text_unescape(line.value + command.text_start, command.quote, &expansion, &scratch);

    // the word before the text: the last one when the cursor is right after a > or =
    Str last = command.words[command.count - 1];
    bool after_break = complete_is_break(last.value[0], breaks);
    Str before = after_break ? last : command.count > 1 ? command.words[command.count - 2] : Str_Empty;
    if (!after_break && before.length && !complete_is_break(before.value[0], breaks)) {
        before = Str_Empty;
    }

    Candidates candidates = {0};
    if (complete_variables(line, command.quote, source, &completion.text_start, &candidates, &scratch)) {
        completion.text = Str_Get(line.value + completion.text_start);
    }
    else if (command.count == 1 && !after_break && !command.quote && !strchr(completion.text.value, '/')) {
        complete_command(completion.text, source, &candidates, &scratch);
    }
    else {
        complete_argument(&completion, &command, source, before, expansion, &candidates, &scratch);
    }

    complete_sort(&candidates);
    if (candidates.count > 1) {
        complete_add_common(&completion, &candidates, lc, scratch);
    }
    for (size_t i = 0; i < candidates.count; ++i) {
        complete_add(&completion, &candidates.items[i], lc, scratch);
    }
}
