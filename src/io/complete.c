/* Copyright ncsh (C) by Alex Eski 2026 */
/* complete.c: tab completion, for ncsh and ncsh-bash */

#ifndef _DEFAULT_SOURCE
#define _DEFAULT_SOURCE
#endif /* ifndef _DEFAULT_SOURCE */
#ifndef _POSIX_C_SOURCE
#define _POSIX_C_SOURCE 200809L
#endif /* ifndef _POSIX_C_SOURCE */

#include <ctype.h>
#include <dirent.h>
#include <linux/limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include "../arena.h"
#include "../defines.h"
#include "bestline.h"
#include "complete.h"

#define COMPLETE_WORD_BREAKS "@><=;|&(:" // bash's, without the quotes and blanks

/* Candidates */

[[nodiscard]]
static bool complete_needs_escape(char c)
{
    return c && strchr(" \t\n'\"\\$`&;|()<>*?[]!{}#", c);
}

char* complete_strndup(const char* s, size_t n, Arena* restrict a)
{
    char* d = arena_malloc(a, n + 1, char);
    memcpy(d, s, n);
    d[n] = '\0';
    return d;
}

void complete_candidate_add(Candidates* restrict c, const char* value, size_t len, bool is_dir, Arena* restrict a)
{
    if (c->count >= COMPLETE_MAX) {
        return;
    }
    c->items[c->count++] = (Candidate){.value = complete_strndup(value, len, a), .is_dir = is_dir, .as_is = false};
}

static int complete_candidate_cmp(const void* a, const void* b)
{
    return strcmp(((const Candidate*)a)->value, ((const Candidate*)b)->value);
}

/* commands: executables in PATH */
static void complete_programs(const char* word, size_t word_len, Candidates* restrict c, Arena* restrict a)
{
    char* path = getenv("PATH");
    if (!path) {
        return;
    }
    char* paths = complete_strndup(path, strlen(path), a);
    char full[PATH_MAX];
    for (char* dir = strtok(paths, ":"); dir; dir = strtok(NULL, ":")) {
        DIR* d = opendir(dir);
        if (!d) {
            continue;
        }
        struct dirent* ent;
        while ((ent = readdir(d)) && c->count < COMPLETE_MAX) {
            if (ent->d_name[0] == '.' || strncmp(ent->d_name, word, word_len)) {
                continue;
            }
            int n = snprintf(full, sizeof(full), "%s/%s", dir, ent->d_name);
            struct stat sb;
            if (n > 0 && (size_t)n < sizeof(full) && !stat(full, &sb) && S_ISREG(sb.st_mode) && !access(full, X_OK)) {
                complete_candidate_add(c, ent->d_name, strlen(ent->d_name), false, a);
            }
        }
        closedir(d);
    }
}

/* paths: entries of the directory part of word starting with the rest of word */
static void complete_paths(const char* word, size_t word_len, Candidates* restrict c, Arena* restrict a)
{
    const char* slash = strrchr(word, '/');
    size_t dir_part_len = slash ? (size_t)(slash - word) + 1 : 0;
    const char* base = word + dir_part_len;
    size_t base_len = word_len - dir_part_len;

    // directory to list, with ~ expanded
    char dir[PATH_MAX];
    if (!dir_part_len) {
        memcpy(dir, ".", 2);
    }
    else if (word[0] == '~' && (word[1] == '/')) {
        char* home = getenv("HOME");
        int n = snprintf(dir, sizeof(dir), "%s%.*s", home ? home : "", (int)(dir_part_len - 1), word + 1);
        if (n < 0 || (size_t)n >= sizeof(dir)) {
            return;
        }
    }
    else {
        if (dir_part_len >= sizeof(dir)) {
            return;
        }
        memcpy(dir, word, dir_part_len);
        dir[dir_part_len] = '\0';
    }

    DIR* d = opendir(dir);
    if (!d) {
        return;
    }

    char full[PATH_MAX];
    char display[PATH_MAX];
    struct dirent* ent;
    while ((ent = readdir(d)) && c->count < COMPLETE_MAX) {
        if (!strcmp(ent->d_name, ".") || !strcmp(ent->d_name, "..")) {
            continue;
        }
        if (ent->d_name[0] == '.' && base[0] != '.') {
            continue;
        }
        if (strncmp(ent->d_name, base, base_len)) {
            continue;
        }

        bool is_dir = false;
#ifdef _DIRENT_HAVE_D_TYPE
        if (ent->d_type == DT_DIR) {
            is_dir = true;
        }
        else if (ent->d_type == DT_LNK || ent->d_type == DT_UNKNOWN)
#endif /* ifdef _DIRENT_HAVE_D_TYPE */
        {
            struct stat sb;
            int n = snprintf(full, sizeof(full), "%s/%s", dir, ent->d_name);
            is_dir = n > 0 && (size_t)n < sizeof(full) && !stat(full, &sb) && S_ISDIR(sb.st_mode);
        }

        int n = snprintf(display, sizeof(display), "%.*s%s%s", (int)dir_part_len, word, ent->d_name, is_dir ? "/" : "");
        if (n > 0 && (size_t)n < sizeof(display)) {
            complete_candidate_add(c, display, (size_t)n, is_dir, a);
        }
    }
    closedir(d);
}

/* append s to out, backslash escaping characters special to bash */
static size_t complete_escape(char* restrict out, size_t out_len, size_t pos, const char* s)
{
    for (; *s && pos + 2 < out_len; ++s) {
        if (complete_needs_escape(*s)) {
            out[pos++] = '\\';
        }
        out[pos++] = *s;
    }
    out[pos] = '\0';
    return pos;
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
 * Find the end of the word that starts at i: at a space, or at one of the characters in breaks (NULL without any). Quotes, escaped
 * characters and $( ) are part of the word.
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
    static const char* const prefixes[] = {"if", "then", "elif", "else", "while", "until", "do", "!", "time", "{"};
    for (size_t i = 0; i < sizeof(prefixes) / sizeof(prefixes[0]); ++i) {
        if (strlen(prefixes[i]) == len && !memcmp(prefixes[i], word, len)) {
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

Command_Line complete_split_command(const char* line, size_t len, const char* breaks, Arena* restrict scratch)
{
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

    c.words = arena_malloc(scratch, len - c.start + 1, char*);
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
        c.words[c.count++] = complete_strndup(line + start, i - start, scratch);
        // readline has the @ of user@host in the text
        if (!c.quote && c.text_start && line[c.text_start - 1] == '@' && c.text_start > c.start) {
            --c.text_start;
        }
    }
    if (!c.count || (len > c.start && complete_is_space(line[len - 1]) && !c.quote &&
                     !(len >= 2 && line[len - 2] == '\\'))) {
        c.words[c.count++] = complete_strndup("", 0, scratch);
        c.text_start = len;
    }
    return c;
}

/* Completing it */

/* complete_variables
 * Complete $NAME or ${NAME at the cursor. text_start: set to where it starts.
 * Returns: false when there isn't one.
 */
[[nodiscard]]
static bool complete_variables(const char* line, size_t len, const Command_Line* restrict command,
                               const Completion_Source* restrict source, size_t* restrict text_start,
                               Candidates* restrict c, Arena* restrict a)
{
    size_t name = len;
    while (name && (isalnum((unsigned char)line[name - 1]) || line[name - 1] == '_')) {
        --name;
    }
    bool braces = name && line[name - 1] == '{';
    size_t dollar = name - braces;
    if (!dollar || line[dollar - 1] != '$' || (dollar >= 2 && line[dollar - 2] == '\\') || command->quote == '\'') {
        return false;
    }
    *text_start = dollar - 1;

    source->variables(line + name, len - name, c, a);
    for (size_t i = 0; i < c->count; ++i) {
        size_t value_len = strlen(c->items[i].value) + 4;
        char* value = arena_malloc(a, value_len, char);
        snprintf(value, value_len, braces ? "${%s}" : "$%s", c->items[i].value);
        c->items[i] = (Candidate){.value = value, .is_dir = braces || command->quote, .as_is = true};
    }
    return true;
}

/* complete_line_add
 * Add the line with the text from text_start to pos replaced by the candidate. whole: it's not just the common start of
 * several, the quote it's in is closed and it's followed by a space.
 */
static void complete_line_add(bestlineCompletions* lc, const char* buf, size_t text_start, size_t pos, char quote,
                              const Candidate* restrict candidate, bool whole)
{
    char line[NCSH_MAX_INPUT * 2];
    size_t value_len = strlen(candidate->value);
    if (text_start + value_len >= sizeof(line)) {
        return;
    }
    memcpy(line, buf, text_start);
    size_t n = text_start;
    if (candidate->as_is || quote) {
        memcpy(line + n, candidate->value, value_len);
        n += value_len;
    }
    else {
        n = complete_escape(line, sizeof(line), n, candidate->value);
    }
    bool end = whole && !candidate->is_dir;
    char close[] = {end ? quote : '\0', '\0'};
    int written = snprintf(line + n, sizeof(line) - n, "%s%s%s", close, end ? " " : "", buf + pos);
    if (written < 0 || (size_t)written >= sizeof(line) - n) {
        return;
    }
    if (!whole) {
        bestlineSetCompletionCommon(lc, line);
        return;
    }

    // the list has the names without the directory they're all in
    const char* label = candidate->value;
    for (const char* s = label; !candidate->as_is && *s; ++s) {
        if (*s == '/' && s[1]) {
            label = s + 1;
        }
    }
    bestlineAddCompletionLabel(lc, line, label);
}

/* whether the command only takes directories, like cd */
[[nodiscard]]
static bool complete_wants_dirs(const Completion_Source* restrict source, const Command_Line* restrict command)
{
    for (const char* const* name = source->dir_commands; name && *name; ++name) {
        if (command->count > 1 && !strcmp(command->words[0], *name)) {
            return true;
        }
    }
    return false;
}

void complete_line(const char* buf, size_t pos, const Completion_Source* restrict source,
                   bestlineCompletions* restrict lc, Arena scratch)
{
    const char* breaks = source->word_breaks && *source->word_breaks ? source->word_breaks : COMPLETE_WORD_BREAKS;
    size_t len = strlen(buf);
    size_t cursor = pos > len ? len : pos;

    Command_Line command = complete_split_command(buf, cursor, breaks, &scratch);
    size_t text_start = command.text_start;

    // the text without its backslashes
    char word[PATH_MAX];
    size_t word_len = 0;
    bool expansion = false;
    for (size_t i = text_start; i < cursor && word_len + 1 < sizeof(word); ++i) {
        if (buf[i] == '\\' && !command.quote && i + 1 < cursor) {
            ++i;
        }
        else if ((buf[i] == '$' || buf[i] == '`') && command.quote != '\'') {
            expansion = true;
        }
        word[word_len++] = buf[i];
    }
    word[word_len] = '\0';

    const char* before = command.count >= 2 ? command.words[command.count - 2] : "";
    const char* last = command.words[command.count - 1];
    bool break_word = complete_is_break(last[0], breaks);
    if (break_word) {
        before = last; // the cursor is right after it
    }
    char before_end = before[0] ? before[strlen(before) - 1] : '\0';
    bool redirection = complete_is_break(before[0], breaks) && (before_end == '>' || before_end == '<');

    Candidates* c = arena_malloc(&scratch, 1, Candidates);
    if (complete_variables(buf, cursor, &command, source, &text_start, c, &scratch)) {
        word_len = cursor - text_start;
    }
    else if (command.count == 1 && !break_word && !command.quote && !strchr(word, '/')) {
        if (word_len) {
            source->commands(word, word_len, c, &scratch);
            complete_programs(word, word_len, c, &scratch);
        }
        else {
            complete_paths(word, word_len, c, &scratch);
        }
    }
    else if (command.count == 1 || redirection || !source->arguments ||
             !source->arguments(buf, cursor, &command, c, &scratch)) {
        if (!c->count && !expansion) {
            complete_paths(word, word_len, c, &scratch);
            if (complete_wants_dirs(source, &command) && !redirection) {
                size_t dirs = 0;
                for (size_t i = 0; i < c->count; ++i) {
                    if (c->items[i].is_dir) {
                        c->items[dirs++] = c->items[i];
                    }
                }
                c->count = dirs;
            }
        }
    }

    // names with a newline: escaped, the shell would remove it
    size_t usable = 0;
    for (size_t i = 0; i < c->count; ++i) {
        if (!strchr(c->items[i].value, '\n')) {
            c->items[usable++] = c->items[i];
        }
    }
    c->count = usable;
    if (!c->count) {
        return;
    }

    qsort(c->items, c->count, sizeof(Candidate), complete_candidate_cmp);
    size_t unique = 1;
    for (size_t i = 1; i < c->count; ++i) {
        if (strcmp(c->items[i].value, c->items[unique - 1].value)) {
            c->items[unique++] = c->items[i];
        }
    }
    c->count = unique;

    if (c->count == 1) {
        complete_line_add(lc, buf, text_start, cursor, command.quote, &c->items[0], true);
        return;
    }

    // what they all start with, if it adds anything
    size_t common = strlen(c->items[0].value);
    for (size_t i = 1; i < c->count; ++i) {
        size_t j = 0;
        while (j < common && c->items[i].value[j] == c->items[0].value[j]) {
            ++j;
        }
        common = j;
    }
    while (common && ((unsigned char)c->items[0].value[common] & 0xC0) == 0x80) { // not a part of a character
        --common;
    }
    if (common > word_len) {
        Candidate prefix = c->items[0];
        prefix.value = complete_strndup(prefix.value, common, &scratch);
        complete_line_add(lc, buf, text_start, cursor, command.quote, &prefix, false);
    }

    for (size_t i = 0; i < c->count; ++i) {
        complete_line_add(lc, buf, text_start, cursor, command.quote, &c->items[i], true);
    }
}
