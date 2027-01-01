/* Copyright ncsh (C) by Alex Eski 2025 */
/* parse.h: the parser builds a syntax tree (AST) from the lexer's output, exec.c runs it. */

#pragma once

#include "lex.h"

/* Redir_Type
 * Redirections, on a simple command or on a compound command (if ... fi > out.txt).
 */
enum Redir_Type : uint8_t {
    R_IN,         // [n]<file
    R_OUT,        // [n]>file
    R_APPEND,     // [n]>>file
    R_CLOBBER,    // [n]>|file
    R_INOUT,      // [n]<>file
    R_DUP_IN,     // [n]<&m, [n]<&-
    R_DUP_OUT,    // [n]>&m, [n]>&-
    R_OUT_ERR,    // &>file
    R_APPEND_ERR, // &>>file
    R_HEREDOC,    // [n]<<EOF, [n]<<-EOF: target is the body
    R_HERESTRING, // [n]<<<word
};

typedef struct Redir Redir;
struct Redir {
    enum Redir_Type type;
    bool quoted; // a here-document whose delimiter was quoted: the body isn't expanded
    int fd;      // the file descriptor redirected
    Str var;     // {name}>file: the variable fd is stored in, a free one is picked. NULL otherwise
    Str target;  // a word, expanded when the redirection is applied (the body for a here-document)
    Redir* next;
};

enum Node_Type : uint8_t {
    N_CMD,       // a simple command: assignments, words, redirections
    N_PIPE,      // a | b | c
    N_AND,       // a && b
    N_OR,        // a || b
    N_NOT,       // ! pipeline
    N_TIME,      // time pipeline
    N_LIST,      // a; b; c (also separated by newlines)
    N_BG,        // a & : run without waiting
    N_IF,        // if cond; then ...; elif ...; else ...; fi (elif is an N_IF in els)
    N_WHILE,     // while cond; do ...; done
    N_UNTIL,     // until cond; do ...; done
    N_FOR,       // for NAME in words; do ...; done
    N_SELECT,    // select NAME in words; do ...; done (in for_)
    N_FOR_ARITH, // for ((init; cond; step)); do ...; done
    N_CASE,      // case word in pattern) ...;; esac
    N_GROUP,     // { ...; }
    N_SUBSHELL,  // ( ... )
    N_ARITH,     // (( expr ))
    N_COND,      // [[ expr ]]
    N_FUNC,      // name() compound-command, function name compound-command
};

typedef struct Node Node;

enum Case_End : uint8_t {
    CASE_BREAK,       // ;;
    CASE_FALLTHROUGH, // ;& : run the next item's commands too
    CASE_CONTINUE,    // ;;& : test the next items' patterns
};

typedef struct {
    Str* patterns;
    size_t count;
    Node* body; // NULL when the item has no commands
    enum Case_End end;
} Case_Item;

struct Node {
    enum Node_Type type;
    uint32_t line; // the line the command starts on ($LINENO), lexemes->line_base for the first line
    Redir* redirs; // simple and compound commands
    union {
        struct {
            Str* assigns; // NAME=value
            size_t assigns_count;
            Str* words;
            size_t count;
        } cmd;
        struct {
            Node** items;
            size_t count;
        } list; // N_LIST, N_PIPE
        struct {
            Node* left;
            Node* right;
        } bin; // N_AND, N_OR
        struct {
            Node* child;
        } one; // N_NOT, N_BG, N_GROUP, N_SUBSHELL
        struct {
            Node* child; // NULL for time alone
            bool posix;  // -p
        } time; // N_TIME
        struct {
            Node* cond;
            Node* then;
            Node* els; // NULL when there's no else
        } if_;
        struct {
            Node* cond;
            Node* body;
        } loop; // N_WHILE, N_UNTIL
        struct {
            Str name;
            bool has_in; // for NAME; do: loop over "$@"
            Str* words;
            size_t count;
            Node* body;
        } for_;
        struct {
            Str init;
            Str cond;
            Str step;
            Node* body;
        } for_arith;
        struct {
            Str expr;
        } arith;
        struct {
            Str word;
            Case_Item* items;
            size_t count;
        } case_;
        struct {
            Str* words; // the words between [[ and ]], operators like && and ( included as words
            size_t count;
        } cond;
        struct {
            Str name;
            Node* body;
        } func;
    };
};

enum {
    PE_NOTHING = 1, // no commands: an empty line or only a comment
    PE_SYNTAX,      // a syntax error, msg says where
    PE_INCOMPLETE,  // the input ended in the middle of a command (if without fi, a | at the end): more lines needed
};

typedef struct {
    int parser_errno;
    const char* msg;
    Node* root;
} Parser_Output;

/* parse
 * Build the syntax tree for all the commands in lexemes. Nodes and strings are allocated in scratch.
 */
[[nodiscard]]
Parser_Output parse(Lexemes* restrict lexemes, Arena* restrict scratch);

/* ast_copy
 * A deep copy of node, with its strings, in arena: function definitions outlive the line they were read from.
 */
[[nodiscard]]
Node* ast_copy(Node* restrict node, Arena* restrict arena);

/* ast_text
 * The command node is, as one line of shell text (allocated in arena): for jobs, and type printing a function.
 */
[[nodiscard]]
char* ast_text(Node* restrict node, Arena* restrict arena);

/* ast_source
 * Like ast_text, but complete: with the bodies of here-documents, so it has several lines then. For export -f and
 * declare -f. It can be read by bash too.
 */
[[nodiscard]]
char* ast_source(Node* restrict node, Arena* restrict arena);
