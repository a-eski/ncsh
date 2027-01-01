/* Copyright ncsh (C) by Alex Eski 2025 */

#pragma once

#include <termios.h>

#include "arena.h"
#include "z/z.h"
#include "io/ac.h"
#include "shopts.h"

/* Job
 * A background job, or a stopped one (job control).
 */
#define JOB_MAX_PROCS 32
typedef enum : uint8_t {
    JOB_RUNNING,
    JOB_STOPPED,
    JOB_DONE,
} Job_State;

typedef struct {
    int number;     // %1, %2 ...
    __pid_t pgid;   // the process group signals go to (the first process with job control)
    __pid_t pids[JOB_MAX_PROCS];
    int status[JOB_MAX_PROCS]; // the wait status of each process
    bool done[JOB_MAX_PROCS];
    bool stopped[JOB_MAX_PROCS];
    size_t count;
    Job_State state;
    bool has_tmodes; // the terminal modes the job had when it stopped, restored by fg
    struct termios tmodes;
    char text[256];  // the command, for jobs and the notices
} Job;

/* Finished
 * The wait status of a process whose job is gone: wait PID still has to tell it.
 */
typedef struct {
    __pid_t pid;
    int status;
    bool unwaited; // the last process of a job that no wait has returned yet: wait -n does
} Finished;
#define JOBS_MAX_FINISHED 4096

/* struct Processes
 * The shell's jobs, in the order of their numbers. Each is allocated on its own: a Job* stays valid when others are
 * added. current and previous are the job numbers %+ and %- refer to. See jobs.h.
 */
typedef struct {
    Job** jobs;
    size_t count;
    size_t capacity;
    int current;
    int previous;
    Finished* finished; // the last JOBS_MAX_FINISHED, a ring
    size_t finished_count; // ever added
} Processes;

/* Env
 * The environment variables ncsh was started with, in a hashtable sized for them by env_new.
 * It doesn't grow: pointers to its values stay valid. capacity is a power of 2.
 */
typedef struct {
    Str* keys;
    Str* vals;
    size_t capacity;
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

/* Assoc
 * An associative array (bash's declare -A): string keys, kept in the order they were added, with a hash index.
 */
typedef struct {
    Str* keys;
    Str* vals;
    size_t count;
    size_t cap;
    uint32_t* slots; // the position + 1 of the key with that hash, 0 when empty
    size_t nslots;
} Assoc;

/* Var
 * A variable's value. It's on the heap and belongs to this Var alone, see vars.h.
 */
typedef struct {
    enum {
        V_EMPTY = 0,
        V_STR,
        V_ARRAY,
        V_ASSOC
    } type;
    bool readonly; // readonly NAME: assigning or unsetting it is an error
    struct {
        bool exported; // export NAME: in the environment of programs, from when it has a value
        bool hidden;   // local NAME without a value: unset, also when the environment has a value
        bool nameref;  // declare -n: the value is the name of the variable it stands for
        bool integer;  // declare -i: what's assigned is evaluated as an expression
        bool lower;    // declare -l
        bool upper;    // declare -u
    } attrs; // stay when the value changes
    size_t capacity; // bytes allocated for a V_STR, += has room to grow
    union {
        Str s;
        Array* a;
        Assoc* m;
    } val;
} Var;

/* Vars
 * The shell's variables: a hashtable with open addressing that grows. Entries are allocated one by one, so a Var* stays
 * valid when other variables are added. See vars.h for who owns what.
 */
typedef struct {
    Str name;
    uint64_t hash;
    Var var; // V_EMPTY when it was unset, or has only attributes
} Var_Entry;

typedef struct {
    Var_Entry** slots; // NULL when empty
    size_t capacity;   // a power of 2
    size_t count;      // entries, also those that are V_EMPTY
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
struct Hash_Table; // the paths of programs that ran (more.c)

typedef struct Shell {
    __pid_t pgid;

    bool interactive;   // job control, history, z, and the rc file only in interactive mode
    bool no_job_control; // interactive without a terminal: ncsh -ic COMMANDS in a pipe
    char invocation;    // 'c' for ncsh -c, 's' for a script read from stdin, 0 otherwise: shown in $-
    int status;         // exit status of the last command, 0-255 (128 + signal number when killed by a signal)
    bool exit_requested; // set by the exit builtin, the shell exits with status
    int exit_warned;     // exit printed that there are stopped jobs: > 0 until the command after that one
    // called once, when the command that was read at the prompt is complete and about to run. NULL otherwise
    void (*before_run)(struct Shell* restrict shell, Arena scratch);

    // parameters
    Str name;            // $0: the script, the name after ncsh -c CMD, or ncsh
    Str* params;         // $1, $2 ...: the arguments of the script, changed by set -- and shift
    size_t params_count; // $#
    bool params_set;     // set -- replaced them since the function or sourced file they're for started
    void* params_owned;  // the heap block params points into when set -- made them, NULL when they're from elsewhere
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
    bool shopt[SHOPT_COUNT]; // shopt -s: see shopts.h
    size_t command_number;   // commands read at the prompt, \# in PS1
    size_t getopts_pos;      // getopts: the next letter in an argument like -abc, 0 to start at $OPTIND
    int no_errexit;          // > 0 in conditions (if, while, && ...): set -e doesn't apply to failures there
    bool history_skip;       // fc ran other commands: they are in the history, not fc
    bool line_discarded;     // failglob: the error ends the line, not the script

    // $FUNCNAME: the functions and sourced files that run, the innermost one last. On the heap
    const char** frames;
    size_t frames_count;
    size_t frames_capacity;
    size_t frames_funcs;     // how many of them are functions: outside of one there's no FUNCNAME

    Str* dirs;               // pushd: the directories after the current one. Each one and the array are on the heap
    size_t dirs_count;
    struct Hash_Table* hash;

    size_t line_base;    // the line number of the first line of the input being run (scripts)
    size_t lineno;       // $LINENO: the line of the command running
    long start_time;     // when the shell started, for $SECONDS
    Str traps[66];       // trap: the command for each signal, [0] for EXIT, [65] for ERR. On the heap. "" (not
                         // allocated) ignores the signal
    bool in_trap;        // a trap is running: no other trap runs inside it
    uint64_t trap_locked; // signals ignored when a script started: they stay ignored (bit N for signal N), like bash
    int procsub_fds[32]; // <(cmd) and >(cmd): the shell's ends of their pipes, closed when the command finishes
    __pid_t procsub_pids[32];
    size_t procsub_count;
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
