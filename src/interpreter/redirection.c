/* Copyright ncsh (C) by Alex Eski 2025 */
/* redirection.c: IO Redirection */

#include <assert.h>
#include <fcntl.h>
#include <string.h>
#include <unistd.h>

#include "../debug.h"
#include "../defines.h"
#include "../ttyio/ttyio.h"
#include "parse.h"
#include "vm_types.h"
#include "word.h"

// extern int vm_output_fd; // from vm.c, used as fd for writing to stdout
// extern int vm_error_fd; // from vm.c, used as fd for writing to stderr

[[nodiscard]]
static inline int output_redirection_oflags_get(bool append)
{
    return append ? O_WRONLY | O_CREAT | O_APPEND : O_WRONLY | O_CREAT | O_TRUNC;
}

void stdout_redirection_start(char* restrict file, bool append, Output_Redirect_IO* restrict io)
{
    assert(file);
    assert(io);

    io->fd_stdout = open(file, output_redirection_oflags_get(append), 0644);
    if (io->fd_stdout == -1) {
        tty_perrorf("ncsh: Invalid file handle '%s' for output redirection", file);
        return;
    }

    io->original_stdout = dup(STDOUT_FILENO);
    dup2(io->fd_stdout, STDOUT_FILENO);
    // vm_output_fd = io->fd_stdout;

    close(io->fd_stdout);
}

void stdout_redirection_stop(int original_stdout)
{
    assert(original_stdout >= 0);
    if (original_stdout < 0)
        return;
    dup2(original_stdout, STDOUT_FILENO);
    // vm_output_fd = original_stdout;
}

void stdin_redirection_start(char* restrict file, Input_Redirect_IO* restrict io)
{
    assert(file);
    assert(io);

    io->fd = open(file, O_RDONLY);
    if (io->fd == -1) {
        tty_perrorf("ncsh: Invalid file handle '%s' for input redirection", file);
        return;
    }

    io->original_stdin = dup(STDIN_FILENO);
    dup2(io->fd, STDIN_FILENO);

    close(io->fd);
}

void stdin_redirection_stop(int original_stdin)
{
    dup2(original_stdin, STDIN_FILENO);
}

void stderr_redirection_start(char* restrict file, bool append, Output_Redirect_IO* restrict io)
{
    assert(file);
    assert(io);

    io->fd_stderr = open(file, output_redirection_oflags_get(append), 0644);
    if (io->fd_stderr == -1) {
        tty_perrorf("ncsh: Invalid file handle '%s' for error redirection", file);
        return;
    }

    io->original_stderr = dup(STDERR_FILENO);
    dup2(io->fd_stderr, STDERR_FILENO);
    // vm_error_fd = io->fd_stderr;

    close(io->fd_stderr);
}

void stderr_redirection_stop(int original_stderr)
{
    assert(original_stderr >= 1);
    if (original_stderr < 0)
        return;
    dup2(original_stderr, STDERR_FILENO);
    // vm_error_fd = original_stderr;
}

void stdout_and_stderr_redirection_start(char* restrict file, bool append, Output_Redirect_IO* restrict io)
{
    assert(file);
    assert(io);

    int file_descriptor = open(file, output_redirection_oflags_get(append), 0644);
    if (file_descriptor == -1) {
        io->fd_stdout = -1;
        io->fd_stderr = -1;
        tty_perrorf("ncsh: Invalid file handle '%s' for output & error redirection", file);
        return;
    }
    io->fd_stdout = file_descriptor;
    io->fd_stderr = file_descriptor;

    io->original_stdout = dup(STDOUT_FILENO);
    io->original_stderr = dup(STDERR_FILENO);
    dup2(file_descriptor, STDOUT_FILENO);
    dup2(file_descriptor, STDERR_FILENO);
    // vm_output_fd = file_descriptor;
    // vm_error_fd = file_descriptor;

    close(file_descriptor);
}

void stdout_and_stderr_redirection_stop(Output_Redirect_IO* restrict io)
{
    assert(io);

    dup2(io->original_stdout, STDOUT_FILENO);
    // vm_output_fd = io->original_stdout;
    dup2(io->original_stderr, STDERR_FILENO);
    // vm_error_fd = io->original_stderr;
}

[[nodiscard]]
int redirection_start_if_needed(Vm_Data* restrict vm)
{
    assert(vm); assert(vm->stmts);

    // the target is a word too: > "$dir/out file.txt"
    char* filename = vm->stmts->redirect_filename;
    if (vm->stmts->redirect_type != RT_NONE && filename && vm->sh &&
        word_needs_expansion((Str){.value = filename, .length = strlen(filename) + 1})) {
        Str* expanded = word_expand_str((Str){.value = filename, .length = strlen(filename) + 1}, WF_NONE, vm->sh, vm->s);
        if (!expanded) {
            return EXIT_FAILURE_CONTINUE;
        }
        filename = expanded->value;
    }

    switch (vm->stmts->redirect_type) {
    case RT_OUT:
    case RT_OUT_APPEND: {
        stdout_redirection_start(filename, vm->stmts->redirect_type == RT_OUT_APPEND,
                                 &vm->output_redirect_io);
        if (vm->output_redirect_io.fd_stdout == -1) {
            return EXIT_FAILURE_CONTINUE;
        }
        debug("started stdout redirection");
        break;
    }
    case RT_IN:
    case RT_IN_APPEND: {
        // TODO: support stdin append redirection
        stdin_redirection_start(filename, &vm->input_redirect_io);
        if (vm->input_redirect_io.fd == -1) {
            return EXIT_FAILURE_CONTINUE;
        }
        debug("started stdin redirection");
        break;
    }
    case RT_ERR:
    case RT_ERR_APPEND: {
        stderr_redirection_start(filename, vm->stmts->redirect_type == RT_ERR_APPEND,
                                 &vm->output_redirect_io);
        if (vm->output_redirect_io.fd_stderr == -1) {
            return EXIT_FAILURE_CONTINUE;
        }
        debug("started stderr redirection");
        break;
    }
    case RT_OUT_ERR:
    case RT_OUT_ERR_APPEND: {
        stdout_and_stderr_redirection_start(filename,
                                            vm->stmts->redirect_type == RT_OUT_ERR_APPEND, &vm->output_redirect_io);
        if (vm->output_redirect_io.fd_stdout == -1) {
            return EXIT_FAILURE_CONTINUE;
        }
        debug("started stdout and stderr redirection");
        break;
    }
    case RT_NONE: {
        return EXIT_SUCCESS;
    }
    }

    return EXIT_SUCCESS;
}

void redirection_stop_if_needed(Vm_Data* restrict vm)
{
    assert(vm);

    if (vm->output_redirect_io.fd_stdout > 0) {
        stdout_redirection_stop(vm->output_redirect_io.original_stdout);
        debug("stopped stdout redirection");
    }

    if (vm->input_redirect_io.fd > 0) {
        stdin_redirection_stop(vm->input_redirect_io.original_stdin);
        debug("stopped stdin redirection");
    }

    if (vm->output_redirect_io.fd_stderr > 0) {
        stderr_redirection_stop(vm->output_redirect_io.original_stderr);
        vm->output_redirect_io.fd_stderr = 0;
        debug("stopped stderr redirection");
    }

    if (vm->output_redirect_io.fd_stdout > 0 && vm->output_redirect_io.fd_stderr > 0) {
        stdout_and_stderr_redirection_stop(&vm->output_redirect_io);
        debug("stopped stdout and stderr redirection");
    }
}
