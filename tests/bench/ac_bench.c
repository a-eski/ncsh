#include "../../src/defines.h" // used for macro NCSH_MAX_AUTOCOMPLETION_MATCHES
#include "../etest.h"
#include "../../src/io/ac.h"
#include "../lib/arena_test_helper.h"

void ac_bench()
{
    ARENA_TEST_SETUP;
    SCRATCH_ARENA_TEST_SETUP;

    Autocompletion_Node* tree = ac_alloc(&arena);
    eassert(tree != NULL);

    ac_add(Str_Lit("ls"), tree, &arena);
    ac_add(Str_Lit("ls | wc -c"), tree, &arena);
    ac_add(Str_Lit("ls | sort"), tree, &arena);
    ac_add(Str_Lit("ls | sort | wc -c"), tree, &arena);
    ac_add(Str_Lit("ls > t.txt"), tree, &arena);
    ac_add(Str_Lit("cat t.txt"), tree, &arena);
    ac_add(Str_Lit("rm t.txt"), tree, &arena);
    ac_add(Str_Lit("ss"), tree, &arena);
    ac_add(Str_Lit("nvim"), tree, &arena);
    ac_add(Str_Lit("nvim ."), tree, &arena);
    ac_add(Str_Lit("ls"), tree, &arena);
    ac_add(Str_Lit("ls"), tree, &arena);
    ac_add(Str_Lit("z ncsh"), tree, &arena);
    ac_add(Str_Lit("make ud"), tree, &arena);
    ac_add(Str_Lit("ls -a"), tree, &arena);
    ac_add(Str_Lit("echo hello"), tree, &arena);
    ac_add(Str_Lit("version"), tree, &arena);
    ac_add(Str_Lit("history"), tree, &arena);
    ac_add(Str_Lit("./bin/ncsh"), tree, &arena);
    ac_add(Str_Lit("z ncsh2"), tree, &arena);
    ac_add(Str_Lit("nvim src/io/io.c"), tree, &arena);
    ac_add(Str_Lit("nvim ."), tree, &arena);
    ac_add(Str_Lit("git diff"), tree, &arena);
    ac_add(Str_Lit("git restore"), tree, &arena);
    ac_add(Str_Lit("git restore src/io.c"), tree, &arena);
    ac_add(Str_Lit("git restore src/io/io.c"), tree,
           &arena);
    ac_add(Str_Lit("nvim src/arena.c"), tree, &arena);
    ac_add(Str_Lit("z print"), tree, &arena);
    ac_add(Str_Lit("z rm /home/alex/io"), tree, &arena);
    ac_add(Str_Lit("z rm /home/alex/io/usr/local"), tree, &arena);
    ac_add(Str_Lit("z rm /home/alex/ncsh/development/cash"), tree, &arena);
    ac_add(Str_Lit("z rm /home/alex/ncsh/development/curses"), tree, &arena);
    ac_add(Str_Lit("z rm /home/alex/../"), tree, &arena);
    ac_add(Str_Lit("z io"), tree, &arena);
    ac_add(Str_Lit("pwd"), tree, &arena);
    ac_add(Str_Lit("z"), tree, &arena);
    ac_add(Str_Lit("nvim makefile"), tree, &arena);
    ac_add(Str_Lit("git diff makefile"), tree, &arena);
    ac_add(Str_Lit("git restore makefile"), tree, &arena);
    ac_add(Str_Lit("git pull origin main"), tree, &arena);
    ac_add(Str_Lit("z eskilib"), tree, &arena);
    ac_add(Str_Lit("git config pull.rebase true"), tree, &arena);
    ac_add(Str_Lit("nvim src/z/z.c"), tree, &arena);
    ac_add(Str_Lit("nvim src/io/input.c"), tree, &arena);
    ac_add(Str_Lit("nvim src/ncsh.c"), tree, &arena);
    ac_add(Str_Lit("echo 'hello'"), tree, &arena);
    ac_add(Str_Lit("nvim src/vm"), tree, &arena);
    ac_add(Str_Lit("ls | sort"), tree, &arena);
    ac_add(Str_Lit("nvim src/defines.h"), tree, &arena);
    ac_add(Str_Lit("ls -a --color"), tree, &arena);
    ac_add(Str_Lit("m l"), tree, &arena);
    ac_add(Str_Lit("m check"), tree, &arena);
    ac_add(Str_Lit("nvim src/z/fzf.c"), tree, &arena);
    ac_add(Str_Lit("nvim src/vm/vm.c"), tree, &arena);
    ac_add(Str_Lit("make"), tree, &arena);
    ac_add(Str_Lit("sudo make install"), tree, &arena);
    ac_add(Str_Lit("cd ncsh2"), tree, &arena);
    ac_add(Str_Lit("make -B"), tree, &arena);
    ac_add(Str_Lit("git branch"), tree, &arena);
    ac_add(Str_Lit("git add ."), tree, &arena);
    ac_add(Str_Lit("nvim .gitignore"), tree, &arena);
    ac_add(Str_Lit("git rm Z_CORPUS"), tree, &arena);
    ac_add(Str_Lit("git rm -r Z_CORPUS"), tree, &arena);
    ac_add(Str_Lit("git rm -r Z_ADD_CORPUS"), tree, &arena);
    ac_add(Str_Lit("git push -u origin fuzz-testing-and-longjmp"), tree,
           &arena);
    ac_add(Str_Lit("cd .."), tree, &arena);
    ac_add(Str_Lit("git clone https://github.com/a-eski/ncsh.git ./ncsh3"), tree, &arena);
    ac_add(Str_Lit("cd ncsh3"), tree, &arena);
    ac_add(Str_Lit("z ncsh3"), tree, &arena);
    ac_add(Str_Lit("z '.config'"), tree, &arena);
    ac_add(Str_Lit("cd nvim"), tree, &arena);
    ac_add(Str_Lit("git stash"), tree, &arena);
    ac_add(Str_Lit("z .."), tree, &arena);
    ac_add(Str_Lit("cd ncsh"), tree, &arena);
    ac_add(Str_Lit("z rm /home/alex/ncsh2/ncsh3"), tree, &arena);
    ac_add(Str_Lit("m fz"), tree, &arena);
    ac_add(Str_Lit("z rm /home/alex/ncsh2/ncsh2"), tree, &arena);
    ac_add(Str_Lit("make clean"), tree, &arena);
    ac_add(Str_Lit("z src"), tree, &arena);
    ac_add(Str_Lit("vv"), tree, &arena);
    ac_add(Str_Lit("cd src"), tree, &arena);
    ac_add(Str_Lit("z ncsh2/src"), tree, &arena);
    ac_add(Str_Lit("z rm /home/alex/ncsh3/ncsh2"), tree, &arena);
    ac_add(Str_Lit("z rm /home/alex/ncsh2/eskilib"), tree, &arena);
    ac_add(Str_Lit("nvim ncsh"), tree, &arena);
    ac_add(Str_Lit("nvim src/io"), tree, &arena);
    ac_add(Str_Lit("nvim src/io/terminal.c"), tree, &arena);
    ac_add(Str_Lit(":w"), tree, &arena);
    ac_add(Str_Lit("git restore src/io/terminal.c"), tree,
           &arena);
    ac_add(Str_Lit("clear"), tree, &arena);
    ac_add(Str_Lit("make l"), tree, &arena);
    ac_add(Str_Lit("nvim src"), tree, &arena);
    ac_add(Str_Lit("git switch -c sigwinch"), tree, &arena);
    ac_add(Str_Lit("make fuzz_parser"), tree, &arena);
    ac_add(Str_Lit("nvim io.c"), tree, &arena);
    ac_add(Str_Lit("history rm vim"), tree, &arena);
    ac_add(Str_Lit("history rm 'vim .'"), tree, &arena);
    ac_add(Str_Lit("nvim README.md"), tree, &arena);
    ac_add(Str_Lit("make fuzz_history"), tree, &arena);
    ac_add(Str_Lit("/bin/bash"), tree, &arena);
    ac_add(Str_Lit("git push -u origin sigwinch"), tree, &arena);
    ac_add(Str_Lit("nvim src/io/autocompletions.c"), tree,
           &arena);
    ac_add(Str_Lit("m ba"), tree, &arena);
    ac_add(Str_Lit("make tac"), tree, &arena);
    ac_add(Str_Lit("make ba"), tree, &arena);
    ac_add(Str_Lit("git commit -m 'trie optimizations: switch back impl'"), tree, &arena);
    ac_add(Str_Lit("git push"), tree, &arena);
    ac_add(Str_Lit("git rm Z_CORPUS/.gitignore"), tree, &arena);
    ac_add(Str_Lit("git rm Z_ADD_CORPUS"), tree, &arena);
    ac_add(Str_Lit("git rm Z_ADD_CORPUS/.gitignore"), tree, &arena);
    ac_add(Str_Lit("git rm NCSH_AUTOCOMPLETIONS_CORPUS/.gitignore"), tree, &arena);
    ac_add(Str_Lit("git rm NCSH_AUTOCOMPLETIONS_CORPUS"), tree, &arena);
    ac_add(Str_Lit("git rm NCSH_HISTORY_CORPUS/.gitignore"), tree, &arena);
    ac_add(Str_Lit("git rm NCSH_PARSER_CORPUS/.gitignore"), tree, &arena);
    ac_add(Str_Lit("nvim"), tree, &arena);
    ac_add(Str_Lit("nvim src/noninteractive.c"), tree, &arena);
    ac_add(Str_Lit("make bpv"), tree, &arena);
    ac_add(Str_Lit("make thta"), tree, &arena);
    ac_add(Str_Lit("git restore *"), tree, &arena);
    ac_add(Str_Lit("git restore tests/autocompletions_tests.c"), tree, &arena);
    ac_add(Str_Lit("git restore src/io/history.h"), tree, &arena);
    ac_add(Str_Lit("nvim src/vm/vm.c"), tree, &arena);
    ac_add(Str_Lit("nvim src/io/ncreadlin.c"), tree, &arena);
    ac_add(Str_Lit("nvim src/io/ncio.c"), tree, &arena);
    ac_add(Str_Lit("nvim tests"), tree, &arena);
    ac_add(Str_Lit("make at"), tree, &arena);
    ac_add(Str_Lit("nvim acceptance_tests/tests"), tree, &arena);
    ac_add(Str_Lit("nvim acceptance_tests/tests/common.rb"), tree, &arena);
    ac_add(Str_Lit("ls"), tree, &arena);
    ac_add(Str_Lit("ls"), tree, &arena);
    ac_add(Str_Lit("ls -a"), tree, &arena);
    ac_add(Str_Lit("nvim ."), tree, &arena);
    ac_add(Str_Lit("nvim ."), tree, &arena);
    ac_add(Str_Lit("nvim ."), tree, &arena);
    ac_add(Str_Lit("git diff"), tree, &arena);
    ac_add(Str_Lit("nvim src/io/io.c"), tree, &arena);
    ac_add(Str_Lit("nvim ."), tree, &arena);
    ac_add(Str_Lit("z ncsh2"), tree, &arena);
    ac_add(Str_Lit("nvim src/io/io.c"), tree, &arena);
    ac_add(Str_Lit("nvim src"), tree, &arena);
    ac_add(Str_Lit("git stash pop"), tree, &arena);
    ac_add(Str_Lit("nvim ."), tree, &arena);
    ac_add(Str_Lit("make ud"), tree, &arena);
    ac_add(Str_Lit("./bin/ncsh"), tree, &arena);
    ac_add(Str_Lit("git diff"), tree, &arena);
    ac_add(Str_Lit("nvim src/io"), tree, &arena);
    ac_add(Str_Lit("git stash pop"), tree, &arena);
    ac_add(Str_Lit("nvim ."), tree, &arena);
    ac_add(Str_Lit("make l"), tree, &arena);
    ac_add(Str_Lit("ls -a --color"), tree, &arena);
    ac_add(Str_Lit("version"), tree, &arena);

    Autocompletion autocomplete[NCSH_MAX_AUTOCOMPLETION_MATCHES] = {0};

    size_t match_count = ac_get("l", autocomplete, tree, &scratch_arena);
    match_count = ac_get("ls", autocomplete, tree, &scratch_arena);
    match_count = ac_get("n", autocomplete, tree, &scratch_arena);
    match_count = ac_get("nv", autocomplete, tree, &scratch_arena);
    match_count = ac_get("nvi", autocomplete, tree, &scratch_arena);
    match_count = ac_get("nvim", autocomplete, tree, &scratch_arena);
    match_count = ac_get("v", autocomplete, tree, &scratch_arena);
    match_count = ac_get("ve", autocomplete, tree, &scratch_arena);
    match_count = ac_get("m", autocomplete, tree, &scratch_arena);
    match_count = ac_get("ma", autocomplete, tree, &scratch_arena);
    match_count = ac_get("mak", autocomplete, tree, &scratch_arena);
    match_count = ac_get("make", autocomplete, tree, &scratch_arena);
    match_count = ac_get("g", autocomplete, tree, &scratch_arena);
    match_count = ac_get("gi", autocomplete, tree, &scratch_arena);
    match_count = ac_get("git", autocomplete, tree, &scratch_arena);
    match_count = ac_get("git ", autocomplete, tree, &scratch_arena);
    match_count = ac_get("git d", autocomplete, tree, &scratch_arena);
    match_count = ac_get("git di", autocomplete, tree, &scratch_arena);
    match_count = ac_get("git dif", autocomplete, tree, &scratch_arena);
    match_count = ac_get("git diff", autocomplete, tree, &scratch_arena);
    eassert(match_count);

    ARENA_TEST_TEARDOWN;
    SCRATCH_ARENA_TEST_TEARDOWN;
}

int main()
{
    ac_bench();
}
