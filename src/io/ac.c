/* Copyright ncsh (C) by Alex Eski 2025 */
/* ac.c: manage autocompletions via a prefix trie for ncsh */

#include <assert.h>
#include <stddef.h>

#include "../defines.h" // used for NCSH_MAX_INPUT
#include "../eskilib/str.h"
#include "ac.h"

Autocompletion_Node* ac_alloc(Arena* restrict arena)
{
    assert(arena);
    return arena_malloc(arena, 1, Autocompletion_Node);
}

/* Adding */

[[nodiscard]]
static bool ac_has_control_characters(Str string)
{
    for (size_t i = 0; i + 1 < string.length; ++i) {
        unsigned char c = (unsigned char)string.value[i];
        if (c < ' ' || c == 127) {
            return true;
        }
    }
    return false;
}

static void ac_weight_increase(Autocompletion_Node* restrict node)
{
    if (node->weight < UINT16_MAX) {
        ++node->weight;
    }
}

/* ac_child_add
 * Returns: the child of node for the letter, a new one when there wasn't one
 */
[[nodiscard]]
static Autocompletion_Node* ac_child_add(Autocompletion_Node* restrict node, char letter, Arena* restrict arena)
{
    Autocompletion_Node** link = &node->children;
    while (*link && (unsigned char)(*link)->letter < (unsigned char)letter) {
        link = &(*link)->next;
    }

    if (!*link || (*link)->letter != letter) {
        Autocompletion_Node* child = arena_malloc(arena, 1, Autocompletion_Node);
        *child = (Autocompletion_Node){.letter = letter, .weight = 1, .next = *link};
        *link = child;
        return child;
    }

#ifdef NCSH_AC_CHARACTER_WEIGHTING
    ac_weight_increase(*link);
#endif /* NCSH_AC_CHARACTER_WEIGHTING */
    return *link;
}

/* ac_best_update
 * A node changed: its weight, or what's in child, the one of its children that was changed.
 */
static void ac_best_update(Autocompletion_Node* restrict node, const Autocompletion_Node* restrict child)
{
    if (node->is_end_of_a_word && node->weight > node->best) {
        node->best = node->weight;
    }
    if (child && child->best > node->best) {
        node->best = child->best;
    }
}

void ac_add(Str string, Autocompletion_Node* restrict tree, Arena* restrict arena)
{
    assert(string.value); assert(string.length); assert(tree); assert(arena);
    if (!string.value || string.length < 2 || string.length > NCSH_MAX_INPUT || ac_has_control_characters(string)) {
        return;
    }

    Autocompletion_Node* path[NCSH_MAX_INPUT]; // the nodes of the word, after the root
    path[0] = tree;
    size_t n = string.length - 1; // it includes the null terminator
    for (size_t i = 0; i < n; ++i) {
        path[i + 1] = ac_child_add(path[i], string.value[i], arena);
    }

    ac_weight_increase(path[n]);
    path[n]->is_end_of_a_word = true;

    ac_best_update(path[n], NULL);
    for (size_t i = n; i > 0; --i) {
        ac_best_update(path[i - 1], path[i]);
    }
}

void ac_add_multiple(const Str* restrict strings, size_t count, Autocompletion_Node* restrict tree,
                     Arena* restrict arena)
{
    assert(strings); assert(tree); assert(arena);

    for (size_t i = 0; i < count; ++i) {
        ac_add(strings[i], tree, arena);
    }
}

/* Searching */

Autocompletion_Node* ac_child(const Autocompletion_Node* restrict node, char letter)
{
    assert(node);

    Autocompletion_Node* child = node->children;
    while (child && child->letter != letter) {
        child = child->next;
    }
    return child;
}

Autocompletion_Node* ac_find(const char* restrict prefix, Autocompletion_Node* restrict tree)
{
    assert(prefix); assert(tree);

    Autocompletion_Node* node = tree;
    for (; *prefix && node; ++prefix) {
        node = ac_child(node, *prefix);
    }
    return node;
}

typedef struct {
    Autocompletion* matches;
    size_t count;
    char text[NCSH_MAX_INPUT]; // the letters from where the search started to the current node
    size_t text_len;
    Arena* arena;
} Autocompletion_Search;

static void ac_matches_add(const Autocompletion_Node* restrict node, Autocompletion_Search* restrict search)
{
    for (const Autocompletion_Node* child = node->children; child; child = child->next) {
        if (search->count == NCSH_MAX_AUTOCOMPLETION_MATCHES) {
            return;
        }

        search->text[search->text_len++] = child->letter;
        if (child->is_end_of_a_word) {
            search->matches[search->count++] = (Autocompletion){
                .weight = child->weight, .value = estrndup(search->text, search->text_len, search->arena)};
        }
        ac_matches_add(child, search);
        --search->text_len;
    }
}

size_t ac_get(const char* restrict search, Autocompletion* restrict matches, Autocompletion_Node* restrict tree,
              Arena* restrict arena)
{
    assert(search); assert(matches); assert(tree); assert(arena);

    const Autocompletion_Node* prefix = ac_find(search, tree);
    if (!prefix) {
        return 0;
    }

    Autocompletion_Search state = {.matches = matches, .arena = arena};
    ac_matches_add(prefix, &state);
    return state.count;
}

bool ac_first(const char* restrict search, char* restrict match, Autocompletion_Node* restrict tree)
{
    assert(search); assert(match); assert(tree);

    match[0] = '\0';
    const Autocompletion_Node* node = ac_find(search, tree);
    if (!node) {
        return false;
    }

    uint16_t best = 0; // without the weight of search itself
    for (const Autocompletion_Node* child = node->children; child; child = child->next) {
        best = child->best > best ? child->best : best;
    }
    if (!best) {
        return false;
    }

    // best of a node is the weight of its own word or best of one of its children: follow it to the word
    size_t n = 0;
    do {
        node = node->children;
        while (node->best != best) {
            node = node->next;
        }
        match[n++] = node->letter;
    } while (!node->is_end_of_a_word || node->weight != best);
    match[n] = '\0';

    if (((unsigned char)match[0] & 0xC0) == 0x80) { // the rest of a utf-8 character that search has the start of
        match[0] = '\0';
        return false;
    }
    return true;
}
