/* Fuzzes ncsh-bash's input handling: preparing bash prompts for bestline, ghost text hints, and tab completion
 * (finding the word under the cursor, escaping, building the completed line).
 * Completion reads the current directory and PATH, it never writes. */

#define NCSH_BASH_TEST
#include "../../src/bash/ncsh_bash.c"

extern char** environ;
static int devnull;
static char dir[] = "/tmp/ncsh_bash_fuzz_XXXXXX";

static void cleanup(void)
{
    char cmd[sizeof(dir) + 32];
    snprintf(cmd, sizeof(cmd), "/bin/rm -rf '%s'", dir); // absolute path, PATH is changed below
    if (system(cmd)) {
        perror("ncsh_bash_fuzz: cleanup failed");
    }
}

int LLVMFuzzerInitialize(int* argc, char*** argv)
{
    (void)argc;
    (void)argv;
    (void)nb_readline;
    (void)nb_z;
    (void)nb_history;
    (void)nb_init_script;
    tty_init_caps();
    if (!nb_init(environ)) {
        abort();
    }
    devnull = open("/dev/null", O_WRONLY);
    current_hint = arena_malloc(&shell.arena, NCSH_MAX_INPUT, char);
    ac_tree = ac_alloc(&shell.arena);
    const char* history[] = {"git status", "git commit -m 'message'", "ls -la", "cd ~/projects", "echo \"$HOME\""};
    for (size_t i = 0; i < sizeof(history) / sizeof(history[0]); ++i) {
        ac_add((char*)history[i], strlen(history[i]) + 1, ac_tree, &shell.arena);
    }
    setenv("NCSH_BASH_CMDS", "fuzz_function\nfuzz_alias\ncd\necho", 1);

    // complete against a small directory and PATH, scanning the real PATH on every input makes the fuzzer crawl
    if (!mkdtemp(dir) || chdir(dir)) {
        abort();
    }
    atexit(cleanup);
    const char* files[] = {"file one.txt", "file_two", ".hidden", "sub/inner", "bin/fuzzcmd", "bin/fuzzcmd2"};
    mkdir("sub", 0755);
    mkdir("bin", 0755);
    for (size_t i = 0; i < sizeof(files) / sizeof(files[0]); ++i) {
        int fd = open(files[i], O_WRONLY | O_CREAT, 0755);
        if (fd >= 0) {
            close(fd);
        }
    }
    char path[sizeof(dir) + 8];
    snprintf(path, sizeof(path), "%s/bin", dir);
    setenv("PATH", path, 1);
    setenv("HOME", dir, 1);
    return 0;
}

int LLVMFuzzerTestOneInput(const uint8_t* Data, size_t Size)
{
    if (Size >= NCSH_MAX_INPUT) {
        return 0; // bestline buffers are bounded by the terminal, not the fuzzer
    }

    char* input = malloc(Size + 1);
    memcpy(input, Data, Size);
    input[Size] = '\0';

    Arena scratch = shell.scratch;
    (void)nb_prompt_prepare(input, devnull, &scratch);

    const char* ansi1;
    const char* ansi2;
    (void)nb_hints(input, &ansi1, &ansi2);

    size_t len = strlen(input);
    bestlineCompletions at_end = {0}; // bestlineFreeCompletions doesn't reset, use a new one per call
    nb_completion(input, (int)len, &at_end);
    bestlineFreeCompletions(&at_end);
    bestlineCompletions in_middle = {0};
    nb_completion(input, (int)(len / 2), &in_middle);
    bestlineFreeCompletions(&in_middle);

    free(input);
    return 0;
}
