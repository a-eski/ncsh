/* Copyright ncsh (C) by Alex Eski 2024 */
/* ac.h: interact with prefix trie to manage autocompletions */
/* Based on eskilib etrie prefix trie implementation */
/* References the trie as 'tree' just because its easier to type... haha.. */

#pragma once

#include <stddef.h>
#include <stdint.h>

#include "../arena.h"
#include "../eskilib/str.h"

/* struct Autocompletion_Node
 * Prefix tree (trie) for storing autocomplete possibilities, each node is one letter.
 * The children are a list and not an array with all letters: there's a node for nearly every character in the history,
 * and most of them have one child.
 */
typedef struct Autocompletion_Node_ {
    struct Autocompletion_Node_* children; // the first one, they're in the order of their letters
    struct Autocompletion_Node_* next;     // the next child of the same parent
    uint16_t weight;                       // of the word that ends here: more when it's added again
    uint16_t best;                         // the highest weight of the words that end here or below
    char letter;
    bool is_end_of_a_word;
} Autocompletion_Node;

/* struct Autocompletion
 * Used for storing results of autocompletion matching
 */
typedef struct {
    uint16_t weight;
    Str value; // what comes after the text that was searched for
} Autocompletion;

/* ac_alloc
 * Allocates the root of the trie using the passed in arena.
 * Returns: the root of the trie
 */
[[nodiscard]]
Autocompletion_Node* ac_alloc(Arena* restrict arena);

/* ac_add
 * Add a command, or more weight to one that was added before.
 * Does nothing when it's longer than NCSH_MAX_INPUT, or has control characters: those can't be shown after the cursor.
 */
void ac_add(Str string, Autocompletion_Node* restrict tree, Arena* restrict arena);

void ac_add_multiple(const Str* restrict strings, size_t count, Autocompletion_Node* restrict tree,
                     Arena* restrict arena);

/* ac_child
 * Returns: the child of node for the letter, NULL without one
 */
[[nodiscard]]
Autocompletion_Node* ac_child(const Autocompletion_Node* restrict node, char letter);

/* ac_find
 * Walk the trie to find the prefix.
 * Returns: the node of its last letter, NULL if nothing starts with the prefix
 */
[[nodiscard]]
Autocompletion_Node* ac_find(const char* restrict prefix, Autocompletion_Node* restrict tree);

/* ac_get
 * Gets the matches in alphabetical order, up to NCSH_MAX_AUTOCOMPLETION_MATCHES: matches has room for as many.
 * Returns: number of matches (0 if no matches)
 */
[[nodiscard]]
size_t ac_get(const char* restrict search, Autocompletion* restrict matches, Autocompletion_Node* restrict tree,
              Arena* restrict arena);

/* ac_first
 * Gets the match with the highest weight, the first one in alphabetical order when several have it.
 * match: has room for NCSH_MAX_INPUT characters, it's empty if there's no match.
 * Returns: whether there's a match
 */
[[nodiscard]]
bool ac_first(const char* restrict search, char* restrict match, Autocompletion_Node* restrict tree);
