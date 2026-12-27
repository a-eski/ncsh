/* Copyright ncsh (C) by Alex Eski 2025 */

#pragma once

#include "arena.h"
#include "z/z.h"
#include "io/ac.h"

#define NCSH_MAX_PROCESSES 100

/* struct Processes
 * Maintains details about background jobs that have been started by the user.
 */
typedef struct {
    size_t job_number;
    __pid_t pids[NCSH_MAX_PROCESSES];
} Processes;

/* Env
 * Stores env variables from envp in hashtable with static size.
 */
constexpr size_t env_exp = 7;
constexpr size_t env_size = 1 << env_exp; // 128
typedef struct
{
    Str keys[env_size];
    Str vals[env_size];
} Env;

/* Array
 * An indexed array (bash): sparse, the indices are kept sorted.
 */
typedef struct {
    int64_t* idx;
    Str* vals;
    size_t count;
    size_t cap;
} Array;

typedef struct {
    enum {
        V_EMPTY = 0,
        V_STR,
        V_NUM,
        V_ARRAY
    } type;
    bool readonly; // readonly NAME: assigning or unsetting it is an error
    union {
        Str s;
        Num n;
        Array* a;
    } val;
} Var;

constexpr size_t var_exp = 9;
constexpr size_t var_size = 1 << var_exp; // 512
typedef struct
{
    Str keys[var_size];
    Var vals[var_size];
} Vars;

/* Config
 * Stores home location, config location, and full path to the config file.
 */
typedef struct {
    Str location;
    Str file;
    Str history_file;
} Config;

/* struct Input
 * Store information related to reading and processing user input.
 */
typedef struct {
    // values related to prompt
    Str* user;

    // values related to the line buffer
    size_t pos;
    char* buffer;

    // autocompletions
    size_t current_autocompletion_len;
    char* current_autocompletion;
    Autocompletion_Node* autocompletions_tree;
    Arena* scratch;
} Input;

/* struct Shell
 * Store information relevant to the shell.
 * Lives for the shell's lifetime: not freed until exit.
 * Certain parts of Args are freed in the main shell loop,
 * they live for the lifetime of the main shell loop.
 */
struct Func_Table; // the shell's functions (exec.c)

typedef struct Shell {
    __pid_t pgid;

    bool interactive;   // job control, history, z, and the rc file only in interactive mode
    int status;         // exit status of the last command, 0-255 (128 + signal number when killed by a signal)
    bool exit_requested; // set by the exit builtin, the shell exits with status

    // parameters
    Str name;            // $0: the script, the name after ncsh -c CMD, or ncsh
    Str* params;         // $1, $2 ...: the arguments of the script, changed by set -- and shift
    size_t params_count; // $#
    __pid_t pid;         // $$: the shell's pid, also in command substitutions (they're forked copies)
    __pid_t last_bg_pid; // $!: the last background job, 0 when there hasn't been one
    struct {
        bool errexit;   // set -e: exit when a command fails, outside of conditions
        bool nounset;   // set -u: expanding an unset variable is an error
        bool xtrace;    // set -x: print commands before running them
        bool noglob;    // set -f: no pathname expansion
        bool noclobber; // set -C: > doesn't overwrite files, >| does
        bool pipefail;  // set -o pipefail: a pipeline fails when any command in it fails
        bool allexport; // set -a: assignments export the variables
    } opt;
    size_t line_base;    // the line number of the first line of the input being run (scripts)
    size_t lineno;       // $LINENO: the line of the command running
    long start_time;     // when the shell started, for $SECONDS
    int pipestatus[64];  // $PIPESTATUS: the statuses of the last pipeline's commands
    size_t pipestatus_count;
    int cmdsub_status;   // status of the last command substitution, the status of a command with only assignments
    bool cmdsub_ran;     // a command substitution ran while expanding the current command

    Arena arena;
    Arena scratch;

    Env* env;
    Vars* vars;
    Config config;

    Input input;
    Processes pcs;

    z_Database z_db;

    struct Func_Table* funcs;
} Shell;
