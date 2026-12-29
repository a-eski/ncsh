/* Copyright ncsh (C) by Alex Eski 2025 */
/* parse.c: a recursive descent parser for the shell grammar, building the syntax tree exec.c runs.
 *
 * The grammar, close to POSIX and bash:
 *   list      : and_or ((';' | '&' | newline) and_or)*
 *   and_or    : pipeline (('&&' | '||') newline* pipeline)*
 *   pipeline  : ['!'] command ('|' newline* command)*
 *   command   : simple_command | compound_command redirect* | function_definition
 *   compound  : { list } | ( list ) | if | while | until | for | case | (( expr )) | [[ expr ]]
 * Reserved words (if, then, do, ...) are only reserved where a command starts, so echo if prints if.
 */

#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "parse.h"

/* Parser
 * State while parsing one input.
 */
typedef struct {
    Lexemes* lx;
    size_t i;        // the next lexeme
    Arena* s;
    const char* err; // the first error
    bool incomplete; // the error is the end of the input: more lines would complete it
    size_t heredoc;  // the next here-document body to use
    int depth;       // nesting, limited so deeply nested input is an error, not a stack overflow
} Parser;

#define PARSE_MAX_DEPTH 200

static Node* parse_list(Parser* restrict p);
static Node* parse_command(Parser* restrict p);

[[nodiscard]]
static inline bool p_end(Parser* restrict p)
{
    return p->i >= p->lx->count || p->err;
}

[[nodiscard]]
static inline enum Token p_peek(Parser* restrict p)
{
    return p->i < p->lx->count ? (enum Token)p->lx->ops[p->i] : T_NONE;
}

[[nodiscard]]
static inline Str p_text(Parser* restrict p)
{
    return p->lx->strs[p->i];
}

/* p_is_word
 * Lexemes that are words: everything but operators.
 */
[[nodiscard]]
static bool p_is_word(enum Token tok)
{
    switch (tok) {
    case T_NONE:
    case T_O_PARAN:
    case T_C_PARAN:
    case T_SEMIC:
    case T_PIPE:
    case T_AMP:
    case T_GT:
    case T_LT:
    case T_NEWLINE:
    case T_AND_IF:
    case T_OR_IF:
    case T_DSEMI:
    case T_SEMI_AND:
    case T_DGREAT:
    case T_DLESS:
    case T_DLESSDASH:
    case T_TLESS:
    case T_GREATAND:
    case T_LESSAND:
    case T_ANDGREAT:
    case T_ANDDGREAT:
    case T_LESSGREAT:
    case T_CLOBBER:
    case T_IO_NUMBER:
    case T_ARITH:
        return false;
    default:
        return true;
    }
}

[[nodiscard]]
static bool p_is_redirection(enum Token tok)
{
    switch (tok) {
    case T_GT:
    case T_LT:
    case T_DGREAT:
    case T_DLESS:
    case T_DLESSDASH:
    case T_TLESS:
    case T_GREATAND:
    case T_LESSAND:
    case T_ANDGREAT:
    case T_ANDDGREAT:
    case T_LESSGREAT:
    case T_CLOBBER:
    case T_IO_NUMBER:
        return true;
    default:
        return false;
    }
}

/* p_is_kw
 * The next lexeme is the reserved word kw. A quoted word ("if") never is: its text has the quotes.
 */
[[nodiscard]]
static bool p_is_kw(Parser* restrict p, const char* restrict kw)
{
    if (p->err || p->i >= p->lx->count) {
        return false;
    }
    enum Token tok = p_peek(p);
    if (!p_is_word(tok)) {
        return false;
    }
    Str s = p_text(p);
    size_t len = strlen(kw);
    return s.length == len + 1 && !memcmp(s.value, kw, len);
}

/* p_error
 * A syntax error at the next lexeme. At the end of the input it means the input is incomplete.
 */
static void p_error(Parser* restrict p, const char* restrict expected)
{
    if (p->err) {
        return;
    }
    if (p->i >= p->lx->count) {
        p->incomplete = true;
        p->err = "syntax error: unexpected end of file";
        return;
    }
    Str s = p_text(p);
    const char* token = p_peek(p) == T_NEWLINE ? "newline" : s.value;
    size_t len = strlen(token) + 64 + (expected ? strlen(expected) : 0);
    char* msg = arena_malloc(p->s, len, char);
    if (expected) {
        snprintf(msg, len, "syntax error near unexpected token `%s', expected %s", token, expected);
    }
    else {
        snprintf(msg, len, "syntax error near unexpected token `%s'", token);
    }
    p->err = msg;
}

static void p_expect_kw(Parser* restrict p, const char* restrict kw)
{
    if (p->err) {
        return;
    }
    if (!p_is_kw(p, kw)) {
        size_t len = strlen(kw) + 3;
        char* expected = arena_malloc(p->s, len, char);
        snprintf(expected, len, "'%s'", kw);
        p_error(p, expected);
        return;
    }
    ++p->i;
}

static void p_skip_newlines(Parser* restrict p)
{
    while (!p->err && p_peek(p) == T_NEWLINE) {
        ++p->i;
    }
}

[[nodiscard]]
static Node* node_new(Parser* restrict p, enum Node_Type type)
{
    Node* n = arena_malloc(p->s, 1, Node);
    n->type = type;
    Lexemes* lx = p->lx;
    if (lx->lines && lx->count) {
        size_t i = p->i < lx->count ? p->i : lx->count - 1;
        n->line = (uint32_t)(lx->line_base + lx->lines[i]);
    }
    return n;
}

/* Str_Vec
 * A growable array of strings while parsing, kept NULL terminated.
 */
typedef struct {
    Str* v;
    size_t count;
    size_t cap;
} Str_Vec;

static void vec_push(Str_Vec* restrict vec, Str s, Arena* restrict a)
{
    if (vec->count + 1 >= vec->cap) {
        size_t capacity = vec->cap ? vec->cap * 2 : 8;
        Str* v = arena_malloc(a, capacity, Str);
        if (vec->count) {
            memcpy(v, vec->v, vec->count * sizeof(Str));
        }
        vec->v = v;
        vec->cap = capacity;
    }
    vec->v[vec->count++] = s;
    vec->v[vec->count] = (Str){0};
}

typedef struct {
    Node** v;
    size_t count;
    size_t cap;
} Node_Vec;

static void nvec_push(Node_Vec* restrict vec, Node* n, Arena* restrict a)
{
    if (vec->count + 1 >= vec->cap) {
        size_t capacity = vec->cap ? vec->cap * 2 : 8;
        Node** v = arena_malloc(a, capacity, Node*);
        if (vec->count) {
            memcpy(v, vec->v, vec->count * sizeof(Node*));
        }
        vec->v = v;
        vec->cap = capacity;
    }
    vec->v[vec->count++] = n;
}

[[nodiscard]]
static inline bool p_is_name_start(char c)
{
    return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || c == '_';
}

[[nodiscard]]
static inline bool p_is_name_char(char c)
{
    return p_is_name_start(c) || (c >= '0' && c <= '9');
}

/* p_is_assignment
 * NAME=value, NAME+=value, NAME[sub]=value, NAME=(...): the name has no quotes, so the = comes before any of them.
 */
[[nodiscard]]
static bool p_is_assignment(Str s)
{
    size_t len = s.length ? s.length - 1 : 0;
    if (!len || !p_is_name_start(s.value[0])) {
        return false;
    }
    size_t i = 1;
    while (i < len && p_is_name_char(s.value[i])) {
        ++i;
    }
    if (i < len && s.value[i] == '[') {
        int depth = 0;
        for (++i; i < len; ++i) {
            if (s.value[i] == '[') {
                ++depth;
            }
            else if (s.value[i] == ']' && !depth--) {
                break;
            }
        }
        if (i >= len) {
            return false;
        }
        ++i;
    }
    if (i < len && s.value[i] == '+') {
        ++i;
    }
    return i < len && s.value[i] == '=';
}

[[nodiscard]]
static bool p_is_name(Str s)
{
    if (s.length < 2 || !p_is_name_start(s.value[0])) {
        return false;
    }
    for (size_t i = 1; i + 1 < s.length; ++i) {
        if (!p_is_name_char(s.value[i])) {
            return false;
        }
    }
    return true;
}

/* p_at_list_end
 * Where a list stops: the end, ), ;;, or a reserved word that closes or continues a compound command.
 */
[[nodiscard]]
static bool p_at_list_end(Parser* restrict p)
{
    if (p_end(p)) {
        return true;
    }
    enum Token tok = p_peek(p);
    if (tok == T_C_PARAN || tok == T_DSEMI || tok == T_SEMI_AND) {
        return true;
    }
    static const char* closers[] = {"then", "elif", "else", "fi", "do", "done", "esac", "}"};
    for (size_t i = 0; i < sizeof(closers) / sizeof(closers[0]); ++i) {
        if (p_is_kw(p, closers[i])) {
            return true;
        }
    }
    return false;
}

/* parse_redirect
 * [n]op word. Returns NULL on an error.
 */
[[nodiscard]]
static Redir* parse_redirect(Parser* restrict p)
{
    int fd = -1;
    if (p_peek(p) == T_IO_NUMBER) {
        fd = atoi(p_text(p).value);
        ++p->i;
        if (!p_is_redirection(p_peek(p)) || p_peek(p) == T_IO_NUMBER) {
            p_error(p, NULL);
            return NULL;
        }
    }
    enum Token op = p_peek(p);
    ++p->i;
    if (!p->err && p->i >= p->lx->count) { // like bash: a syntax error, more lines wouldn't be read for it
        p->err = "syntax error near unexpected token `newline'";
        return NULL;
    }
    if (p_end(p) || !p_is_word(p_peek(p))) {
        p_error(p, "a file name after the redirection");
        return NULL;
    }

    Redir* r = arena_malloc(p->s, 1, Redir);
    r->target = p_text(p);
    ++p->i;
    switch (op) {
    case T_LT: r->type = R_IN; break;
    case T_GT: r->type = R_OUT; break;
    case T_DGREAT: r->type = R_APPEND; break;
    case T_CLOBBER: r->type = R_CLOBBER; break;
    case T_LESSGREAT: r->type = R_INOUT; break;
    case T_LESSAND: r->type = R_DUP_IN; break;
    case T_GREATAND: r->type = R_DUP_OUT; break;
    case T_ANDGREAT: r->type = R_OUT_ERR; break;
    case T_ANDDGREAT: r->type = R_APPEND_ERR; break;
    case T_TLESS: r->type = R_HERESTRING; break;
    default: { // << and <<-: the lexer read the body
        r->type = R_HEREDOC;
        if (p->heredoc < p->lx->heredocs_count) {
            Heredoc* h = &p->lx->heredocs[p->heredoc++];
            r->target = h->body;
            r->quoted = h->quoted;
        }
        else {
            r->target = Str_Lit("");
        }
        break;
    }
    }
    if (fd < 0) {
        bool input = r->type == R_IN || r->type == R_INOUT || r->type == R_DUP_IN || r->type == R_HEREDOC ||
                     r->type == R_HERESTRING;
        fd = input ? 0 : 1;
    }
    r->fd = fd;
    return r;
}

/* parse_redirects
 * Redirections after a compound command: if ...; fi > out.txt
 */
static void parse_redirects(Parser* restrict p, Node* restrict n)
{
    Redir** tail = &n->redirs;
    while (*tail) {
        tail = &(*tail)->next;
    }
    while (!p_end(p) && p_is_redirection(p_peek(p))) {
        Redir* r = parse_redirect(p);
        if (!r) {
            return;
        }
        *tail = r;
        tail = &r->next;
    }
}

[[nodiscard]]
static Node* parse_simple(Parser* restrict p)
{
    Node* n = node_new(p, N_CMD);
    Str_Vec words = {0};
    Str_Vec assigns = {0};
    Redir** tail = &n->redirs;

    while (!p_end(p)) {
        enum Token tok = p_peek(p);
        if (p_is_redirection(tok)) {
            Redir* r = parse_redirect(p);
            if (!r) {
                return NULL;
            }
            *tail = r;
            tail = &r->next;
            continue;
        }
        if (!p_is_word(tok)) {
            break;
        }
        Str s = p_text(p);
        if (!words.count && p_is_assignment(s)) {
            vec_push(&assigns, s, p->s);
        }
        else {
            vec_push(&words, s, p->s);
        }
        ++p->i;
    }

    if (!words.count && !assigns.count && !n->redirs) {
        p_error(p, NULL);
        return NULL;
    }
    n->cmd.words = words.v;
    n->cmd.count = words.count;
    n->cmd.assigns = assigns.v;
    n->cmd.assigns_count = assigns.count;
    return n;
}

/* parse_body
 * A list that must have at least one command: the bodies of if, while, for ...
 */
[[nodiscard]]
static Node* parse_body(Parser* restrict p)
{
    p_skip_newlines(p);
    if (p_at_list_end(p)) {
        p_error(p, NULL);
        return NULL;
    }
    return parse_list(p);
}

[[nodiscard]]
static Node* parse_if(Parser* restrict p)
{
    ++p->i; // if or elif
    Node* n = node_new(p, N_IF);
    n->if_.cond = parse_body(p);
    p_expect_kw(p, "then");
    n->if_.then = parse_body(p);
    if (p->err) {
        return NULL;
    }
    if (p_is_kw(p, "elif")) {
        n->if_.els = parse_if(p); // reads up to and including the fi
        return p->err ? NULL : n;
    }
    if (p_is_kw(p, "else")) {
        ++p->i;
        n->if_.els = parse_body(p);
    }
    p_expect_kw(p, "fi");
    return p->err ? NULL : n;
}

[[nodiscard]]
static Node* parse_do_done(Parser* restrict p)
{
    p_skip_newlines(p);
    p_expect_kw(p, "do");
    Node* body = parse_body(p);
    p_expect_kw(p, "done");
    return p->err ? NULL : body;
}

[[nodiscard]]
static Node* parse_while(Parser* restrict p, enum Node_Type type)
{
    ++p->i;
    Node* n = node_new(p, type);
    n->loop.cond = parse_body(p);
    n->loop.body = parse_do_done(p);
    return p->err ? NULL : n;
}

/* arith_part
 * The next part of for (( init; cond; step )), up to a ; that isn't in parentheses or quotes.
 */
[[nodiscard]]
static Str arith_part(Str expr, size_t* restrict pos, bool* restrict found_semicolon, Arena* restrict s)
{
    size_t len = expr.length ? expr.length - 1 : 0;
    size_t start = *pos;
    int depth = 0;
    char quote = 0;
    size_t i = start;
    for (; i < len; ++i) {
        char c = expr.value[i];
        if (quote) {
            if (c == '\\' && quote != '\'') {
                ++i;
            }
            else if (c == quote) {
                quote = 0;
            }
        }
        else if (c == '\'' || c == '"' || c == '`') {
            quote = c;
        }
        else if (c == '(') {
            ++depth;
        }
        else if (c == ')') {
            --depth;
        }
        else if (c == ';' && depth <= 0) {
            break;
        }
    }
    *found_semicolon = i < len;
    *pos = i < len ? i + 1 : len;

    Str part = {.value = arena_malloc(s, i - start + 1, char), .length = i - start + 1};
    memcpy(part.value, expr.value + start, i - start);
    return part;
}

[[nodiscard]]
static bool arith_is_blank(Str part)
{
    for (size_t i = 0; i + 1 < part.length; ++i) {
        if (part.value[i] != ' ' && part.value[i] != '\t' && part.value[i] != '\n') {
            return false;
        }
    }
    return true;
}

[[nodiscard]]
static Node* parse_for(Parser* restrict p)
{
    ++p->i;
    if (p_peek(p) == T_ARITH) { // for ((init; cond; step))
        Str expr = p_text(p);
        ++p->i;
        Node* n = node_new(p, N_FOR_ARITH);
        size_t pos = 0;
        bool after_init, after_cond, extra;
        n->for_arith.init = arith_part(expr, &pos, &after_init, p->s);
        n->for_arith.cond = arith_part(expr, &pos, &after_cond, p->s);
        n->for_arith.step = arith_part(expr, &pos, &extra, p->s);
        if (!after_init || !after_cond || extra) {
            p->err = "syntax error in for (( )): expected (( init; condition; increment ))";
            return NULL;
        }
        if (arith_is_blank(n->for_arith.cond)) {
            n->for_arith.cond = Str_Lit("1");
        }
        if (p_peek(p) == T_SEMIC) {
            ++p->i;
        }
        n->for_arith.body = parse_do_done(p);
        return p->err ? NULL : n;
    }

    if (p_end(p) || !p_is_word(p_peek(p)) || !p_is_name(p_text(p))) {
        p_error(p, "a variable name after for");
        return NULL;
    }
    Node* n = node_new(p, N_FOR);
    n->for_.name = p_text(p);
    ++p->i;
    p_skip_newlines(p);

    if (p_is_kw(p, "in")) {
        ++p->i;
        n->for_.has_in = true;
        Str_Vec words = {0};
        while (!p_end(p) && p_is_word(p_peek(p))) {
            vec_push(&words, p_text(p), p->s);
            ++p->i;
        }
        n->for_.words = words.v;
        n->for_.count = words.count;
        if (p_peek(p) != T_SEMIC && p_peek(p) != T_NEWLINE) {
            p_error(p, "';' or a newline before do");
            return NULL;
        }
        ++p->i;
    }
    else if (p_peek(p) == T_SEMIC) {
        ++p->i;
    }
    n->for_.body = parse_do_done(p);
    return p->err ? NULL : n;
}

[[nodiscard]]
static Node* parse_case(Parser* restrict p)
{
    ++p->i;
    if (p_end(p) || !p_is_word(p_peek(p))) {
        p_error(p, "a word after case");
        return NULL;
    }
    Node* n = node_new(p, N_CASE);
    n->case_.word = p_text(p);
    ++p->i;
    p_skip_newlines(p);
    p_expect_kw(p, "in");
    p_skip_newlines(p);

    size_t capacity = 0;
    while (!p->err && !p_is_kw(p, "esac")) {
        if (p_end(p)) {
            p_error(p, "'esac'");
            return NULL;
        }
        if (p_peek(p) == T_O_PARAN) {
            ++p->i;
        }
        Str_Vec patterns = {0};
        while (true) {
            if (p_end(p) || !p_is_word(p_peek(p))) {
                p_error(p, "a pattern");
                return NULL;
            }
            vec_push(&patterns, p_text(p), p->s);
            ++p->i;
            if (p_peek(p) != T_PIPE) {
                break;
            }
            ++p->i;
        }
        if (p_peek(p) != T_C_PARAN) {
            p_error(p, "')' after the pattern");
            return NULL;
        }
        ++p->i;

        if (n->case_.count + 1 >= capacity) {
            capacity = capacity ? capacity * 2 : 8;
            Case_Item* items = arena_malloc(p->s, capacity, Case_Item);
            if (n->case_.count) {
                memcpy(items, n->case_.items, n->case_.count * sizeof(Case_Item));
            }
            n->case_.items = items;
        }
        Case_Item* item = &n->case_.items[n->case_.count++];
        item->patterns = patterns.v;
        item->count = patterns.count;
        p_skip_newlines(p);
        item->body = p_at_list_end(p) ? NULL : parse_list(p);
        if (p->err) {
            return NULL;
        }

        if (p_peek(p) == T_DSEMI) { // ;; or ;;&
            ++p->i;
            if (p_peek(p) == T_AMP) {
                ++p->i;
                item->end = CASE_CONTINUE;
            }
        }
        else if (p_peek(p) == T_SEMI_AND) { // ;&
            ++p->i;
            item->end = CASE_FALLTHROUGH;
        }
        else if (!p_is_kw(p, "esac")) {
            p_error(p, "';;' or 'esac'");
            return NULL;
        }
        p_skip_newlines(p);
    }
    p_expect_kw(p, "esac");
    return p->err ? NULL : n;
}

/* parse_cond
 * [[ expr ]]: the words up to ]], operators included as words. Evaluated by exec.c, without field splitting.
 */
[[nodiscard]]
static Node* parse_cond(Parser* restrict p)
{
    ++p->i;
    Node* n = node_new(p, N_COND);
    Str_Vec words = {0};
    while (!p_is_kw(p, "]]")) {
        if (p_end(p)) {
            p_error(p, "']]'");
            return NULL;
        }
        enum Token tok = p_peek(p);
        if (tok == T_NEWLINE) {
            ++p->i;
            continue;
        }
        if (tok == T_SEMIC || tok == T_PIPE || tok == T_AMP || tok == T_DSEMI || tok == T_SEMI_AND || tok == T_ARITH) {
            p_error(p, NULL);
            return NULL;
        }
        vec_push(&words, p_text(p), p->s);
        ++p->i;
    }
    ++p->i;
    if (!words.count) {
        p->err = "syntax error: empty [[ ]]";
        return NULL;
    }
    n->cond.words = words.v;
    n->cond.count = words.count;
    return n;
}

[[nodiscard]]
static Node* parse_function_body(Parser* restrict p, Str name)
{
    p_skip_newlines(p);
    Node* n = node_new(p, N_FUNC);
    n->func.name = name;
    if (!p_is_kw(p, "{") && p_peek(p) != T_O_PARAN && !p_is_kw(p, "if") && !p_is_kw(p, "while") &&
        !p_is_kw(p, "until") && !p_is_kw(p, "for") && !p_is_kw(p, "case") && !p_is_kw(p, "[[") &&
        p_peek(p) != T_ARITH) {
        p_error(p, "a compound command like { ...; } for the function body");
        return NULL;
    }
    n->func.body = parse_command(p);
    return p->err ? NULL : n;
}

[[nodiscard]]
static bool p_is_closer(Parser* restrict p)
{
    static const char* words[] = {"then", "else", "elif", "fi", "do", "done", "esac", "}", "in"};
    for (size_t i = 0; i < sizeof(words) / sizeof(words[0]); ++i) {
        if (p_is_kw(p, words[i])) {
            return true;
        }
    }
    return false;
}

[[nodiscard]]
static Node* parse_compound(Parser* restrict p)
{
    enum Token tok = p_peek(p);
    if (tok == T_O_PARAN) {
        ++p->i;
        Node* n = node_new(p, N_SUBSHELL);
        n->one.child = parse_body(p);
        if (!p->err && p_peek(p) != T_C_PARAN) {
            p_error(p, "')'");
        }
        ++p->i;
        return n;
    }
    if (tok == T_ARITH) {
        Node* n = node_new(p, N_ARITH);
        n->arith.expr = p_text(p);
        ++p->i;
        return n;
    }
    if (p_is_kw(p, "{")) {
        ++p->i;
        Node* n = node_new(p, N_GROUP);
        n->one.child = parse_body(p);
        p_expect_kw(p, "}");
        return n;
    }
    if (p_is_kw(p, "if")) {
        return parse_if(p);
    }
    if (p_is_kw(p, "while")) {
        return parse_while(p, N_WHILE);
    }
    if (p_is_kw(p, "until")) {
        return parse_while(p, N_UNTIL);
    }
    if (p_is_kw(p, "for")) {
        return parse_for(p);
    }
    if (p_is_kw(p, "case")) {
        return parse_case(p);
    }
    if (p_is_kw(p, "[[")) {
        return parse_cond(p);
    }
    return NULL;
}

[[nodiscard]]
static Node* parse_command(Parser* restrict p)
{
    if (++p->depth > PARSE_MAX_DEPTH) {
        p->err = "syntax error: nested too deeply";
        return NULL;
    }

    Node* n = NULL;
    enum Token tok = p_peek(p);
    if (p_is_kw(p, "function")) { // function name [()] body
        ++p->i;
        if (p_end(p) || !p_is_word(p_peek(p))) {
            p_error(p, "a function name");
        }
        else {
            Str name = p_text(p);
            ++p->i;
            if (p_peek(p) == T_O_PARAN && p->i + 1 < p->lx->count && p->lx->ops[p->i + 1] == T_C_PARAN) {
                p->i += 2;
            }
            n = parse_function_body(p, name);
        }
    }
    else if (p_is_word(tok) && tok != T_WORD && !p_is_closer(p) && p->i + 1 < p->lx->count &&
             p->lx->ops[p->i + 1] == T_O_PARAN) { // name ( ) body
        Str name = p_text(p);
        p->i += 2;
        if (p_peek(p) != T_C_PARAN) {
            p_error(p, "')' after the function name");
        }
        else {
            ++p->i;
            n = parse_function_body(p, name);
        }
    }
    else if (p_is_closer(p)) {
        p_error(p, NULL);
    }
    else {
        n = parse_compound(p);
        if (n) {
            if (!p->err) {
                parse_redirects(p, n);
            }
        }
        else if (!p->err) {
            n = parse_simple(p);
        }
    }

    --p->depth;
    return p->err ? NULL : n;
}

[[nodiscard]]
static Node* parse_pipeline(Parser* restrict p)
{
    bool negate = false;
    while (p_is_kw(p, "!")) {
        negate = !negate;
        ++p->i;
    }

    Node* first = parse_command(p);
    if (!first) {
        return NULL;
    }
    Node* n = first;
    if (p_peek(p) == T_PIPE) {
        Node_Vec items = {0};
        nvec_push(&items, first, p->s);
        while (!p->err && p_peek(p) == T_PIPE) {
            ++p->i;
            p_skip_newlines(p);
            Node* cmd = parse_command(p);
            if (!cmd) {
                return NULL;
            }
            nvec_push(&items, cmd, p->s);
        }
        n = node_new(p, N_PIPE);
        n->list.items = items.v;
        n->list.count = items.count;
    }

    if (negate) {
        Node* not = node_new(p, N_NOT);
        not->one.child = n;
        n = not;
    }
    return n;
}

[[nodiscard]]
static Node* parse_and_or(Parser* restrict p)
{
    Node* left = parse_pipeline(p);
    while (left && !p->err && (p_peek(p) == T_AND_IF || p_peek(p) == T_OR_IF)) {
        enum Node_Type type = p_peek(p) == T_AND_IF ? N_AND : N_OR;
        ++p->i;
        p_skip_newlines(p);
        Node* right = parse_pipeline(p);
        if (!right) {
            return NULL;
        }
        Node* n = node_new(p, type);
        n->bin.left = left;
        n->bin.right = right;
        left = n;
    }
    return p->err ? NULL : left;
}

/* parse_list
 * Commands separated by ; & and newlines, up to the end of the list (see p_at_list_end).
 */
static Node* parse_list(Parser* restrict p)
{
    Node_Vec items = {0};
    p_skip_newlines(p);
    while (!p_at_list_end(p)) {
        Node* n = parse_and_or(p);
        if (!n) {
            return NULL;
        }
        enum Token tok = p_peek(p);
        if (tok == T_AMP) {
            Node* bg = node_new(p, N_BG);
            bg->one.child = n;
            n = bg;
            ++p->i;
        }
        else if (tok == T_SEMIC || tok == T_NEWLINE) {
            ++p->i;
        }
        else if (!p_at_list_end(p)) {
            p_error(p, NULL);
            return NULL;
        }
        nvec_push(&items, n, p->s);
        p_skip_newlines(p);
    }
    if (p->err) {
        return NULL;
    }
    if (items.count == 1) {
        return items.v[0];
    }
    Node* list = node_new(p, N_LIST);
    list->list.items = items.v;
    list->list.count = items.count;
    return list;
}

Parser_Output parse(Lexemes* restrict lexemes, Arena* restrict scratch)
{
    assert(lexemes); assert(scratch);
    Parser p = {.lx = lexemes, .s = scratch};

    p_skip_newlines(&p);
    if (p_end(&p)) {
        if (lexemes->incomplete) {
            return (Parser_Output){.parser_errno = PE_INCOMPLETE, .msg = "syntax error: unexpected end of file"};
        }
        return (Parser_Output){.parser_errno = PE_NOTHING};
    }

    Node* root = parse_list(&p);
    if (!p.err && !p_end(&p)) {
        p_error(&p, NULL); // a closer like fi or ) without its opener
    }
    if (!p.err && lexemes->incomplete) { // an unterminated quote: the lexer stopped in the middle of a word
        p.incomplete = true;
        p.err = "syntax error: unexpected end of file";
    }
    if (p.err) {
        return (Parser_Output){.parser_errno = p.incomplete ? PE_INCOMPLETE : PE_SYNTAX, .msg = p.err};
    }
    if (!root) {
        return (Parser_Output){.parser_errno = PE_NOTHING};
    }
    return (Parser_Output){.root = root};
}

/* AST copies, for function definitions */

[[nodiscard]]
static Str str_copy(Str s, Arena* restrict a)
{
    if (!s.value) {
        return s;
    }
    char* v = arena_malloc(a, s.length, char);
    memcpy(v, s.value, s.length);
    return (Str){.value = v, .length = s.length};
}

[[nodiscard]]
static Str* strs_copy(Str* strs, size_t count, Arena* restrict a)
{
    if (!strs) {
        return NULL;
    }
    Str* v = arena_malloc(a, count + 1, Str);
    for (size_t i = 0; i < count; ++i) {
        v[i] = str_copy(strs[i], a);
    }
    return v;
}

Node* ast_copy(Node* restrict node, Arena* restrict arena)
{
    if (!node) {
        return NULL;
    }
    Node* n = arena_malloc(arena, 1, Node);
    *n = *node;

    n->redirs = NULL;
    Redir** tail = &n->redirs;
    for (Redir* r = node->redirs; r; r = r->next) {
        Redir* c = arena_malloc(arena, 1, Redir);
        *c = *r;
        c->target = str_copy(r->target, arena);
        c->next = NULL;
        *tail = c;
        tail = &c->next;
    }

    switch (node->type) {
    case N_CMD:
        n->cmd.words = strs_copy(node->cmd.words, node->cmd.count, arena);
        n->cmd.assigns = strs_copy(node->cmd.assigns, node->cmd.assigns_count, arena);
        break;
    case N_PIPE:
    case N_LIST:
        n->list.items = arena_malloc(arena, node->list.count, Node*);
        for (size_t i = 0; i < node->list.count; ++i) {
            n->list.items[i] = ast_copy(node->list.items[i], arena);
        }
        break;
    case N_AND:
    case N_OR:
        n->bin.left = ast_copy(node->bin.left, arena);
        n->bin.right = ast_copy(node->bin.right, arena);
        break;
    case N_NOT:
    case N_BG:
    case N_GROUP:
    case N_SUBSHELL:
        n->one.child = ast_copy(node->one.child, arena);
        break;
    case N_IF:
        n->if_.cond = ast_copy(node->if_.cond, arena);
        n->if_.then = ast_copy(node->if_.then, arena);
        n->if_.els = ast_copy(node->if_.els, arena);
        break;
    case N_WHILE:
    case N_UNTIL:
        n->loop.cond = ast_copy(node->loop.cond, arena);
        n->loop.body = ast_copy(node->loop.body, arena);
        break;
    case N_FOR:
        n->for_.name = str_copy(node->for_.name, arena);
        n->for_.words = strs_copy(node->for_.words, node->for_.count, arena);
        n->for_.body = ast_copy(node->for_.body, arena);
        break;
    case N_FOR_ARITH:
        n->for_arith.init = str_copy(node->for_arith.init, arena);
        n->for_arith.cond = str_copy(node->for_arith.cond, arena);
        n->for_arith.step = str_copy(node->for_arith.step, arena);
        n->for_arith.body = ast_copy(node->for_arith.body, arena);
        break;
    case N_ARITH:
        n->arith.expr = str_copy(node->arith.expr, arena);
        break;
    case N_CASE:
        n->case_.word = str_copy(node->case_.word, arena);
        n->case_.items = arena_malloc(arena, node->case_.count + 1, Case_Item);
        for (size_t i = 0; i < node->case_.count; ++i) {
            Case_Item* src = &node->case_.items[i];
            n->case_.items[i] = (Case_Item){.patterns = strs_copy(src->patterns, src->count, arena),
                                            .count = src->count,
                                            .body = ast_copy(src->body, arena),
                                            .end = src->end};
        }
        break;
    case N_COND:
        n->cond.words = strs_copy(node->cond.words, node->cond.count, arena);
        break;
    case N_FUNC:
        n->func.name = str_copy(node->func.name, arena);
        n->func.body = ast_copy(node->func.body, arena);
        break;
    }
    return n;
}

/* AST text, for jobs and type */

typedef struct {
    char* buf;
    size_t len;
    size_t cap;
    Arena* a;
} Text;

static void text_add(Text* restrict t, const char* restrict s, size_t n)
{
    if (t->len + n + 1 > t->cap) {
        size_t capacity = t->cap ? t->cap * 2 : 128;
        while (capacity < t->len + n + 1) {
            capacity *= 2;
        }
        char* grown = arena_malloc(t->a, capacity, char);
        if (t->len) {
            memcpy(grown, t->buf, t->len);
        }
        t->buf = grown;
        t->cap = capacity;
    }
    memcpy(t->buf + t->len, s, n);
    t->len += n;
    t->buf[t->len] = 0;
}

static void text_str(Text* restrict t, const char* restrict s)
{
    text_add(t, s, strlen(s));
}

static void text_node(Text* restrict t, Node* restrict n, int depth);

static void text_redirs(Text* restrict t, Redir* restrict r)
{
    static const char* ops[] = {"<", ">", ">>", ">|", "<>", "<&", ">&", "&>", "&>>", "<<", "<<<"};
    for (; r; r = r->next) {
        text_str(t, " ");
        bool input = r->type == R_IN || r->type == R_INOUT || r->type == R_DUP_IN || r->type == R_HEREDOC ||
                     r->type == R_HERESTRING;
        if (r->type != R_OUT_ERR && r->type != R_APPEND_ERR && r->fd != (input ? 0 : 1)) {
            char fd[16];
            snprintf(fd, sizeof(fd), "%d", r->fd);
            text_str(t, fd);
        }
        text_str(t, ops[r->type]);
        if (r->type != R_DUP_IN && r->type != R_DUP_OUT) { // like bash: > out, but 2>&1
            text_str(t, " ");
        }
        text_str(t, r->type == R_HEREDOC ? (r->quoted ? "'EOF'" : "EOF") : r->target.value);
    }
}

static void text_words(Text* restrict t, Str* restrict words, size_t count, bool* restrict first)
{
    for (size_t i = 0; i < count; ++i) {
        if (!*first) {
            text_str(t, " ");
        }
        *first = false;
        text_str(t, words[i].value);
    }
}

/* text_body
 * A list inside a compound command, each command followed by ; (or & for a background one).
 */
static void text_body(Text* restrict t, Node* restrict n, int depth)
{
    if (n && n->type == N_LIST) {
        for (size_t i = 0; i < n->list.count; ++i) {
            text_node(t, n->list.items[i], depth + 1);
            text_str(t, n->list.items[i]->type == N_BG ? " " : "; ");
        }
        return;
    }
    text_node(t, n, depth + 1);
    text_str(t, n && n->type == N_BG ? " " : "; ");
}

static void text_node(Text* restrict t, Node* restrict n, int depth)
{
    if (!n || depth > 100) {
        return;
    }
    switch (n->type) {
    case N_CMD: {
        bool first = true;
        text_words(t, n->cmd.assigns, n->cmd.assigns_count, &first);
        text_words(t, n->cmd.words, n->cmd.count, &first);
        text_redirs(t, n->redirs);
        return;
    }
    case N_PIPE:
        for (size_t i = 0; i < n->list.count; ++i) {
            if (i) {
                text_str(t, " | ");
            }
            text_node(t, n->list.items[i], depth + 1);
        }
        return;
    case N_AND:
    case N_OR:
        text_node(t, n->bin.left, depth + 1);
        text_str(t, n->type == N_AND ? " && " : " || ");
        text_node(t, n->bin.right, depth + 1);
        return;
    case N_NOT:
        text_str(t, "! ");
        text_node(t, n->one.child, depth + 1);
        return;
    case N_LIST:
        for (size_t i = 0; i < n->list.count; ++i) {
            if (i) {
                text_str(t, n->list.items[i - 1]->type == N_BG ? " " : "; ");
            }
            text_node(t, n->list.items[i], depth + 1);
        }
        return;
    case N_BG:
        text_node(t, n->one.child, depth + 1);
        text_str(t, " &");
        return;
    case N_IF:
        text_str(t, "if ");
        text_body(t, n->if_.cond, depth);
        text_str(t, "then ");
        text_body(t, n->if_.then, depth);
        while (n->if_.els && n->if_.els->type == N_IF && !n->if_.els->redirs) { // elif
            n = n->if_.els;
            text_str(t, "elif ");
            text_body(t, n->if_.cond, depth);
            text_str(t, "then ");
            text_body(t, n->if_.then, depth);
        }
        if (n->if_.els) {
            text_str(t, "else ");
            text_body(t, n->if_.els, depth);
        }
        text_str(t, "fi");
        break;
    case N_WHILE:
    case N_UNTIL:
        text_str(t, n->type == N_WHILE ? "while " : "until ");
        text_body(t, n->loop.cond, depth);
        text_str(t, "do ");
        text_body(t, n->loop.body, depth);
        text_str(t, "done");
        break;
    case N_FOR: {
        text_str(t, "for ");
        text_str(t, n->for_.name.value);
        if (n->for_.has_in) {
            text_str(t, " in");
            for (size_t i = 0; i < n->for_.count; ++i) {
                text_str(t, " ");
                text_str(t, n->for_.words[i].value);
            }
        }
        text_str(t, "; do ");
        text_body(t, n->for_.body, depth);
        text_str(t, "done");
        break;
    }
    case N_FOR_ARITH:
        text_str(t, "for ((");
        text_str(t, n->for_arith.init.value);
        text_str(t, ";");
        text_str(t, n->for_arith.cond.value);
        text_str(t, ";");
        text_str(t, n->for_arith.step.value);
        text_str(t, ")); do ");
        text_body(t, n->for_arith.body, depth);
        text_str(t, "done");
        break;
    case N_CASE:
        text_str(t, "case ");
        text_str(t, n->case_.word.value);
        text_str(t, " in ");
        for (size_t i = 0; i < n->case_.count; ++i) {
            Case_Item* item = &n->case_.items[i];
            for (size_t p = 0; p < item->count; ++p) {
                if (p) {
                    text_str(t, " | ");
                }
                text_str(t, item->patterns[p].value);
            }
            text_str(t, ") ");
            if (item->body) {
                text_node(t, item->body, depth + 1);
            }
            text_str(t, item->end == CASE_BREAK ? ";; " : item->end == CASE_FALLTHROUGH ? ";& " : ";;& ");
        }
        text_str(t, "esac");
        break;
    case N_GROUP:
        text_str(t, "{ ");
        text_body(t, n->one.child, depth);
        text_str(t, "}");
        break;
    case N_SUBSHELL:
        text_str(t, "(");
        text_node(t, n->one.child, depth + 1);
        text_str(t, ")");
        break;
    case N_ARITH:
        text_str(t, "((");
        text_str(t, n->arith.expr.value);
        text_str(t, "))");
        break;
    case N_COND: {
        text_str(t, "[[");
        for (size_t i = 0; i < n->cond.count; ++i) {
            text_str(t, " ");
            text_str(t, n->cond.words[i].value);
        }
        text_str(t, " ]]");
        break;
    }
    case N_FUNC:
        text_str(t, n->func.name.value);
        text_str(t, " () ");
        text_node(t, n->func.body, depth + 1);
        return; // the body has its own redirections
    }
    text_redirs(t, n->redirs);
}

char* ast_text(Node* restrict node, Arena* restrict arena)
{
    Text t = {.a = arena};
    text_add(&t, "", 0);
    text_node(&t, node, 0);
    return t.buf;
}
