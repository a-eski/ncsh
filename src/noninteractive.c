/* Copyright ncsh (C) by Alex Eski 2027 */
/* noninteractive.c: run a script, stdin or -c COMMANDS, see noninteractive.h */

#define _POSIX_C_SOURCE 200809L

#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "defines.h"
#include "env.h"
#include "interpreter/exec.h"
#include "interpreter/interpreter.h"
#include "interpreter/script.h"
#include "io/bestout.h"
#include "noninteractive.h"
#include "startup.h"
#include "ttyio/ttyio.h"
#include "vars.h"

/* noninteractive_read_all
 * Read everything from fd into a malloc'd buffer.
 * Returns: the buffer (caller frees) or NULL on failure, with errno set.
 */
[[nodiscard]]
static char* noninteractive_read_all(int fd, size_t* restrict len)
{
    size_t capacity = 4096;
    size_t n = 0;
    char* buf = malloc(capacity);
    if (!buf) {
        return NULL;
    }

    while (true) {
        if (n == capacity) {
            capacity *= 2;
            char* bigger = realloc(buf, capacity);
            if (!bigger) {
                free(buf);
                return NULL;
            }
            buf = bigger;
        }
        ssize_t bytes = read(fd, buf + n, capacity - n);
        if (bytes == 0) {
            break;
        }
        if (bytes < 0) {
            if (errno == EINTR) {
                continue;
            }
            int read_errno = errno;
            free(buf);
            errno = read_errno;
            return NULL;
        }
        n += (size_t)bytes;
    }

    *len = n;
    return buf;
}

int script_run(Script* restrict script, const char* restrict name, Shell* restrict shell)
{
    int rv;
    while (interpreter_run_next(shell, script, 1, &rv, shell->scratch)) {
        if (rv == EXIT_SUCCESS_END) {
            break;
        }
        if (rv == EXIT_SYNTAX_ERROR || rv == EXIT_INCOMPLETE) {
            tty_fprintln(stderr, "ncsh: %s: line %zu: syntax error", name, script->cmd_line);
            return 2;
        }
        if (rv == EXIT_FAILURE) {
            return EXIT_FAILURE;
        }
    }
    if (script->unterminated) {
        tty_fprintln(stderr, "ncsh: %s: line %zu: unexpected end of file", name, script->cmd_line);
        return 2;
    }

    exec_exit_trap(shell, shell->scratch);
    return shell->status;
}

int source_open(const Options* restrict options, Script* restrict script, char** restrict buffer)
{
    *buffer = NULL;
    if (options->command) {
        *script = script_init((Str){.value = (char*)options->command, .length = strlen(options->command)});
        return 0;
    }
    if (!options->file) {
        // stdin is read as the script runs: commands in it can read the lines after them (read, cat)
        *script = script_init_fd(STDIN_FILENO);
        return 0;
    }

    int fd = open(options->file, O_RDONLY | O_CLOEXEC);
    if (fd < 0) {
        int open_errno = errno;
        tty_fprintln(stderr, "ncsh: %s: %s", options->file, strerror(open_errno));
        return open_errno == ENOENT ? 127 : 126;
    }
    size_t len = 0;
    *buffer = noninteractive_read_all(fd, &len);
    int read_errno = errno;
    close(fd);
    if (!*buffer) {
        tty_fprintln(stderr, "ncsh: %s: %s", options->file, strerror(read_errno));
        return 126;
    }
    *script = script_init((Str){.value = *buffer, .length = len});
    return 0;
}

bool noninteractive_init(Shell* restrict shell, const Options* restrict options, char** restrict envp)
{
    if (!startup_arenas(shell)) {
        bestlineWriteStr(STDERR_FILENO, Str_Lit("ncsh: could not start up, not enough memory available.\n"));
        return false;
    }
    shell->interactive = false;
    // signals the shell was started with ignored stay ignored, and trap shows them, like bash (CI runners start
    // processes with SIGPIPE ignored)
    for (int sig = 1; sig < 64; ++sig) {
        struct sigaction current;
        if (sig != SIGKILL && sig != SIGSTOP && !sigaction(sig, NULL, &current) && current.sa_handler == SIG_IGN) {
            shell->traps[sig] = Str_Lit("");
            shell->trap_locked |= (uint64_t)1 << sig;
        }
    }
    env_new(shell, envp, &shell->arena);
    vars_new(shell);
    shell->pid = getpid();
    shell->start_time = (long)time(NULL);
    shell->name = Str_Get((char*)options->name);
    startup_shell(shell, options);
    startup_profiles(shell, options);
    return true;
}
