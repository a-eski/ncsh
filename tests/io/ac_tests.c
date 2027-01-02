#include <stdlib.h>
#include <string.h>

#include "../../src/defines.h" // used for macro NCSH_MAX_AUTOCOMPLETION_MATCHES
#include "../etest.h"
#include "../../src/io/ac.h"
#include "../lib/arena_test_helper.h"

void ac_add_length_mismatch_test()
{
    ARENA_TEST_SETUP;

    Autocompletion_Node* tree = ac_alloc(&arena);
    eassert(tree != NULL);

    Str string = {.value = "and", .length = 3};
    ac_add(string, tree, &arena);

    // not crashing is a test pass here

    ARENA_TEST_TEARDOWN;
}

void ac_add_test()
{
    ARENA_TEST_SETUP;

    Autocompletion_Node* tree = ac_alloc(&arena);
    eassert(tree != NULL);

    Str string = {.value = "and", .length = 4};
    ac_add(string, tree, &arena);

    // sanity check: unrelated letters are null
    eassert(ac_child(tree, 'b') == NULL);
    eassert(ac_child(tree, 'c') == NULL);
    eassert(ac_child(tree, 'd') == NULL);
    eassert(ac_child(tree, 'e') == NULL);

    Autocompletion_Node* first_node = ac_child(tree, 'a');
    eassert(first_node != NULL);
    eassert(first_node->is_end_of_a_word == false);
    eassert(ac_child(first_node, 'b') == NULL); // sanity check
    Autocompletion_Node* second_node = ac_child(first_node, 'n');
    eassert(second_node != NULL);
    eassert(second_node->is_end_of_a_word == false);
    eassert(ac_child(second_node, 'b') == NULL); // sanity check
    Autocompletion_Node* third_node = ac_child(second_node, 'd');
    eassert(third_node != NULL);
    eassert(third_node->is_end_of_a_word == true);
    eassert(ac_child(third_node, 'b') == NULL); // sanity check

    ARENA_TEST_TEARDOWN;
}

void ac_add_spaces_test()
{
    ARENA_TEST_SETUP;

    Autocompletion_Node* tree = ac_alloc(&arena);
    eassert(tree != NULL);

    Str string = {.value = "ls | wc -c", .length = 11};
    ac_add(string, tree, &arena);

    Autocompletion_Node* first_node = ac_child(tree, 'l');
    eassert(first_node != NULL);
    eassert(first_node->is_end_of_a_word == false);
    Autocompletion_Node* second_node = ac_child(first_node, 's');
    eassert(second_node != NULL);
    eassert(second_node->is_end_of_a_word == false);
    Autocompletion_Node* third_node = ac_child(second_node, ' ');
    eassert(third_node != NULL);
    eassert(third_node->is_end_of_a_word == false);
    Autocompletion_Node* fourth_node = ac_child(third_node, '|');
    eassert(fourth_node != NULL);
    eassert(fourth_node->is_end_of_a_word == false);
    Autocompletion_Node* fifth_node = ac_child(fourth_node, ' ');
    eassert(fifth_node != NULL);
    eassert(fifth_node->is_end_of_a_word == false);
    Autocompletion_Node* sixth_node = ac_child(fifth_node, 'w');
    eassert(sixth_node != NULL);
    eassert(sixth_node->is_end_of_a_word == false);
    Autocompletion_Node* seventh_node = ac_child(sixth_node, 'c');
    eassert(seventh_node != NULL);
    eassert(seventh_node->is_end_of_a_word == false);
    Autocompletion_Node* eighth_node = ac_child(seventh_node, ' ');
    eassert(eighth_node != NULL);
    eassert(eighth_node->is_end_of_a_word == false);
    Autocompletion_Node* ninth_node = ac_child(eighth_node, '-');
    eassert(ninth_node != NULL);
    eassert(ninth_node->is_end_of_a_word == false);
    Autocompletion_Node* tenth_node = ac_child(ninth_node, 'c');
    eassert(tenth_node != NULL);
    eassert(tenth_node->is_end_of_a_word == true);

    ARENA_TEST_TEARDOWN;
}

void ac_add_duplicate_test()
{
    ARENA_TEST_SETUP;

    Autocompletion_Node* tree = ac_alloc(&arena);
    eassert(tree != NULL);

    Str string = {.value = "and", .length = 4};
    ac_add(string, tree, &arena);
    ac_add(string, tree, &arena);

    Autocompletion_Node* first_node = ac_child(tree, 'a');
    eassert(first_node != NULL);
    eassert(first_node->is_end_of_a_word == false);

    Autocompletion_Node* second_node = ac_child(first_node, 'n');
    eassert(second_node != NULL);
    eassert(second_node->is_end_of_a_word == false);

    Autocompletion_Node* third_node = ac_child(second_node, 'd');
    eassert(third_node != NULL);
    eassert(third_node->is_end_of_a_word == true);
#ifndef NCSH_AC_CHARACTER_WEIGHTING
    eassert(third_node->weight == 3); // starts at 1, each add adds 1
#endif

    ARENA_TEST_TEARDOWN;
}

void ac_add_multiple_unrelated_test()
{
    ARENA_TEST_SETUP;

    Autocompletion_Node* tree = ac_alloc(&arena);
    eassert(tree != NULL);

    Str string_one = {.value = "ls", .length = 3};
    ac_add(string_one, tree, &arena);
    Str string_two = {.value = "echo", .length = 5};
    ac_add(string_two, tree, &arena);

    Autocompletion_Node* ls_first_node = ac_child(tree, 'l');
    eassert(ls_first_node != NULL);
    eassert(ls_first_node->is_end_of_a_word == false);
    Autocompletion_Node* ls_second_node = ac_child(ls_first_node, 's');
    eassert(ls_second_node != NULL);
    eassert(ls_second_node->is_end_of_a_word == true);

    Autocompletion_Node* first_node = ac_child(tree, 'e');
    eassert(first_node != NULL);
    eassert(first_node->is_end_of_a_word == false);

    Autocompletion_Node* second_node = ac_child(first_node, 'c');
    eassert(second_node != NULL);
    eassert(second_node->is_end_of_a_word == false);

    Autocompletion_Node* third_node = ac_child(second_node, 'h');
    eassert(third_node != NULL);
    eassert(third_node->is_end_of_a_word == false);

    Autocompletion_Node* fourth_node = ac_child(third_node, 'o');
    eassert(fourth_node != NULL);
    eassert(fourth_node->is_end_of_a_word == true);

    ARENA_TEST_TEARDOWN;
}

void ac_add_multiple_related_test()
{
    ARENA_TEST_SETUP;

    Autocompletion_Node* tree = ac_alloc(&arena);
    eassert(tree != NULL);

    Str string_one = {.value = "gene", .length = 5};
    ac_add(string_one, tree, &arena);
    Str string_two = {.value = "genetic", .length = 8};
    ac_add(string_two, tree, &arena);
    Str string_three = {.value = "genius", .length = 7};
    ac_add(string_three, tree, &arena);

    // gene
    Autocompletion_Node* first_node = ac_child(tree, 'g');
    eassert(first_node != NULL);
    eassert(first_node->is_end_of_a_word == false);

    Autocompletion_Node* second_node = ac_child(first_node, 'e');
    eassert(second_node != NULL);
    eassert(second_node->is_end_of_a_word == false);

    Autocompletion_Node* third_node = ac_child(second_node, 'n');
    eassert(third_node != NULL);
    eassert(third_node->is_end_of_a_word == false);

    Autocompletion_Node* fourth_node = ac_child(third_node, 'e');
    eassert(fourth_node != NULL);
    eassert(fourth_node->is_end_of_a_word == true);

    // genetic
    Autocompletion_Node* genetic_fifth_node = ac_child(fourth_node, 't');
    eassert(genetic_fifth_node != NULL);
    eassert(genetic_fifth_node->is_end_of_a_word == false);

    Autocompletion_Node* genetic_sixth_node = ac_child(genetic_fifth_node, 'i');
    eassert(genetic_sixth_node != NULL);
    eassert(genetic_sixth_node->is_end_of_a_word == false);

    Autocompletion_Node* genetic_seventh_node = ac_child(genetic_sixth_node, 'c');
    eassert(genetic_seventh_node != NULL);
    eassert(genetic_seventh_node->is_end_of_a_word == true);

    // genius
    Autocompletion_Node* genius_fourth_node = ac_child(third_node, 'i');
    eassert(genius_fourth_node != NULL);
    eassert(genius_fourth_node->is_end_of_a_word == false);

    Autocompletion_Node* genius_fifth_node = ac_child(genius_fourth_node, 'u');
    eassert(genius_fifth_node != NULL);
    eassert(genius_fifth_node->is_end_of_a_word == false);

    Autocompletion_Node* genius_sixth_node = ac_child(genius_fifth_node, 's');
    eassert(genius_sixth_node != NULL);
    eassert(genius_sixth_node->is_end_of_a_word == true);

    ARENA_TEST_TEARDOWN;
}

void ac_find_test()
{
    ARENA_TEST_SETUP;

    Autocompletion_Node* tree = ac_alloc(&arena);
    eassert(tree != NULL);

    Str string_one = {.value = "gene", .length = 5};
    ac_add(string_one, tree, &arena);
    Str string_two = {.value = "genetic", .length = 8};
    ac_add(string_two, tree, &arena);
    Str string_three = {.value = "genius", .length = 7};
    ac_add(string_three, tree, &arena);

    Autocompletion_Node* result = ac_find("gen", tree);

    eassert(result != NULL);
    Autocompletion_Node* result_e = ac_child(result, 'e');
    eassert(result_e != NULL);
    eassert(result_e->is_end_of_a_word == true);

    ARENA_TEST_TEARDOWN;
}

void ac_find_commands_test()
{
    ARENA_TEST_SETUP;

    Autocompletion_Node* tree = ac_alloc(&arena);
    eassert(tree != NULL);

    ac_add(Str_Lit("ls"), tree, &arena);
    ac_add(Str_Lit("ls | sort"), tree, &arena);
    ac_add(Str_Lit("ls | sort | wc -c"), tree, &arena);
    ac_add(Str_Lit("ls > t.txt"), tree, &arena);
    ac_add(Str_Lit("cat t.txt"), tree, &arena);
    ac_add(Str_Lit("rm t.txt"), tree, &arena);
    ac_add(Str_Lit("ss"), tree, &arena);

    Autocompletion_Node* result = ac_child(tree, 'l');
    eassert(result != NULL);
    eassert(result->is_end_of_a_word == false);

    result = ac_child(result, 's');
    eassert(result != NULL);
    eassert(result->is_end_of_a_word == true);

    result = ac_child(result, ' ');
    eassert(result != NULL);
    eassert(result->is_end_of_a_word == false);

    Autocompletion_Node* search_res = ac_find("ls | ", tree);
    eassert(search_res != NULL);
    eassert(search_res->is_end_of_a_word == false);

    search_res = ac_child(search_res, 's');
    eassert(search_res != NULL);
    eassert(search_res->is_end_of_a_word == false);

    search_res = ac_child(search_res, 'o');
    eassert(search_res != NULL);
    eassert(search_res->is_end_of_a_word == false);

    search_res = ac_child(search_res, 'r');
    eassert(search_res != NULL);
    eassert(search_res->is_end_of_a_word == false);

    search_res = ac_child(search_res, 't');
    eassert(search_res != NULL);
    eassert(search_res->is_end_of_a_word == true);

    ARENA_TEST_TEARDOWN;
}

void ac_find_no_results_test()
{
    ARENA_TEST_SETUP;

    Autocompletion_Node* tree = ac_alloc(&arena);
    eassert(tree != NULL);

    Str string_one = {.value = "gene", .length = 5};
    ac_add(string_one, tree, &arena);
    Str string_two = {.value = "genetic", .length = 8};
    ac_add(string_two, tree, &arena);
    Str string_three = {.value = "genius", .length = 7};
    ac_add(string_three, tree, &arena);

    Autocompletion_Node* result = ac_find("ls", tree);
    eassert(result == NULL);

    ARENA_TEST_TEARDOWN;
}

void ac_get_test()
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

    Autocompletion_Node* search_res = ac_find("ls | ", tree);
    eassert(search_res != NULL);

    Autocompletion autocomplete[NCSH_MAX_AUTOCOMPLETION_MATCHES] = {0};
    size_t match_count = ac_get("ls | ", autocomplete, tree, &scratch_arena);

    eassert(match_count == 3);
    eassert(memcmp(autocomplete[0].value.value, "sort", 5) == 0);
    eassert(memcmp(autocomplete[1].value.value, "sort | wc -c", 13) == 0);
    eassert(memcmp(autocomplete[2].value.value, "wc -c", 6) == 0);

    ARENA_TEST_TEARDOWN;
    SCRATCH_ARENA_TEST_TEARDOWN;
}

void ac_get_spaces_test()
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

    Autocompletion_Node* search_res = ac_find("ls", tree);
    eassert(search_res != NULL);

    Autocompletion autocomplete[NCSH_MAX_AUTOCOMPLETION_MATCHES] = {0};
    size_t match_count = ac_get("ls", autocomplete, tree, &scratch_arena);

    eassert(match_count == 4);
    eassert(!memcmp(autocomplete[0].value.value, " > t.txt", 9));
    eassert(!memcmp(autocomplete[1].value.value, " | sort", sizeof(" | sort")));
    eassert(!memcmp(autocomplete[2].value.value, " | sort | wc -c", sizeof(" | sort | wc -c")));
    eassert(!memcmp(autocomplete[3].value.value, " | wc -c", sizeof(" | wc -c")));

    ARENA_TEST_TEARDOWN;
    SCRATCH_ARENA_TEST_TEARDOWN;
}

void ac_get_no_results_test()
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

    Autocompletion autocomplete[NCSH_MAX_AUTOCOMPLETION_MATCHES] = {0};
    size_t match_count = ac_get("n", autocomplete, tree, &scratch_arena);

    eassert(match_count == 0);
    eassert(autocomplete[0].value.value == NULL);

    ARENA_TEST_TEARDOWN;
    SCRATCH_ARENA_TEST_TEARDOWN;
}

void ac_get_multiple_test()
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

    Autocompletion autocomplete[NCSH_MAX_AUTOCOMPLETION_MATCHES] = {0};
    size_t match_count = ac_get("ls | ", autocomplete, tree, &scratch_arena);

    eassert(match_count == 3);
    eassert(memcmp(autocomplete[0].value.value, "sort", 5) == 0);
    eassert(memcmp(autocomplete[1].value.value, "sort | wc -c", 13) == 0);
    eassert(memcmp(autocomplete[2].value.value, "wc -c", 6) == 0);

    Autocompletion autocomplete_two[NCSH_MAX_AUTOCOMPLETION_MATCHES] = {0};
    match_count = ac_get("l", autocomplete_two, tree, &scratch_arena);

    eassert(match_count == 5);
    eassert(memcmp(autocomplete_two[0].value.value, "s", 2) == 0);
    eassert(memcmp(autocomplete_two[1].value.value, "s > t.txt", 10) == 0);
    eassert(memcmp(autocomplete_two[2].value.value, "s | sort", 9) == 0);
    eassert(memcmp(autocomplete_two[3].value.value, "s | sort | wc -c", 17) == 0);
    eassert(memcmp(autocomplete_two[4].value.value, "s | wc -c", 10) == 0);

    ARENA_TEST_TEARDOWN;
    SCRATCH_ARENA_TEST_TEARDOWN;
}

void ac_get_multiple_simulation_test()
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

    Autocompletion autocomplete[NCSH_MAX_AUTOCOMPLETION_MATCHES] = {0};
    size_t match_count = ac_get("l", autocomplete, tree, &scratch_arena);

    eassert(match_count == 5);
    eassert(memcmp(autocomplete[0].value.value, "s", 2) == 0);
    eassert(memcmp(autocomplete[1].value.value, "s > t.txt", 10) == 0);
    eassert(memcmp(autocomplete[2].value.value, "s | sort", 9) == 0);
    eassert(memcmp(autocomplete[3].value.value, "s | sort | wc -c", 17) == 0);
    eassert(memcmp(autocomplete[4].value.value, "s | wc -c", 10) == 0);

    Autocompletion autocomplete_two[NCSH_MAX_AUTOCOMPLETION_MATCHES] = {0};
    match_count = ac_get("ls", autocomplete_two, tree, &scratch_arena);

    eassert(match_count == 4);
    eassert(memcmp(autocomplete_two[0].value.value, " > t.txt", 9) == 0);
    eassert(memcmp(autocomplete_two[1].value.value, " | sort", 8) == 0);
    eassert(memcmp(autocomplete_two[2].value.value, " | sort | wc -c", 16) == 0);
    eassert(memcmp(autocomplete_two[3].value.value, " | wc -c", 8) == 0);

    ARENA_TEST_TEARDOWN;
    SCRATCH_ARENA_TEST_TEARDOWN;
}

void ac_first_test()
{
    ARENA_TEST_SETUP;
    SCRATCH_ARENA_TEST_SETUP;

    Autocompletion_Node* tree = ac_alloc(&arena);
    eassert(tree != NULL);

    ac_add(Str_Lit("ls"), tree, &arena);
    ac_add(Str_Lit("ls | wc -c"), tree, &arena);
    ac_add(Str_Lit("ls | sort"), tree, &arena);
    ac_add(Str_Lit("ls | sort | wc -c"), tree, &arena);
    ac_add(Str_Lit("ls | sort | wc -c"), tree, &arena);
    ac_add(Str_Lit("ls | sort | wc -c"), tree, &arena);
    ac_add(Str_Lit("ls > t.txt"), tree, &arena);

    Autocompletion_Node* search_res = ac_find("ls | ", tree);
    eassert(search_res != NULL);

    char match[NCSH_MAX_INPUT] = {0};
    bool match_count = ac_first("ls | ", match, tree);

    eassert(match_count == 1);
    eassert(!memcmp(match, "sort | wc -c", 13));

    ARENA_TEST_TEARDOWN;
    SCRATCH_ARENA_TEST_TEARDOWN;
}

void ac_first_non_ascii_test()
{
    ARENA_TEST_SETUP;
    SCRATCH_ARENA_TEST_SETUP;

    Autocompletion_Node* tree = ac_alloc(&arena);
    ac_add(Str_Lit("caf\xc3\xa9 latte"), tree, &arena);
    ac_add(Str_Lit("ls -la"), tree, &arena);
    char* match = arena_malloc(&arena, NCSH_MAX_INPUT, char);

    eassert(ac_first("\xaf", match, tree) == 0);
    eassert(ac_first("caf\xc3", match, tree) == 0); // not the rest of a character
    eassert(ac_first("ls\x01", match, tree) == 0);
    eassert(ac_first("\x7f", match, tree) == 0); // DEL, last valid index
    eassert(ac_first("ls", match, tree) == 1); // still works for ascii
    eassert(!strcmp(match, " -la"));

    ARENA_TEST_TEARDOWN;
    SCRATCH_ARENA_TEST_TEARDOWN;
}

void ac_first_no_matches_test()
{
    ARENA_TEST_SETUP;
    SCRATCH_ARENA_TEST_SETUP;

    Autocompletion_Node* tree = ac_alloc(&arena);
    eassert(tree != NULL);

    ac_add(Str_Lit("cat t.txt"), tree, &arena);
    ac_add(Str_Lit("rm t.txt"), tree, &arena);
    ac_add(Str_Lit("ss"), tree, &arena);
    ac_add(Str_Lit("nvim"), tree, &arena);
    ac_add(Str_Lit("nvim ."), tree, &arena);

    char match[NCSH_MAX_INPUT] = {0};
    bool match_count = ac_first("ls", match, tree);

    eassert(!match_count);

    ARENA_TEST_TEARDOWN;
    SCRATCH_ARENA_TEST_TEARDOWN;
}

void ac_add_invalid_test()
{
    ARENA_TEST_SETUP;

    Autocompletion_Node* tree = ac_alloc(&arena);
    ac_add(Str_Lit(""), tree, &arena);
    eassert(!tree->children);
    eassert(!tree->is_end_of_a_word);

    // doesn't fit in the line editor's text, the longest one that does is added
    char* text = arena_malloc(&arena, NCSH_MAX_INPUT + 1, char);
    memset(text, 'a', NCSH_MAX_INPUT);
    ac_add(Str_Get(text), tree, &arena);
    eassert(!tree->children);
    text[NCSH_MAX_INPUT - 1] = '\0';
    ac_add(Str_Get(text), tree, &arena);
    eassert(tree->children);
    char* match = arena_malloc(&arena, NCSH_MAX_INPUT, char);
    eassert(ac_first("a", match, tree));
    eassert(strlen(match) == NCSH_MAX_INPUT - 2);

    ARENA_TEST_TEARDOWN;
}

// they were left out of the text, so what was suggested was another command
void ac_add_control_characters_test()
{
    ARENA_TEST_SETUP;

    Autocompletion_Node* tree = ac_alloc(&arena);
    ac_add(Str_Lit("echo\tone"), tree, &arena);
    ac_add(Str_Lit("echo \x1b[31m"), tree, &arena);
    ac_add(Str_Lit("echo \x7f"), tree, &arena);
    eassert(!tree->children);

    ARENA_TEST_TEARDOWN;
}

void ac_add_weight_limit_test()
{
    ARENA_TEST_SETUP;

    Autocompletion_Node* tree = ac_alloc(&arena);
    for (size_t i = 0; i < (size_t)UINT16_MAX + 10; ++i) {
        ac_add(Str_Lit("ls"), tree, &arena);
    }
    eassert(ac_find("ls", tree)->weight == UINT16_MAX); // it doesn't start from 0 again
    eassert(tree->best == UINT16_MAX);

    ARENA_TEST_TEARDOWN;
}

// children are in the order of their letters, whatever order they're added in
void ac_add_order_test()
{
    ARENA_TEST_SETUP;

    Autocompletion_Node* tree = ac_alloc(&arena);
    ac_add(Str_Lit("m"), tree, &arena);
    ac_add(Str_Lit("z"), tree, &arena);
    ac_add(Str_Lit("a"), tree, &arena);
    ac_add(Str_Lit("\xc3\xa9"), tree, &arena); // after ascii: char can be negative
    ac_add(Str_Lit("n"), tree, &arena);

    const char expected[] = {'a', 'm', 'n', 'z', '\xc3'};
    Autocompletion_Node* child = tree->children;
    for (size_t i = 0; i < sizeof(expected); ++i) {
        eassert(child && child->letter == expected[i]);
        eassert(ac_child(tree, expected[i]) == child);
        child = child->next;
    }
    eassert(!child);

    ARENA_TEST_TEARDOWN;
}

void ac_add_multiple_test()
{
    ARENA_TEST_SETUP;

    Autocompletion_Node* tree = ac_alloc(&arena);
    Str strings[] = {Str_Lit("one"), Str_Lit("two")};
    ac_add_multiple(strings, 0, tree, &arena);
    eassert(!tree->children);
    ac_add_multiple(strings, 2, tree, &arena);
    eassert(ac_find("one", tree)->is_end_of_a_word);
    eassert(ac_find("two", tree)->is_end_of_a_word);

    ARENA_TEST_TEARDOWN;
}

void ac_get_limit_test()
{
    ARENA_TEST_SETUP;
    SCRATCH_ARENA_TEST_SETUP;

    Autocompletion_Node* tree = ac_alloc(&arena);
    for (int i = 0; i < NCSH_MAX_AUTOCOMPLETION_MATCHES + 8; ++i) {
        ac_add(estrnum(1000 + i, &arena), tree, &arena);
    }

    Autocompletion matches[NCSH_MAX_AUTOCOMPLETION_MATCHES] = {0};
    eassert(ac_get("1", matches, tree, &scratch_arena) == NCSH_MAX_AUTOCOMPLETION_MATCHES);
    eassert(estrcmp(matches[0].value, Str_Lit("000")));
    eassert(estrcmp(matches[NCSH_MAX_AUTOCOMPLETION_MATCHES - 1].value, Str_Lit("031")));

    ARENA_TEST_TEARDOWN;
    SCRATCH_ARENA_TEST_TEARDOWN;
}

// only the first 31 were compared, in the order of the alphabet
void ac_first_most_used_of_many_test()
{
    ARENA_TEST_SETUP;

    Autocompletion_Node* tree = ac_alloc(&arena);
    char text[32];
    for (int i = 0; i < 100; ++i) {
        snprintf(text, sizeof(text), "git a%d", i);
        ac_add(Str_Get(text), tree, &arena);
    }
    ac_add(Str_Lit("git status"), tree, &arena);
    ac_add(Str_Lit("git status"), tree, &arena);

    char match[NCSH_MAX_INPUT] = {0};
    eassert(ac_first("git ", match, tree));
    eassert(!strcmp(match, "status"));

    ARENA_TEST_TEARDOWN;
}

// used as often: the first one in the order of the alphabet, the shorter one first
void ac_first_same_weight_test()
{
    ARENA_TEST_SETUP;

    Autocompletion_Node* tree = ac_alloc(&arena);
    ac_add(Str_Lit("make test"), tree, &arena);
    ac_add(Str_Lit("make debug all"), tree, &arena);
    ac_add(Str_Lit("make debug"), tree, &arena);

    char match[NCSH_MAX_INPUT] = {0};
    eassert(ac_first("make ", match, tree));
    eassert(!strcmp(match, "debug"));
    eassert(ac_first("make debug", match, tree)); // not what's typed already
    eassert(!strcmp(match, " all"));
    eassert(!ac_first("make test", match, tree));
    eassert(!match[0]);

    ARENA_TEST_TEARDOWN;
}

void ac_first_utf8_test()
{
    ARENA_TEST_SETUP;

    Autocompletion_Node* tree = ac_alloc(&arena);
    ac_add(Str_Lit("echo caf\xc3\xa9 latte"), tree, &arena);

    char match[NCSH_MAX_INPUT] = {0};
    eassert(ac_first("echo c", match, tree));
    eassert(!strcmp(match, "af\xc3\xa9 latte"));
    eassert(ac_first("echo caf\xc3\xa9", match, tree));
    eassert(!strcmp(match, " latte"));

    ARENA_TEST_TEARDOWN;
}

// the history file can have 512 KB, nodes with a pointer for each letter didn't fit in the shell's 256 MB
void ac_node_size_test()
{
    eassert(sizeof(Autocompletion_Node) <= 32);
}

void ac_tests()
{
    etest_start();

    etest_run(ac_add_length_mismatch_test);
    etest_run(ac_add_test);
    etest_run(ac_add_spaces_test);
    etest_run(ac_add_duplicate_test);

    etest_run(ac_add_multiple_unrelated_test);
    etest_run(ac_add_multiple_related_test);

    etest_run(ac_find_test);
    etest_run(ac_find_no_results_test);
    etest_run(ac_find_commands_test);

    etest_run(ac_get_test);
    etest_run(ac_get_spaces_test);
    etest_run(ac_get_no_results_test);
    etest_run(ac_get_multiple_test);
    etest_run(ac_get_multiple_simulation_test);

    etest_run(ac_first_test);
    etest_run(ac_first_non_ascii_test);
    etest_run(ac_first_no_matches_test);

    etest_run(ac_add_invalid_test);
    etest_run(ac_add_control_characters_test);
    etest_run(ac_add_weight_limit_test);
    etest_run(ac_add_order_test);
    etest_run(ac_add_multiple_test);
    etest_run(ac_get_limit_test);
    etest_run(ac_first_most_used_of_many_test);
    etest_run(ac_first_same_weight_test);
    etest_run(ac_first_utf8_test);
    etest_run(ac_node_size_test);

    etest_finish();
}

#ifndef TEST_ALL
int main()
{
    ac_tests();

    return EXIT_SUCCESS;
}
#endif /* ifndef TEST_ALL */
