#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "etest.h"
#include "../src/hash.h"

static bool is(Str s, const char* expected)
{
    return s.length == strlen(expected) + 1 && !strcmp(s.value, expected);
}

static void set(Hash* table, Str key, int value)
{
    *(int*)hash_add_or_get(table, key) = value;
}

static int get(Hash* table, Str key) // -1 when it isn't there
{
    int* value = hash_get(table, key);
    return value ? *value : -1;
}

void hash_str_test()
{
    // FNV-1a's published 64 bit values, the halves combined
    eassert(hash_str(Str_Lit("")) == (0xcbf29ce4u ^ 0x84222325u));
    eassert(hash_str(Str_Lit("a")) == (0xaf63dc4cu ^ 0x8601ec8cu));
    eassert(hash_str(Str_Lit("foobar")) == (0x85944171u ^ 0xf73967e8u));
    eassert(hash_str(Str_Empty) == hash_str(Str_Lit("")));
    eassert(hash_str(Str_Lit("\xc3\xa9")) == 0xbdda0906u); // bytes over 127: char is signed
}

void hash_empty_table_test()
{
    Hash table = Hash_Of(int);
    eassert(!table.count && !hash_get(&table, Str_Lit("a")) && !hash_remove(&table, Str_Lit("a")));
    hash_free(&table); // nothing was allocated
}

void hash_add_or_get_test()
{
    Hash table = Hash_Of(int);
    int* value = hash_add_or_get(&table, Str_Lit("a"));
    eassert(value && *value == 0);
    *value = 5;
    eassert(*(int*)hash_add_or_get(&table, Str_Lit("a")) == 5 && table.count == 1);
    eassert(get(&table, Str_Lit("a")) == 5);
    eassert(!hash_get(&table, Str_Lit("b")) && !hash_get(&table, Str_Lit("aa")) && table.count == 1);
    hash_free(&table);
}

void hash_empty_key_test()
{
    Hash table = Hash_Of(int);
    set(&table, Str_Lit(""), 1);
    eassert(get(&table, Str_Lit("")) == 1 && get(&table, Str_Empty) == 1);
    set(&table, Str_Empty, 2);
    eassert(table.count == 1 && get(&table, Str_Lit("")) == 2 && is(table.keys[0], ""));
    hash_free(&table);
}

void hash_copies_keys_test()
{
    Hash table = Hash_Of(int);
    char key[] = "key";
    set(&table, Str_Get(key), 1);
    key[0] = 'K';
    eassert(get(&table, Str_Lit("key")) == 1 && get(&table, Str_Lit("Key")) == -1);
    hash_free(&table);
}

void hash_keeps_order_test()
{
    Hash table = Hash_Of(int);
    set(&table, Str_Lit("zebra"), 1);
    set(&table, Str_Lit("apple"), 2);
    set(&table, Str_Lit("mango"), 3);
    set(&table, Str_Lit("zebra"), 4);
    eassert(table.count == 3);
    eassert(is(table.keys[0], "zebra") && is(table.keys[1], "apple") && is(table.keys[2], "mango"));
    int* values = table.values;
    eassert(values[0] == 4 && values[1] == 2 && values[2] == 3);

    eassert(hash_remove(&table, Str_Lit("zebra")) && !hash_remove(&table, Str_Lit("zebra")));
    eassert(table.count == 2 && is(table.keys[0], "apple") && is(table.keys[1], "mango"));
    eassert(get(&table, Str_Lit("apple")) == 2 && get(&table, Str_Lit("mango")) == 3);
    eassert(get(&table, Str_Lit("zebra")) == -1);
    eassert(hash_remove(&table, Str_Lit("mango"))); // the last one
    set(&table, Str_Lit("zebra"), 6);
    eassert(table.count == 2 && is(table.keys[1], "zebra") && get(&table, Str_Lit("zebra")) == 6);
    hash_free(&table);
}

void hash_added_value_is_zero_after_remove_test()
{
    Hash table = Hash_Of(int);
    set(&table, Str_Lit("a"), 1);
    set(&table, Str_Lit("b"), 2);
    eassert(hash_remove(&table, Str_Lit("a")));
    eassert(*(int*)hash_add_or_get(&table, Str_Lit("c")) == 0); // takes the place b moved out of
    hash_free(&table);
}

// different keys with the same 32 bit hash: only comparing the keys themselves tells them apart
void hash_collision_test()
{
    Str pairs[][2] = {{Str_Lit("k134241"), Str_Lit("k235686")}, // the same length
                      {Str_Lit("k24956"), Str_Lit("k149454")},  // different ones
                      {Str_Lit("key"), Str_Lit("keyf0F72Z")},   // one starts with the other
                      {Str_Lit("keyf0F72Z"), Str_Lit("key")}};
    for (size_t i = 0; i < sizeof(pairs) / sizeof(*pairs); ++i) {
        Str a = pairs[i][0];
        Str b = pairs[i][1];
        eassert(hash_str(a) == hash_str(b));
        Hash table = Hash_Of(int);
        set(&table, a, 1);
        eassert(!hash_get(&table, b) && !hash_remove(&table, b));
        set(&table, b, 2);
        eassert(table.count == 2 && get(&table, a) == 1 && get(&table, b) == 2);
        eassert(hash_remove(&table, a)); // b is found in the slot after it, which is empty now
        eassert(get(&table, a) == -1 && get(&table, b) == 2);
        hash_free(&table);
    }
}

void hash_static_table_test()
{
    static Hash table = Hash_Init(int);
    set(&table, Str_Lit("a"), 1);
    eassert(get(&table, Str_Lit("a")) == 1);
    hash_free(&table);
}

// every operation on random keys, checked against a plain array. Few keys, so their slots collide and wrap around
void hash_matches_model_test()
{
    enum { keys = 300 };
    int model[keys];
    memset(model, -1, sizeof(model));
    size_t count = 0;
    Hash table = Hash_Of(int);
    unsigned random = 1;
    bool same = true;
    for (int i = 0; i < 60000; ++i) {
        random = random * 1103515245u + 12345u;
        int k = (int)((random >> 16) % keys);
        char name[16];
        snprintf(name, sizeof(name), "k%d", k);
        // add more than is removed, then the other way around: it fills up and empties
        bool add = (random >> 8) % 4 < (i / 5000 % 2 ? 1 : 3);
        if (add) {
            count += model[k] < 0;
            model[k] = i;
            set(&table, Str_Get(name), i);
        }
        else {
            same &= hash_remove(&table, Str_Get(name)) == (model[k] >= 0);
            count -= model[k] >= 0;
            model[k] = -1;
        }
        same &= table.count == count;
        if (i % 50 == 0) {
            for (int n = 0; n < keys; ++n) {
                snprintf(name, sizeof(name), "k%d", n);
                same &= get(&table, Str_Get(name)) == model[n];
            }
        }
    }
    eassert(same);
    hash_free(&table);
}

void hash_many_keys_test()
{
    Hash table = Hash_Of(int);
    char name[16];
    for (int i = 0; i < 100000; ++i) {
        snprintf(name, sizeof(name), "v%d", i);
        set(&table, Str_Get(name), i);
    }
    eassert(table.count == 100000);
    bool same = true;
    for (int i = 0; i < 100000; ++i) {
        snprintf(name, sizeof(name), "v%d", i);
        same &= get(&table, Str_Get(name)) == i && is(table.keys[i], name);
    }
    eassert(same && get(&table, Str_Lit("v100000")) == -1);
    hash_free(&table);
}

static bool is_even(void* value)
{
    return *(int*)value % 2 == 0;
}

void hash_filter_test()
{
    Hash table = Hash_Of(int);
    hash_filter(&table, is_even); // empty
    char name[16];
    for (int i = 0; i < 101; ++i) {
        snprintf(name, sizeof(name), "v%d", i);
        set(&table, Str_Get(name), i);
    }
    hash_filter(&table, is_even);
    eassert(table.count == 51);
    bool same = true;
    for (int i = 0; i < 101; ++i) {
        snprintf(name, sizeof(name), "v%d", i);
        same &= get(&table, Str_Get(name)) == (i % 2 ? -1 : i);
        same &= i % 2 || is(table.keys[i / 2], name);
    }
    eassert(same);
    eassert(*(int*)hash_add_or_get(&table, Str_Lit("v1")) == 0);
    hash_free(&table);
}

void hash_struct_values_test()
{
    typedef struct {
        Str path;
        char flag;
    } Value;
    Hash table = Hash_Of(Value);
    *(Value*)hash_add_or_get(&table, Str_Lit("a")) = (Value){.path = Str_Lit("/bin/a"), .flag = 'x'};
    *(Value*)hash_add_or_get(&table, Str_Lit("b")) = (Value){.path = Str_Lit("/bin/b"), .flag = 'y'};
    eassert(hash_remove(&table, Str_Lit("a")));
    Value* value = hash_get(&table, Str_Lit("b"));
    eassert(value && is(value->path, "/bin/b") && value->flag == 'y');
    hash_free(&table);
}

void hash_used_after_free_test()
{
    Hash table = Hash_Of(int);
    set(&table, Str_Lit("a"), 1);
    hash_free(&table);
    eassert(!table.count && get(&table, Str_Lit("a")) == -1);
    set(&table, Str_Lit("a"), 2);
    eassert(table.count == 1 && get(&table, Str_Lit("a")) == 2);
    hash_free(&table);
}

void hash_tests()
{
    etest_start();

    etest_run(hash_str_test);
    etest_run(hash_empty_table_test);
    etest_run(hash_add_or_get_test);
    etest_run(hash_empty_key_test);
    etest_run(hash_copies_keys_test);
    etest_run(hash_keeps_order_test);
    etest_run(hash_added_value_is_zero_after_remove_test);
    etest_run(hash_collision_test);
    etest_run(hash_static_table_test);
    etest_run(hash_matches_model_test);
    etest_run(hash_many_keys_test);
    etest_run(hash_filter_test);
    etest_run(hash_struct_values_test);
    etest_run(hash_used_after_free_test);

    etest_finish();
}

#ifndef TEST_ALL
int main()
{
    hash_tests();
    return EXIT_SUCCESS;
}
#endif /* ifndef TEST_ALL */
