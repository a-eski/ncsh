/* Copyright ncsh (C) by Alex Eski 2024 */
/* vm.c: the VM for ncsh. Accepts op bytecodes and constant values and their lengths,
 * and processes those into commands. */

#define _POSIX_C_SOURCE 200809L

#include <assert.h>
#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <stddef.h>
#include <stdlib.h>
#include <sys/wait.h>
#include <unistd.h>

#include "../debug.h"
#include "../defines.h"
#include "../signals.h"
#include "../ttyio/ttyio.h"
#include "../types.h"
#include "parse.h"
#include "builtins.h"
#include "expand.h"
#include "pipe.h"
#include "redirection.h"
#include "vm.h"
#include "vm_math.h"
#include "word.h"
#include "vm_types.h"

#ifdef NCSH_VM_TEST
#include "vm_mocks.h"
#endif /* NCSH_VM_TEST */

/* vm_child_pid: Used in signal handling, signals.h & main.c */
extern sig_atomic_t vm_child_pid;

/* vm_output_fd: set in pipe.c or redirection.c, read from builtins */
int vm_output_fd = STDOUT_FILENO; // was 0 (stdin) until a pipe or redirection set it: worked only on a terminal
/* vm_error_fd: set in redirection.c, read from builtins */
// int vm_error_fd;

/* Failure Handling */
[[nodiscard]]
int vm_fork_failure(Vm_Data* restrict vm)
{
    if (vm->command_position != vm->stmts->pipes_count - 1) {
        if (vm->command_position % 2 != 0) {
            close(vm->pipes_io.fd_one[1]);
        }
        else {
            close(vm->pipes_io.fd_two[1]);
        }
    }

    tty_perror("ncsh: Error when forking process");
    return EXIT_FAILURE;
}

/* VM */
void vm_waitpid(int pid, Vm_Data* restrict vm)
{
    pid_t waitpid_result;
    while (1) {
        vm->status = 0;
        waitpid_result = waitpid(pid, &vm->status, WUNTRACED);

        // check for errors
        if (waitpid_result == -1) {
            /* ignore EINTR, occurs when SA_RESTART is not specified in sigaction flags */
            if (errno == EINTR) {
                continue;
            }

            tty_perror("ncsh: Error waiting for child process to exit");
            vm->status = EXIT_FAILURE;
            break;
        }

        // check if child process has exited
        if (waitpid_result == pid) {
            if (WIFEXITED(vm->status)) {
                vm->status = WEXITSTATUS(vm->status);
            }
            else if (WIFSIGNALED(vm->status)) {
                // killed by a signal (e.g. Ctrl+C): 128 + the signal number, like other shells
                vm->status = 128 + WTERMSIG(vm->status);
            }
            else if (WIFSTOPPED(vm->status)) {
                // Child was stopped, continue waiting
                continue;
            }
            else { // Unknown status
                vm->status = EXIT_FAILURE;
            }
            break;
        }
    }
}

/* vm_status_normalize
 * Turn vm->status into an exit status (0-255). Builtins and the VM also use negative internal codes for failures.
 */
[[nodiscard]]
static int vm_status_normalize(int status)
{
    if (status == EXIT_SYNTAX_ERROR) {
        return 2;
    }
    if (status < 0) {
        return EXIT_FAILURE;
    }
    return status & 0xFF;
}

/* vm_status_aggregate
 * Store the exit status of the last command in the shell, and tell the caller whether to keep going.
 * The exit status is not the return value: a command exiting with 1 or 2 must not look like EXIT_FAILURE
 * (stop the shell) or EXIT_SUCCESS_END (the exit builtin).
 */
[[nodiscard]]
int vm_status_aggregate(Vm_Data* restrict vm)
{
    if (vm->sh) {
        if (!vm->sh->exit_requested) {
            vm->sh->status = vm_status_normalize(vm->status);
        }
        if (vm->sh->exit_requested) {
            return EXIT_SUCCESS_END;
        }
    }
    return EXIT_SUCCESS;
}

/* vm_exec
 * Runs in the child process: replace it with the command. Never returns.
 * Exit status 127 when the command can't be found, 126 when it can't be run, like other shells.
 */
[[noreturn]]
static void vm_exec(Vm_Data* restrict vm)
{
    for (size_t i = 0; i < vm->prefix_count; ++i) { // X=1 cmd
        Str* name = &vm->prefix->strs[i * 3];
        Str* value = &vm->prefix->strs[i * 3 + 2];
        setenv(name->value, value->value ? value->value : "", 1);
    }

    char** buffers = estrtoarr(vm->cmds->strs, vm->cmds->count, vm->s); // in the child, any memory will do
    if (!buffers || !*buffers) {
        exit(EXIT_FAILURE);
    }
    execvp(*buffers, buffers);
    int exec_errno = errno;
    tty_perror("ncsh: Could not run command");
    exit(exec_errno == ENOENT ? 127 : 126);
}

[[nodiscard]]
Commands* vm_command_next(Commands* restrict cmds, Vm_Data* restrict vm)
{
    if (!cmds->next || !cmds->next->strs[0].value) {
        vm->cur_stmt = vm->cur_stmt->right;
        if (!vm->cur_stmt) {
            debug("No next stmt, end\n");
            vm->end = true;
            return NULL;
        }
        else if (vm->state == VS_IN_IF_STATEMENTS && vm->cur_stmt->type != LT_IF) {
            debug("at end of if statements, marking vm end\n");
            vm->end = true;
            return NULL;
        }
        else {
            if (!vm->cur_stmt->commands) {
                vm->end = true;
                return NULL;
            }
            if (vm->cur_stmt->commands->ops[0] == OP_JUMP) {
                vm->cur_stmt = vm->cur_stmt->right;
                if (!vm->cur_stmt || !vm->cur_stmt->commands) {
                    debug("no stmt or cmds after OP_JUMP, marking vm end\n");
                    vm->end = true;
                    return NULL;
                }
            }
            debug("setting cmds to next statment's command\n");
            cmds = vm->cur_stmt->commands;
            cmds->pos = 0;
            return cmds;
        }
    }

    cmds = cmds->next;
    cmds->pos = 0;
    return cmds;
}

[[nodiscard]]
Commands* vm_command_set(Commands* restrict cmds, Vm_Data* restrict vm, enum Vm_State state)
{
    vm->cmds = cmds;
    vm->state = state;
    vm->op_current = cmds->prev_op;
    return vm_command_next(cmds, vm);
}

[[nodiscard]]
Commands* vm_next_if_statement(Vm_Data* restrict vm)
{
    vm->cur_stmt = vm->cur_stmt->right;
    if (vm->cur_stmt->type != LT_IF || !vm->cur_stmt->commands) {
        vm->end = true;
        return NULL;
    }

    return vm->cur_stmt->commands;
}

[[nodiscard]]
Statement* vm_find_else(Vm_Data* restrict vm)
{
    Statement* stmt = vm->stmts->head;
    while (stmt && stmt->type != LT_ELSE) {
        stmt = stmt->left;
    }
    return stmt;
}

[[nodiscard]]
Commands* vm_next_else_statement(Vm_Data* restrict vm)
{
    switch (vm->cur_stmt->type) {
    case LT_IF_CONDITIONS:
    case LT_ELIF_CONDITIONS:
        vm->cur_stmt = vm->cur_stmt->left;
        break;
    case LT_NORMAL:
    case LT_IF:
    case LT_ELIF:
        vm->cur_stmt = vm_find_else(vm);
        break;
    case LT_ELSE:
        vm->cur_stmt = vm->cur_stmt->prev->left;
        break;
    default:
        goto next_else_failure;
    }

    if (!vm->cur_stmt || vm->cur_stmt->type != LT_ELSE || !vm->cur_stmt->commands) {
    next_else_failure:
        vm->end = true;
        return NULL;
    }

    return vm->cur_stmt->commands;
}

[[nodiscard]]
Commands* vm_next_elif_condition(Vm_Data* restrict vm)
{
    if (!vm->cur_stmt->prev || (vm->cur_stmt->type != LT_IF && vm->cur_stmt->prev->type == LT_IF_CONDITIONS) ||
        (vm->cur_stmt->type == LT_ELIF_CONDITIONS && vm->cur_stmt->prev->type == LT_ELIF_CONDITIONS)) {
        if (vm->cur_stmt->left && vm->cur_stmt->left->type == LT_ELIF_CONDITIONS) {
            vm->cur_stmt = vm->cur_stmt->left;
            return vm->cur_stmt->commands;
        }

        return NULL;
    }

    vm->cur_stmt = vm->cur_stmt->prev->left;
    if (!vm->cur_stmt || vm->cur_stmt->type != LT_ELIF_CONDITIONS || !vm->cur_stmt->commands) {
        vm->end = true;
        return NULL;
    }

    return vm->cur_stmt->commands;
}

[[nodiscard]]
Commands* vm_next_elif_statement(Vm_Data* restrict vm)
{
    vm->cur_stmt = vm->cur_stmt->right;
    if (vm->cur_stmt->type != LT_ELIF || !vm->cur_stmt->commands) {
        vm->end = true;
        return NULL;
    }

    return vm->cur_stmt->commands;
}

[[nodiscard]]
Commands* vm_next_if(Vm_Data* restrict vm)
{
    Commands* cmds = vm->next_cmds;
    if (vm->cur_stmt->type == LT_IF_CONDITIONS) {
        if (vm->state != VS_IN_CONDITIONS) {
            return vm_command_set(cmds, vm, VS_IN_CONDITIONS);
        }

        else if (vm->status != EXIT_SUCCESS && cmds->prev_op == OP_AND) {
            if (vm->stmts->type == ST_IF_ELSE) {
                cmds = vm_next_else_statement(vm);
                if (!cmds) {
                    return NULL;
                }
                return vm_command_set(cmds, vm, VS_IN_ELSE_STATEMENTS);
            }
            else if (vm->stmts->type == ST_IF_ELIF || vm->stmts->type == ST_IF_ELIF_ELSE) {
                debug("going to next elif condition");
                cmds = vm_next_elif_condition(vm);
                if (!cmds) {
                    return NULL;
                }

                return vm_command_set(cmds, vm, VS_IN_CONDITIONS);
            }
            else {
                vm->end = true;
                return NULL;
            }
        }

        else if (vm->status != EXIT_SUCCESS && cmds->prev_op == OP_OR) {
            if (cmds->ops[cmds->pos] == OP_TRUE || cmds->ops[cmds->pos] == OP_CONST) {
                return vm_command_set(cmds, vm, VS_IN_CONDITIONS);
            }

            else if (vm->cur_stmt->type == LT_IF_CONDITIONS) {
                return vm_command_set(cmds, vm, VS_IN_CONDITIONS);
            }

            else if (vm->stmts->type == ST_IF_ELSE) {
                cmds = vm_next_else_statement(vm);
                if (!cmds) {
                    return NULL;
                }

                return vm_command_set(cmds, vm, VS_IN_ELSE_STATEMENTS);
            }

            else if (vm->stmts->type == ST_IF_ELIF || vm->stmts->type == ST_IF_ELIF_ELSE) {
                /*if (vm->cur_stmt->prev->type == LT_ELIF_CONDITIONS) {
                    cmds = vm_next_elif_condition(vm);
                    if (cmds) {
                        return vm_command_set(cmds, vm, VS_IN_CONDITIONS);
                    }
                }*/

                debug("going to next elif condition");
                cmds = vm_next_elif_condition(vm);
                if (!cmds) {
                    return NULL;
                }

                return vm_command_set(cmds, vm, VS_IN_CONDITIONS);
            }

            else {
                vm->end = true;
                return NULL;
            }
        }

        else if (vm->status != EXIT_SUCCESS) {
            if (vm->stmts->type == ST_IF_ELSE) {
                cmds = vm_next_else_statement(vm);
                if (!cmds) {
                    return NULL;
                }
                return vm_command_set(cmds, vm, VS_IN_ELSE_STATEMENTS);
            }

            else if (vm->stmts->type == ST_IF_ELIF || vm->stmts->type == ST_IF_ELIF_ELSE) {
                debug("going to next elif condition");
                cmds = vm_next_elif_condition(vm);
                if (!cmds) {
                    return NULL;
                }

                return vm_command_set(cmds, vm, VS_IN_CONDITIONS);
            }

            else {
                vm->end = true;
                return NULL;
            }
        }

        else if (vm->status == EXIT_SUCCESS && cmds->prev_op == OP_OR) {
            cmds = vm_next_if_statement(vm);
            if (!cmds) {
                return NULL;
            }

            return vm_command_set(cmds, vm, VS_IN_IF_STATEMENTS);
        }

        else {
            return vm_command_set(cmds, vm, VS_IN_CONDITIONS);
        }
    }

    if (vm->cur_stmt->type == LT_IF) {
        debug("in LT_IF");
        debugf("vm->status %d\n", vm->status);
        if (vm->state == VS_IN_CONDITIONS && vm->status != EXIT_SUCCESS && vm->stmts->type == ST_IF_ELSE) {
            if (vm->cur_stmt->type != LT_ELSE) {
                cmds = vm_next_else_statement(vm);
                if (!cmds) {
                    return NULL;
                }
            }

            cmds = vm->cur_stmt->commands;
            return vm_command_set(cmds, vm, VS_IN_ELSE_STATEMENTS);
        }

        if (vm->state == VS_IN_CONDITIONS && vm->status != EXIT_SUCCESS &&
            (vm->stmts->type == ST_IF_ELIF || vm->stmts->type == ST_IF_ELIF_ELSE)) {
            debug("in LT_IF ST_IF_ELIF or ST_IF_ELIF_ELSE");
            if (vm->cur_stmt->type != LT_ELIF_CONDITIONS) {
                cmds = vm_next_elif_condition(vm);
                if (!cmds) {
                    return NULL;
                }

                return vm_command_set(cmds, vm, VS_IN_CONDITIONS);
            }

            cmds = vm->cur_stmt->commands;
            return vm_command_set(cmds, vm, VS_IN_CONDITIONS);
        }

        if (vm->status != EXIT_SUCCESS && (vm->state == VS_IN_IF_STATEMENTS || vm->state == VS_IN_CONDITIONS) &&
            cmds->prev_op != OP_AND) {

            vm->end = true;
            return NULL;
        }

        return vm_command_set(cmds, vm, VS_IN_IF_STATEMENTS);
    }

    if (vm->cur_stmt->type == LT_ELSE) {
        debug("in LT_ELSE");
        debugf("vm->status %d\n", vm->status);
        if (vm->state == VS_IN_IF_STATEMENTS) {
            vm->end = true;
            return NULL;
        }

        if (vm->state == VS_IN_ELIF_STATEMENTS) {
            vm->cmds = NULL;
            vm->end = true;
            return NULL;
        }

        if (vm->status == EXIT_SUCCESS && vm->state == VS_IN_ELSE_STATEMENTS) {
            return vm_command_set(cmds, vm, VS_IN_ELSE_STATEMENTS);
        }

        if (vm->state == VS_IN_CONDITIONS && vm->status != EXIT_SUCCESS) {
            return vm_command_set(cmds, vm, VS_IN_ELSE_STATEMENTS);
        }

        vm->end = true;
        return NULL;
    }

    if (vm->cur_stmt->type == LT_ELIF_CONDITIONS) {
        debug("in LT_ELIF_CONDITIONS");
        if (vm->state != VS_IN_CONDITIONS) {
            return vm_command_set(cmds, vm, VS_IN_CONDITIONS);
        }

        else if (vm->status != EXIT_SUCCESS && cmds->prev_op == OP_AND) {
            if (vm->cur_stmt->prev->type == LT_IF_CONDITIONS || vm->cur_stmt->prev->type == LT_ELIF_CONDITIONS) {
                cmds = vm_next_elif_condition(vm);
                if (cmds) {
                    return vm_command_set(cmds, vm, VS_IN_CONDITIONS);
                }
            }

            if (vm->stmts->type == ST_IF_ELIF_ELSE) {
                cmds = vm_next_else_statement(vm);
                if (!cmds) {
                    return NULL;
                }

                return vm_command_set(cmds, vm, VS_IN_ELSE_STATEMENTS);
            }
            else {
                vm->end = true;
                return NULL;
            }
        }

        else if (vm->status != EXIT_SUCCESS && cmds->prev_op == OP_OR) {
            if (vm->cur_stmt->type == LT_ELIF_CONDITIONS) {
                return vm_command_set(cmds, vm, VS_IN_CONDITIONS);
            }
            else if (vm->stmts->type == ST_IF_ELIF_ELSE) {
                cmds = vm_next_else_statement(vm);
                if (!cmds) {
                    return NULL;
                }
                return vm_command_set(cmds, vm, VS_IN_ELSE_STATEMENTS);
            }
            else {
                vm->end = true;
                return NULL;
            }
        }

        else if (vm->status != EXIT_SUCCESS) {
            if (vm->stmts->type == ST_IF_ELIF_ELSE) {
                cmds = vm_next_else_statement(vm);
                if (!cmds) {
                    return NULL;
                }
                return vm_command_set(cmds, vm, VS_IN_ELSE_STATEMENTS);
            }
            else if (vm->stmts->type == ST_IF_ELIF) {
                debug("going to next elif condition");
                cmds = vm_next_elif_condition(vm);
                if (!cmds) {
                    return NULL;
                }
                return vm_command_set(cmds, vm, VS_IN_CONDITIONS);
            }
            else {
                vm->end = true;
                return NULL;
            }
        }

        else if (vm->status == EXIT_SUCCESS && cmds->prev_op == OP_OR) {
            cmds = vm_next_elif_statement(vm);
            if (!cmds) {
                return NULL;
            }
            return vm_command_set(cmds, vm, VS_IN_ELIF_STATEMENTS);
        }

        else {
            return vm_command_set(cmds, vm, VS_IN_CONDITIONS);
        }
    }

    if (vm->cur_stmt->type == LT_ELIF) {
        debug("in LT_ELIF");
        debugf("vm->status %d\n", vm->status);

        if (vm->status == EXIT_SUCCESS && vm->state == VS_IN_CONDITIONS) {
            return vm_command_set(cmds, vm, VS_IN_ELIF_STATEMENTS);
        }

        else if (vm->status != EXIT_SUCCESS && vm->stmts->type == ST_IF_ELIF_ELSE) {
            if (vm->cur_stmt->prev->type == LT_ELIF_CONDITIONS) {
                cmds = vm_next_elif_condition(vm);
                if (cmds) {
                    return vm_command_set(cmds, vm, VS_IN_CONDITIONS);
                }
            }

            cmds = vm_next_else_statement(vm);
            if (!cmds) {
                return NULL;
            }
            return vm_command_set(cmds, vm, VS_IN_ELSE_STATEMENTS);
        }

        else if (vm->status != EXIT_SUCCESS) {
            if (vm->cur_stmt->prev->type == LT_ELIF_CONDITIONS) {
                cmds = vm_next_elif_condition(vm);
                if (cmds) {
                    return vm_command_set(cmds, vm, VS_IN_CONDITIONS);
                }
            }
        }
    }

    debug("vm_next_if: no conditions met, marking vm->end");
    debugf("vm->status %d\n", vm->status);
    vm->end = true;
    return NULL;
}

[[nodiscard]]
Commands* vm_next_while_statement(Vm_Data* restrict vm)
{
    vm->cur_stmt = vm->cur_stmt->right;
    if (vm->cur_stmt->type != LT_WHILE || !vm->cur_stmt->commands) {
        vm->end = true;
        return NULL;
    }

    return vm->cur_stmt->commands;
}

[[nodiscard]]
Commands* vm_next_while(Vm_Data* restrict vm)
{
    Commands* cmds = vm->next_cmds;
    if (vm->cur_stmt->type == LT_WHILE_CONDITIONS) {
        if (vm->state != VS_IN_CONDITIONS) {
            return vm_command_set(cmds, vm, VS_IN_CONDITIONS);
        }

        else if (vm->status != EXIT_SUCCESS && cmds->prev_op == OP_AND) {
            vm->end = true;
            return NULL;
        }

        else if (vm->status != EXIT_SUCCESS && cmds->prev_op == OP_OR) {
            if (cmds->ops[cmds->pos] == OP_TRUE || cmds->ops[cmds->pos] == OP_CONST) {
                return vm_command_set(cmds, vm, VS_IN_CONDITIONS);
            }

            else if (vm->cur_stmt->type == LT_WHILE_CONDITIONS) {
                return vm_command_set(cmds, vm, VS_IN_CONDITIONS);
            }

            else {
                vm->end = true;
                return NULL;
            }
        }

        else if (vm->status != EXIT_SUCCESS) {
            vm->end = true;
            return NULL;
        }

        else if (vm->status == EXIT_SUCCESS && cmds->prev_op == OP_OR) {
            cmds = vm_next_while_statement(vm);
            if (!cmds) {
                return NULL;
            }

            return vm_command_set(cmds, vm, VS_IN_LOOP_STATEMENTS);
        }

        else {
            return vm_command_set(cmds, vm, VS_IN_CONDITIONS);
        }
    }

    if (vm->cur_stmt->type == LT_WHILE) {
        // the loop ends when its condition fails. A command in the body failing doesn't end it, like other shells.
        if (vm->status != EXIT_SUCCESS && vm->state == VS_IN_CONDITIONS) {
            vm->end = true;
            return NULL;
        }

        return vm_command_set(cmds, vm, VS_IN_LOOP_STATEMENTS);
    }

    vm->end = true;
    return NULL;
}


[[nodiscard]]
Commands* vm_next_for_statement(Vm_Data* restrict vm)
{
    vm->cur_stmt = vm->cur_stmt->right;
    if (vm->cur_stmt->type != LT_FOR || !vm->cur_stmt->commands) {
        vm->end = true;
        return NULL;
    }

    return vm->cur_stmt->commands;
}

[[nodiscard]]
Commands* vm_next_for(Vm_Data* restrict vm)
{
    Commands* cmds = vm->next_cmds;
    if (vm->cur_stmt->type == LT_FOR_INIT) { // init C style for loop
        return vm_command_set(cmds, vm, VS_IN_LOOP_INIT);
    }

    if (vm->cur_stmt->type == LT_FOR_EACH_INIT) { // init for val in v1 v2 ... style for loop
        if (vm->state == VS_NORMAL)
            vm->pos = 1;
        else
            ++vm->pos;

        if (vm->pos >= cmds->count) {
            vm->cmds = NULL;
            vm->end = true;
            return NULL;
        }
        return vm_command_set(cmds, vm, VS_IN_LOOP_EACH_INIT);
    }

    if (vm->cur_stmt->type == LT_FOR_CONDITIONS) {
        if (vm->state != VS_IN_CONDITIONS) {
            return vm_command_set(cmds, vm, VS_IN_CONDITIONS);
        }

        else if (vm->status != EXIT_SUCCESS && cmds->prev_op == OP_AND) {
            vm->end = true;
            return NULL;
        }

        else if (vm->status != EXIT_SUCCESS && cmds->prev_op == OP_OR) {
            if (cmds->ops[cmds->pos] == OP_TRUE || cmds->ops[cmds->pos] == OP_CONST) {
                return vm_command_set(cmds, vm, VS_IN_CONDITIONS);
            }

            else if (vm->cur_stmt->type == LT_FOR_CONDITIONS) {
                return vm_command_set(cmds, vm, VS_IN_CONDITIONS);
            }

            else {
                vm->end = true;
                return NULL;
            }
        }

        else if (vm->status != EXIT_SUCCESS) {
            vm->end = true;
            return NULL;
        }

        else if (vm->status == EXIT_SUCCESS && cmds->prev_op == OP_OR) {
            cmds = vm_next_for_statement(vm);
            if (!cmds) {
                return NULL;
            }

            return vm_command_set(cmds, vm, VS_IN_LOOP_STATEMENTS);
        }

        else {
            return vm_command_set(cmds, vm, VS_IN_CONDITIONS);
        }
    }

    if (vm->cur_stmt->type == LT_FOR_INCREMENT) {
        return vm_command_set(cmds, vm, VS_IN_LOOP_INCREMENT);
    }

    if (vm->cur_stmt->type == LT_FOR) {
        // the loop ends when its condition fails. A command in the body failing doesn't end it, like other shells.
        if (vm->status != EXIT_SUCCESS && vm->state == VS_IN_CONDITIONS) {
            vm->end = true;
            return NULL;
        }

        return vm_command_set(cmds, vm, VS_IN_LOOP_STATEMENTS);
    }

    vm->end = true;
    return NULL;
}

[[nodiscard]]
Commands* vm_next_normal(Vm_Data* restrict vm)
{
    if (vm->next_cmds && vm->next_cmds->prev_op == OP_AND && vm->status != EXIT_SUCCESS) {
        debug("breaking out of VM loop, short circuiting on AND.");
        vm->status = EXIT_FAILURE_CONTINUE; // make sure condition failure doesn't cause shell to exit
        vm->end = true;
        return NULL;
    }
    else if (vm->next_cmds && vm->next_cmds->prev_op == OP_OR && vm->status == EXIT_SUCCESS) {
        debug("breaking out of VM loop, short circuiting on OR.");
        vm->end = true;
        return NULL;
    }

    vm->cmds = vm->next_cmds;
    vm->next_cmds = vm_command_next(vm->next_cmds, vm);

    if (!vm->end) {
        vm->op_current = vm->next_cmds->prev_op;
    }

    return vm->next_cmds;
}

[[nodiscard]]
Commands* vm_next(Vm_Data* restrict vm)
{
    assert(vm);
    assert(vm->stmts);

    if (!vm->stmts || !vm->next_cmds) {
        vm->end = true;
        return NULL;
    }

    switch (vm->stmts->type) {
    case ST_IF:
    case ST_IF_ELSE:
    case ST_IF_ELIF:
    case ST_IF_ELIF_ELSE:
        return vm_next_if(vm);
    case ST_WHILE:
        return vm_next_while(vm);
    case ST_FOR:
    case ST_FOR_EACH:
        return vm_next_for(vm);
    default:
        return vm_next_normal(vm);
    }
}

/* vm_run_foreground_noninteractive
 * No job control when noninteractive: the child stays in the shell's process group and the shell doesn't take
 * over the terminal, so Ctrl-C reaches both the shell and the command, like other shells running a script.
 */
[[nodiscard]]
static int vm_run_foreground_noninteractive(Vm_Data* restrict vm)
{
    // unwritten stdio output would be written twice, by the shell and by the child
    fflush(stdout);
    fflush(stderr);

    int pid = fork();
    if (pid < 0) {
        return vm_fork_failure(vm);
    }

    if (pid == 0) { // runs in the child process
        signal_reset();
        if (vm->op_current == OP_PIPE)
            pipe_connect(vm->command_position, vm->stmts->pipes_count, &vm->pipes_io);
        vm_exec(vm);
    }

    if (vm->op_current == OP_PIPE) {
        pipe_stop(vm->command_position, vm->stmts->pipes_count, &vm->pipes_io);
    }

    vm_waitpid(pid, vm);
    return EXIT_SUCCESS;
}

[[nodiscard]]
int vm_run_foreground(Vm_Data* restrict vm, pid_t shell_pgid)
{
    if (!vm->sh || !vm->sh->interactive) {
        return vm_run_foreground_noninteractive(vm);
    }

    fflush(stdout);
    fflush(stderr);

    // Block SIGINT and SIGQUIT BEFORE fork to avoid race conditions
    // This prevents the shell from being interrupted by signals meant for the foreground job
    sigset_t block_mask, old_mask;
    sigemptyset(&block_mask);
    sigaddset(&block_mask, SIGINT);
    sigaddset(&block_mask, SIGQUIT);
    sigprocmask(SIG_BLOCK, &block_mask, &old_mask);

    int pid = fork();
    if (pid < 0) {
        sigprocmask(SIG_SETMASK, &old_mask, NULL);
        return vm_fork_failure(vm);
    }

    if (pid == 0) { // runs in the child process
        // Restore signal mask in child (unblock SIGINT/SIGQUIT)
        sigprocmask(SIG_SETMASK, &old_mask, NULL);

        setpgid(0, 0);
        signal_reset();

        if (vm->op_current == OP_PIPE)
            pipe_connect(vm->command_position, vm->stmts->pipes_count, &vm->pipes_io);

        vm_exec(vm);
    }

    // Set global vm_child_pid so signal handler can forward signals to child
    vm_child_pid = pid;

    // Put child in its own process group (both parent and child do this to avoid race)
    setpgid(pid, pid);

    // Give terminal control to the child's process group
    // This ensures SIGINT goes to the child, not the shell
    if (tcsetpgrp(STDIN_FILENO, pid) < 0) {
        // If we can't set foreground process group, continue anyway
        // but this might cause issues with signal delivery
        // tty_perror("ncsh: tcsetpgrp failed for child");
    }

    if (vm->op_current == OP_PIPE) {
        pipe_stop(vm->command_position, vm->stmts->pipes_count, &vm->pipes_io);
    }

    vm_waitpid(pid, vm);

    // Reset vm_child_pid now that child has exited
    vm_child_pid = 0;

    // Give terminal control back to the shell
    if (tcsetpgrp(STDIN_FILENO, shell_pgid) < 0) {
        // tty_perror("ncsh: tcsetpgrp failed to restore shell");
    }

    // Clear any pending SIGINT/SIGQUIT before unblocking
    // These signals were meant for the child, not the shell
    sigset_t pending;
    sigpending(&pending);
    if (sigismember(&pending, SIGINT) || sigismember(&pending, SIGQUIT)) {
        struct timespec timeout = {0, 0};
        siginfo_t info;
        // Consume the pending signal(s) without processing them
        while (sigtimedwait(&block_mask, &info, &timeout) > 0) {
            // Just discard the signal
        }
    }

    // Restore signal mask (unblock SIGINT/SIGQUIT)
    sigprocmask(SIG_SETMASK, &old_mask, NULL);

    return EXIT_SUCCESS;
}

void vm_check_background(Processes* restrict pcs, bool report)
{
    int s;
    pid_t pid;
    while ((pid = waitpid(-1, &s, WNOHANG)) > 0) {
        size_t j;
        for (j = 0; j < pcs->job_number; ++j) {
            if (pcs->pids[j] == pid)
                break;
        }
        if (j == pcs->job_number || !(WIFEXITED(s) || WIFSIGNALED(s))) {
            continue; // not a background job, or still running (stopped)
        }

        if (report && WIFEXITED(s)) {
            tty_println("job [%zu] pid [%d]: exited with code %d", j + 1, pid, WEXITSTATUS(s));
        }
        else if (report) {
            tty_println("job [%zu] pid [%d]: killed by signal %d", j + 1, pid, WTERMSIG(s));
        }

        // remove the finished job so pids stays in sync with job_number
        for (size_t k = j; k + 1 < pcs->job_number; ++k) {
            pcs->pids[k] = pcs->pids[k + 1];
        }
        --pcs->job_number;
    }
}

[[nodiscard]]
int vm_run_background(Vm_Data* restrict vm, Processes* restrict pcs)
{
    bool interactive = vm->sh && vm->sh->interactive;

    fflush(stdout);
    fflush(stderr);

    int pid = fork();
    if (pid < 0) {
        return vm_fork_failure(vm);
    }

    if (pid == 0) { // runs in the child process
        if (interactive) {
            setpgid(0, 0);
        }
        signal_reset();
        vm_exec(vm);
    }

    if (interactive) {
        setpgid(pid, pid);
    }
    if (pcs->job_number < NCSH_MAX_PROCESSES) { // past the limit the job runs but isn't tracked
        size_t job_number = ++pcs->job_number;
        if (interactive) {
            tty_println("job [%zu] pid [%d]", job_number, pid);
        }
        pcs->pids[job_number - 1] = pid;
    }
    if (vm->sh) {
        vm->sh->last_bg_pid = pid;
    }
    vm->status = EXIT_SUCCESS;
    return EXIT_SUCCESS;
}

[[nodiscard]]
int vm_run(Statements* restrict stmts, Shell* restrict shell, Arena* restrict scratch)
{
    int rv;
    Vm_Data vm = {.stmts = stmts, .cur_stmt = stmts->head, .sh = shell, .s = scratch};
    vm.next_cmds = vm.cur_stmt->commands;
    vm.next_cmds->pos = 0;

    if (redirection_start_if_needed(&vm) != EXIT_SUCCESS) {
        if (shell) {
            shell->status = EXIT_FAILURE;
        }
        return EXIT_FAILURE_CONTINUE;
    }

    // if/while/for: the status is the last command that ran in a body, or 0 when none ran (like other shells),
    // not the condition that ended the loop or skipped the branch.
    int body_status = EXIT_SUCCESS;

    // commands in loops run many times: their expansions go in temporary memory that's reset for every command,
    // the back half of scratch. What has to last for the whole statement (the parsed commands, a for loop's words)
    // stays in the front half, vm.s.
    char* scratch_end = scratch->end;
    char* half = scratch->start + (scratch->end - scratch->start) / 2;
    const Arena cmd_scratch_start = {.start = half, .end = scratch->end};
    scratch->end = half;

    while (!vm.end && vm.next_cmds) {
        vm.next_cmds = vm_next(&vm);

        if (!vm.cmds || !vm.cmds->strs) {
            if (vm.end) { // the statement finished, like a for loop after its last item: not a failure
                break;
            }
            rv = EXIT_FAILURE_CONTINUE;
            goto failure;
        }

        debug_cmds(vm.cmds);

        vm.prefix_count = 0;
        Arena cmd_scratch = cmd_scratch_start;
        if (!expand(&vm, &cmd_scratch)) {
            // like ${X:?message}: the command doesn't run. Scripts stop, like other shells.
            vm.status = shell->status; // set by word_expand
            if (!shell->interactive) {
                shell->exit_requested = true;
            }
            vm.end = true;
            break;
        }

        if (vm.state == VS_IN_LOOP_EACH_INIT) {
            vm.status = EXIT_SUCCESS;
            goto next;
        }

        size_t assignments = expand_assignments_count(vm.cmds);
        if (assignments && vm.cmds->count > assignments * 3) {
            // X=1 cmd: the assignments are only for cmd, in its environment (set in the child by vm_exec)
            vm.prefix = vm.cmds;
            vm.prefix_count = assignments;
            Commands* rest = arena_malloc(scratch, 1, Commands);
            *rest = *vm.cmds;
            rest->strs += assignments * 3;
            rest->ops += assignments * 3;
            rest->keys += assignments * 3;
            rest->count -= assignments * 3;
            rest->cap -= assignments * 3;
            rest->op = OP_NONE;
            vm.cmds = rest;
            assignments = 0;
        }

        if (!assignments && (!vm.cmds->count || !vm.cmds->strs[0].value)) {
            // the words expanded to nothing, like $EMPTY: nothing runs
            vm.status = shell->cmdsub_ran ? shell->cmdsub_status : EXIT_SUCCESS;
            goto status;
        }

        if (vm.op_current == OP_PIPE && !vm.end) {
            if (pipe_start(vm.command_position, &vm.pipes_io) != EXIT_SUCCESS) {
                rv = EXIT_FAILURE;
                goto failure;
            }
        }

        if (assignments) {
            expand_assign(vm.cmds, assignments, vm.sh);
            // the status of X=$(cmd) is cmd's status
            vm.status = shell->cmdsub_ran ? shell->cmdsub_status : EXIT_SUCCESS;
        }

        else if (vm.cmds->ops[0] == OP_ARITH) {
            // (( expr )): 0 when expr isn't 0. For a C style for loop's initializer and increment only errors count.
            int64_t value;
            bool c_for_step = vm.state == VS_IN_LOOP_INIT || vm.state == VS_IN_LOOP_INCREMENT;
            if (!word_arith(vm.cmds->strs[0], shell, &cmd_scratch, &value)) {
                vm.status = EXIT_FAILURE;
                if (c_for_step || vm.state == VS_IN_CONDITIONS) {
                    vm.end = true; // an error in a C style for loop ends it, like bash
                }
            }
            else {
                vm.status = c_for_step || value ? EXIT_SUCCESS : EXIT_FAILURE;
            }
        }

        else if (builtins_check_and_run(&vm, shell, &cmd_scratch)) {
            debugf("builtin ran %s\n", vm.cmds->strs[0].value);
            if (vm.op_current == OP_PIPE) {
                pipe_stop(vm.command_position, stmts->pipes_count, &vm.pipes_io);
            }
        }

        else if (vm.state == VS_IN_CONDITIONS && (vm_is_math_cond(vm.op_current) || vm_is_math_cond(vm.cmds->op))) {
            vm_math_condition(&vm);
        }

        else if (stmts->is_bg_job) {
            rv = vm_run_background(&vm, &shell->pcs);
            if (rv != EXIT_SUCCESS) {
                goto failure;
            }
        }

        else {
            rv = vm_run_foreground(&vm, shell->pgid);
            if (rv != EXIT_SUCCESS) {
                goto failure;
            }
        }
status:
        if (vm.state == VS_IN_IF_STATEMENTS || vm.state == VS_IN_ELSE_STATEMENTS ||
            vm.state == VS_IN_ELIF_STATEMENTS || vm.state == VS_IN_LOOP_STATEMENTS) {
            body_status = vm.status;
        }
next:
        ++vm.command_position;
    }

    if (stmts->type != ST_NORMAL) {
        vm.status = body_status;
    }

    scratch->end = scratch_end;
    redirection_stop_if_needed(&vm);
    return vm_status_aggregate(&vm);

failure:
    scratch->end = scratch_end;
    redirection_stop_if_needed(&vm);
    if (shell && !shell->exit_requested) {
        shell->status = EXIT_FAILURE;
    }
    return rv;
}

/* vm_execute
 * Executes the VM in interactive mode.
 */
[[nodiscard]]
int vm_execute(Statements* restrict stmts, Shell* restrict shell, Arena* restrict scratch)
{
    assert(shell);
    assert(stmts);
    assert(scratch);
    if (!stmts || !stmts->head || !stmts->head->commands) {
        return EXIT_SUCCESS;
    }

    if (shell->pcs.job_number > 0) {
        vm_check_background(&shell->pcs, shell->interactive);
    }

    return vm_run(stmts, shell, scratch);
}
