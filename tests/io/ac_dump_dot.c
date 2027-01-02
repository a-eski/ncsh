/* Copyright ncsh (C) by Alex Eski 2025 */
/* ac_dump_dot.c: writes the trie of a history file as a graph to ./trie, for graphviz (make dumpdot) */

#include <linux/limits.h>
#include <stdio.h>
#include <stdlib.h>

#include "../../src/io/ac.h"
#include "../../src/io/bestline.h"
#include "../lib/arena_test_helper.h"

static Autocompletion_Node* tree;
static Arena* tree_arena;

static void on_history_loaded(const char* in, int n)
{
    ac_add(Str((char*)in, (size_t)n), tree, tree_arena);
}

static void dump_node(FILE* restrict file, const Autocompletion_Node* restrict node)
{
    for (const Autocompletion_Node* child = node->children; child; child = child->next) {
        const char* escape = child->letter == '"' || child->letter == '\\' ? "\\" : "";
        fprintf(file, "    Node_%p [label=\"%s%c\"]\n", (const void*)child, escape, child->letter);
        fprintf(file, "    Node_%p -> Node_%p\n", (const void*)node, (const void*)child);
        dump_node(file, child);
    }
}

int main(int argc, char** argv)
{
    ARENA_TEST_SETUP;
    tree_arena = &arena;
    tree = ac_alloc(&arena);

    char path[PATH_MAX];
    const char* home = getenv("HOME");
    snprintf(path, sizeof(path), "%s/.config/ncsh/ncsh_history", home ? home : "");
    bestlineSetOnHistoryLoadedCallback(on_history_loaded);
    if (bestlineHistoryLoad(argc > 1 ? argv[1] : path)) {
        perror("Could not load the history file");
        return EXIT_FAILURE;
    }

    FILE* file = fopen("./trie", "w");
    if (!file) {
        perror("Could not open ./trie");
        return EXIT_FAILURE;
    }
    fprintf(file, "digraph Trie {\n    Node_%p [label=\"\"]\n", (const void*)tree);
    dump_node(file, tree);
    fprintf(file, "}\n");
    fclose(file);

    bestlineHistoryFree();
    ARENA_TEST_TEARDOWN;
    return EXIT_SUCCESS;
}
