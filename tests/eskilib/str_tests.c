#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "../etest.h"
#include "../../src/eskilib/chars.h"
#include "../../src/eskilib/str.h"
#include "../lib/arena_test_helper.h"

/* EXACTLY
 * result = expr, which allocates in an Arena named s. It's evaluated in one with exactly as much memory as it asks for:
 * the address sanitizer finds every write after that. In a large arena those go unnoticed.
 */
#define EXACTLY(result, expr)                                                                                          \
    SCRATCH_ARENA_TEST_SETUP;                                                                                          \
    (void)(expr);                                                                                                      \
    size_t exact_size = (size_t)(s.start - scratch_memory);                                                            \
    char* exact_memory = malloc(exact_size);                                                                           \
    s = (Arena){.start = exact_memory, .end = exact_memory + exact_size};                                              \
    auto result = (expr)

#define EXACTLY_TEARDOWN                                                                                               \
    free(exact_memory);                                                                                                \
    SCRATCH_ARENA_TEST_TEARDOWN

static bool is(Str str, const char* expected)
{
    return str.value && str.length == strlen(expected) + 1 && !strcmp(str.value, expected);
}

void estrcmp_no_length_test()
{
    char* val = "";
    bool result = estrcmp(Str(val, 0), Str("", 0));
    eassert(!result);
}

void estrcmp_a_no_length_test()
{
    char* val = "";
    bool result = estrcmp_a(val, 0, "", 0);
    eassert(!result);
}

void estrcmp_null_test()
{
    bool result = estrcmp(Str_Empty, Str_Empty);
    eassert(!result);
}

void estrcmp_a_null_test()
{
    bool result = estrcmp_a(NULL, 0, NULL, 0);
    eassert(!result);
}

void estrcmp_s1_null_test()
{
    bool result = estrcmp(Str_Empty, Str_Lit("hello"));
    eassert(!result);
}

void estrcmp_a_s1_null_test()
{
    bool result = estrcmp_a(NULL, 0, "hello", sizeof("hello"));
    eassert(!result);
}

void estrcmp_empty_string_test()
{
    Str str = Str_Empty;
    Str str2 = Str_Empty;
    bool result = estrcmp(str, str2);
    eassert(!result);
}

void estrcmp_a_empty_string_test()
{
    Str str = Str_Empty;
    Str str2 = Str_Empty;
    bool result = estrcmp_a(str.value, str.length, str2.value, str2.length);
    eassert(!result);
}

void estrcmp_true_test()
{
    Str val = Str_Lit("hello");
    bool result = estrcmp(val, Str_Lit("hello"));
    eassert(result);
}

void estrcmp_a_true_test()
{
    char* val = "hello";
    constexpr size_t len = sizeof("hello") - 1;
    bool result = estrcmp_a(val, len, "hello", len);
    eassert(result);
}

void estrcmp_false_test()
{
    Str s1 = Str_Lit("hello hello");
    Str s2 = Str_Lit("hello there");

    bool result = estrcmp(s1, s2);

    eassert(!result);
}

void estrcmp_a_false_test()
{
    Str s1 = Str_Lit("hello hello");
    Str s2 = Str_Lit("hello there");

    bool result = estrcmp_a(s1.value, s1.length, s2.value, s2.length);

    eassert(!result);
}

void estrcmp_mismatched_lengths_false_test()
{
    bool result = estrcmp(Str_Lit("hello"), Str_Lit("hello there"));

    eassert(!result);
}

void estrcmp_a_mismatched_lengths_false_test()
{
    char* val = "hello";
    constexpr size_t len = sizeof("hello");
    char* val_two = "hello there";
    constexpr size_t len_two = sizeof("hello there");

    bool result = estrcmp_a(val, len, val_two, len_two);

    eassert(!result);
}

void estrcmp_partial_comparison_true_test()
{
    char* val = "hello";
    // only compare the first three characters, 'hel'
    constexpr size_t len = sizeof("hello") - 1 - 2;
    bool result = estrcmp(Str(val, len), Str("hello", len));
    eassert(result);
}

void estrcmp_a_partial_comparison_true_test()
{
    char* val = "hello";
    // only compare the first three characters, 'hel'
    constexpr size_t len = sizeof("hello") - 1 - 2;
    bool result = estrcmp_a(val, len, "hello", len);
    eassert(result);
}

void estrcmp_partial_comparison_false_test()
{
    Str s1 = Str("hello hello", sizeof("hello hello") - 2);
    Str s2 = Str("hello there", sizeof("hello there") - 2);

    bool result = estrcmp(s1, s2);

    eassert(!result);
}

void estrcmp_a_partial_comparison_false_test()
{
    Str s1 = Str("hello hello", sizeof("hello hello") - 2);
    Str s2 = Str("hello there", sizeof("hello there") - 2);

    bool result = estrcmp_a(s1.value, s1.length, s2.value, s2.length);

    eassert(!result);
}

void estrsplit_bad_value_returns_null_test()
{
    SCRATCH_ARENA_TEST_SETUP;

    Str* results = estrsplit(Str_Empty, '=', &s);

    eassert(!results);

    SCRATCH_ARENA_TEST_TEARDOWN;
}

void estrsplit_last_pos_splitter_returns_null_test()
{
    SCRATCH_ARENA_TEST_SETUP;

    Str* results= estrsplit(Str_Lit("hello="), '=', &s);

    eassert(!results);

    SCRATCH_ARENA_TEST_TEARDOWN;
}

void estrsplit_valid_input_returns_strs_test()
{
    SCRATCH_ARENA_TEST_SETUP;

    Str* results = estrsplit(Str_Lit("HOME=/home/alex"), '=', &s);

    eassert(!memcmp(results[0].value, "HOME", sizeof("HOME") - 1));
    eassert(results[0].length == sizeof("HOME"));

    eassert(!memcmp(results[1].value, "/home/alex", sizeof("/home/alex") - 1));
    eassert(results[1].length == sizeof("/home/alex"));

    SCRATCH_ARENA_TEST_TEARDOWN;
}

void estrsplit_first_part_null_terminated_test()
{
    SCRATCH_ARENA_TEST_SETUP;

    Str* results = estrsplit(Str_Lit("HOME=/home/alex"), '=', &s);
    eassert(results);
    eassert(!strcmp(results[0].value, "HOME"));
    eassert(results[0].length == strlen(results[0].value) + 1);

    SCRATCH_ARENA_TEST_TEARDOWN;
}

// found by fuzz_vm_math: numbers past INT_MAX overflowed (undefined behavior)
void estrtonum_test()
{
    eassert(estrtonum(Str_Lit("0")).value.i == 0);
    eassert(estrtonum(Str_Lit("42")).value.i == 42);
    eassert(estrtonum(Str_Lit("-42")).value.i == -42);
    eassert(estrtonum(Str_Lit("2147483647")).value.i == INT_MAX);
    eassert(estrtonum(Str_Lit("-2147483648")).value.i == INT_MIN);
    eassert(estrtonum(Str_Lit("99999999999999999999")).value.i == INT_MAX);
    eassert(estrtonum(Str_Lit("-99999999999999999999")).value.i == INT_MIN);
    eassert(estrtonum(Str_Lit("000000000000000000001")).value.i == 1);
}

void estrsplit_valid_input_alternate_splitter_returns_strs_test()
{
    SCRATCH_ARENA_TEST_SETUP;

    Str* results = estrsplit(Str_Lit("HOME,/home/alex"), ',', &s);

    eassert(!memcmp(results[0].value, "HOME", sizeof("HOME") - 1));
    eassert(results[0].length == sizeof("HOME"));

    eassert(!memcmp(results[1].value, "/home/alex", sizeof("/home/alex") - 1));
    eassert(results[1].length == sizeof("/home/alex"));

    SCRATCH_ARENA_TEST_TEARDOWN;
}

void estrjoin_bad_value_returns_null_test()
{
    SCRATCH_ARENA_TEST_SETUP;

    Str* result = estrjoin(&Str_Empty, &Str_Empty, '=', &s);

    eassert(!result);

    SCRATCH_ARENA_TEST_TEARDOWN;
}

void estrjoin_one_bad_value_returns_null_test()
{
    SCRATCH_ARENA_TEST_SETUP;

    Str* result = estrjoin(&Str_Lit("hello"), &Str_Empty, '=', &s);

    eassert(!result);

    SCRATCH_ARENA_TEST_TEARDOWN;
}

void estrjoin_other_bad_value_returns_null_test()
{
    SCRATCH_ARENA_TEST_SETUP;

    Str* result = estrjoin(&Str_Empty, &Str_Lit("hello"), '=', &s);

    eassert(!result);

    SCRATCH_ARENA_TEST_TEARDOWN;
}

void estrjoin_valid_values_returns_joined_str_test()
{
    SCRATCH_ARENA_TEST_SETUP;

    Str* result = estrjoin(&Str_Lit("hello"), &Str_Lit("world"), ' ', &s);

    eassert(result);
    eassert(!memcmp(result->value, "hello world", sizeof("hello world") - 1));
    eassert(result->length == sizeof("hello world"));

    SCRATCH_ARENA_TEST_TEARDOWN;
}

void estrcat_bad_value_returns_null_test()
{
    SCRATCH_ARENA_TEST_SETUP;

    Str* result = estrcat(&Str_Empty, &Str_Empty, &s);

    eassert(!result);

    SCRATCH_ARENA_TEST_TEARDOWN;
}

void estrcat_one_bad_value_returns_null_test()
{
    SCRATCH_ARENA_TEST_SETUP;

    Str* result = estrcat(&Str_Lit("hello"), &Str_Empty, &s);

    eassert(!result);

    SCRATCH_ARENA_TEST_TEARDOWN;
}

void estrcat_other_bad_value_returns_null_test()
{
    SCRATCH_ARENA_TEST_SETUP;

    Str* result = estrcat(&Str_Empty, &Str_Lit("hello"), &s);

    eassert(!result);

    SCRATCH_ARENA_TEST_TEARDOWN;
}

void estrcat_valid_values_returns_concatted_str_test()
{
    SCRATCH_ARENA_TEST_SETUP;

    Str* result = estrcat(&Str_Lit("hello"), &Str_Lit(", world"), &s);

    eassert(result);
    eassert(!memcmp(result->value, "hello, world", sizeof("hello, world") - 1));
    eassert(result->length == sizeof("hello, world"));

    SCRATCH_ARENA_TEST_TEARDOWN;
}

void estrcat_valid_mixed_values_returns_concatted_str_test()
{
    SCRATCH_ARENA_TEST_SETUP;

    char* rv = malloc(sizeof("hello"));
    memcpy(rv, "hello", sizeof("hello"));
    Str* result = estrcat(&Str_Get(rv), &Str_Lit(", world"), &s);

    eassert(result);
    eassert(!memcmp(result->value, "hello, world", sizeof("hello, world") - 1));
    eassert(result->length == sizeof("hello, world"));

    free(rv);
    SCRATCH_ARENA_TEST_TEARDOWN;
}

void estridx_returns_idx_test()
{
    ssize_t idx = estridx(&Str_Lit("vim=nvim"), '=');

    eassert(idx == 3);
}

void estridx_not_found_returns_negative_one_test()
{
    ssize_t idx = estridx(&Str_Lit("vim=nvim"), '/');

    eassert(idx == -1);
}

void estrtoarr_single_test()
{
    SCRATCH_ARENA_TEST_SETUP;

    constexpr size_t n = 6;
    Str vals[n] = {
        [0] = Str_Lit("ls")
    };

    char** res = estrtoarr(vals, n, &s);

    eassert(res);
    eassert(!memcmp(res[0], vals[0].value, vals[0].length - 1));
    eassert(strlen(res[0]) == vals[0].length - 1);
    eassert(!res[1]);

    SCRATCH_ARENA_TEST_TEARDOWN;
}

void estrtoarr_two_test()
{
    SCRATCH_ARENA_TEST_SETUP;

    constexpr size_t n = 6;
    Str vals[n] = {
        [0] = Str_Lit("ls"),
        [1] = Str_Lit("sort")
    };

    char** res = estrtoarr(vals, n, &s);

    eassert(res);
    eassert(!memcmp(res[0], vals[0].value, vals[0].length - 1));
    eassert(strlen(res[0]) == vals[0].length - 1);
    eassert(!memcmp(res[1], vals[1].value, vals[1].length - 1));
    eassert(strlen(res[1]) == vals[1].length - 1);
    eassert(!res[2]);

    SCRATCH_ARENA_TEST_TEARDOWN;
}

void estrtoarr_multiple_test()
{
    SCRATCH_ARENA_TEST_SETUP;

    constexpr size_t n = 6;
    Str vals[n] = {
        [0] = Str_Lit("ls"),
        [1] = Str_Lit("sort"),
        [2] = Str_Lit("head"),
        [3] = Str_Lit("-1"),
        [4] = Str_Lit("wc"),
        [5] = Str_Lit("-c")
    };

    char** res = estrtoarr(vals, n, &s);

    eassert(res);
    eassert(!memcmp(res[0], vals[0].value, vals[0].length - 1));
    eassert(strlen(res[0]) == vals[0].length - 1);
    eassert(!memcmp(res[1], vals[1].value, vals[1].length - 1));
    eassert(strlen(res[1]) == vals[1].length - 1);
    eassert(!memcmp(res[2], vals[2].value, vals[2].length - 1));
    eassert(strlen(res[2]) == vals[2].length - 1);
    eassert(!memcmp(res[3], vals[3].value, vals[3].length - 1));
    eassert(strlen(res[3]) == vals[3].length - 1);
    eassert(!memcmp(res[4], vals[4].value, vals[4].length - 1));
    eassert(strlen(res[4]) == vals[4].length - 1);
    eassert(!memcmp(res[5], vals[5].value, vals[5].length - 1));
    eassert(strlen(res[5]) == vals[5].length - 1);
    eassert(!res[6]); // should be null terminated array to work with stdlib.

    SCRATCH_ARENA_TEST_TEARDOWN;
}

void estrtrim_test()
{
    SCRATCH_ARENA_TEST_SETUP;

    auto str = estrdup(&Str_Lit("nvim  "), &s);

    estrtrim(str);

    auto expected = Str_Lit("nvim");
    eassert(str->length == expected.length);
    eassert(!memcmp(str->value, expected.value, str->length - 1));

    SCRATCH_ARENA_TEST_TEARDOWN;
}

void estrtrim_nothing_to_trim_test()
{
    SCRATCH_ARENA_TEST_SETUP;

    auto str = estrdup(&Str_Lit("nvim"), &s);

    estrtrim(str);

    auto expected = Str_Lit("nvim");
    eassert(str->length == expected.length);
    eassert(!memcmp(str->value, expected.value, str->length - 1));

    SCRATCH_ARENA_TEST_TEARDOWN;
}

void sb_test()
{
    SCRATCH_ARENA_TEST_SETUP;
    auto sb = sb_new(&s);
    auto str = Str_Lit("ncsh");

    sb_add(&str, sb, &s);
    eassert(sb->n == 1);
    auto res = sb_to_str(sb, &s);

    eassert(res);
    eassert(res->length == str.length);
    eassert(!memcmp(res->value, str.value, str.length - 1));

    SCRATCH_ARENA_TEST_TEARDOWN;
}

void sb_many_test()
{
    SCRATCH_ARENA_TEST_SETUP;
    auto sb = sb_new(&s);

    sb_add(&Str_Lit("/home"), sb, &s);
    eassert(sb->n == 1);
    sb_add(&Str_Lit("/alex"), sb, &s);
    eassert(sb->n == 2);
    sb_add(&Str_Lit("/ncsh"), sb, &s);
    eassert(sb->n == 3);
    auto res = sb_to_str(sb, &s);

    auto expected = Str_Lit("/home/alex/ncsh");
    eassert(res);
    eassert(res->length == expected.length);
    eassert(!memcmp(res->value, expected.value, expected.length - 1));

    SCRATCH_ARENA_TEST_TEARDOWN;
}

void sb_realloc_test()
{
    SCRATCH_ARENA_TEST_SETUP;
    auto sb = sb_new(&s);

    auto str = &Str_Lit("/alex");
    for (size_t i = 0; i < 15; ++i) {
        sb_add(str, sb, &s);
        eassert(sb->n == i + 1);
    }
    eassert(sb->c == SB_START_N * 2);

    auto res = sb_to_str(sb, &s);

    auto expected = Str_Lit("/alex/alex/alex/alex/alex/alex/alex/alex/alex/alex/alex/alex/alex/alex/alex");
    eassert(res);
    eassert(res->length == expected.length);
    eassert(!memcmp(res->value, expected.value, expected.length - 1));

    SCRATCH_ARENA_TEST_TEARDOWN;
}

void sb_multiple_realloc_test()
{
    SCRATCH_ARENA_TEST_SETUP;
    auto sb = sb_new(&s);

    auto str = &Str_Lit("/alex");
    for (size_t i = 0; i < 25; ++i) {
        sb_add(str, sb, &s);
        eassert(sb->n == i + 1);
    }
    eassert(sb->c == SB_START_N * 2 * 2);

    auto res = sb_to_str(sb, &s);

    auto expected = Str_Lit("/alex/alex/alex/alex/alex/alex/alex/alex/alex/alex/alex/alex/alex/alex/alex/alex/alex/alex/alex/alex/alex/alex/alex/alex/alex");
    eassert(res);
    eassert(res->length == expected.length);
    eassert(!memcmp(res->value, expected.value, expected.length - 1));

    SCRATCH_ARENA_TEST_TEARDOWN;
}

void sb_joined_test()
{
    SCRATCH_ARENA_TEST_SETUP;
    auto sb = sb_new(&s);
    auto str = Str_Lit("ncsh");

    sb_add(&str, sb, &s);
    eassert(sb->n == 1);
    auto res = sb_to_joined_str(sb, ':', &s);

    eassert(res);
    eassert(res->length == str.length);
    eassert(!memcmp(res->value, str.value, str.length - 1));

    SCRATCH_ARENA_TEST_TEARDOWN;
}

void sb_joined_empty_test()
{
    SCRATCH_ARENA_TEST_SETUP;
    auto sb = sb_new(&s);

    auto res = sb_to_joined_str(sb, ' ', &s);

    eassert(res);
    eassert(res->length == 1);
    eassert(res->value && !res->value[0]);

    SCRATCH_ARENA_TEST_TEARDOWN;
}

void sb_joined_many_test()
{
    SCRATCH_ARENA_TEST_SETUP;
    auto sb = sb_new(&s);

    sb_add(&Str_Lit("/home"), sb, &s);
    eassert(sb->n == 1);
    sb_add(&Str_Lit("alex"), sb, &s);
    eassert(sb->n == 2);
    sb_add(&Str_Lit("ncsh"), sb, &s);
    eassert(sb->n == 3);
    auto res = sb_to_joined_str(sb, '/', &s);

    auto expected = Str_Lit("/home/alex/ncsh");
    eassert(res);
    eassert(res->length == expected.length);
    eassert(!memcmp(res->value, expected.value, expected.length - 1));

    SCRATCH_ARENA_TEST_TEARDOWN;
}

void sb_joined_realloc_test()
{
    SCRATCH_ARENA_TEST_SETUP;
    auto sb = sb_new(&s);

    auto str = &Str_Lit("alex");
    for (size_t i = 0; i < 15; ++i) {
        sb_add(str, sb, &s);
        eassert(sb->n == i + 1);
    }
    eassert(sb->c == SB_START_N * 2);

    auto res = sb_to_joined_str(sb, '/', &s);

    auto expected = Str_Lit("alex/alex/alex/alex/alex/alex/alex/alex/alex/alex/alex/alex/alex/alex/alex");
    eassert(res);
    eassert(res->length == expected.length);
    eassert(!memcmp(res->value, expected.value, expected.length - 1));

    SCRATCH_ARENA_TEST_TEARDOWN;
}

void sb_joined_multiple_realloc_test()
{
    SCRATCH_ARENA_TEST_SETUP;
    auto sb = sb_new(&s);

    auto str = &Str_Lit("alex");
    for (size_t i = 0; i < 25; ++i) {
        sb_add(str, sb, &s);
        eassert(sb->n == i + 1);
    }
    eassert(sb->c == SB_START_N * 2 * 2);

    auto res = sb_to_joined_str(sb, '/', &s);

    auto expected = Str_Lit("alex/alex/alex/alex/alex/alex/alex/alex/alex/alex/alex/alex/alex/alex/alex/alex/alex/alex/alex/alex/alex/alex/alex/alex/alex");
    eassert(res);
    eassert(res->length == expected.length);
    eassert(!memcmp(res->value, expected.value, expected.length - 1));

    SCRATCH_ARENA_TEST_TEARDOWN;
}

void sb_joined_path_test()
{
    SCRATCH_ARENA_TEST_SETUP;
    auto sb = sb_new(&s);

    auto str = Str_Get(getenv("PATH"));

    sb_add(&str, sb, &s);
    sb_add(&Str_Lit("/opt/nvim-linux-x86_64/bin"), sb, &s);
    sb_add(&Str_Lit("/home/alex/.cargo/bin"), sb, &s);
    sb_add(&Str_Lit("/usr/local/opt/llvm/bin"), sb, &s);
    sb_add(&Str_Lit("/usr/local/go/bin"), sb, &s);

    auto res = sb_to_joined_str(sb, ':', &s);

    eassert(res->value);
    eassert(res->length > str.length);

    SCRATCH_ARENA_TEST_TEARDOWN;
}

void sb_joined_path_in_scratch_to_perm_test()
{
    ARENA_TEST_SETUP;
    SCRATCH_ARENA_TEST_SETUP;
    auto sb = sb_new(&s);

    auto str = Str_Get(getenv("PATH"));

    sb_add(&str, sb, &s);
    sb_add(&Str_Lit("/opt/nvim-linux-x86_64/bin"), sb, &s);
    sb_add(&Str_Lit("/home/alex/.cargo/bin"), sb, &s);
    sb_add(&Str_Lit("/usr/local/opt/llvm/bin"), sb, &s);
    sb_add(&Str_Lit("/usr/local/go/bin"), sb, &s);

    auto res = sb_to_joined_str(sb, ':', &a);

    eassert(res->value);
    eassert(res->length > str.length);

    SCRATCH_ARENA_TEST_TEARDOWN;
    ARENA_TEST_TEARDOWN;
}

void estrisnum_test()
{
    eassert(estrisnum(Str_Lit("-1")));
    eassert(estrisnum(Str_Lit("1")));
    eassert(estrisnum(Str_Lit("1234")));
}

void estrtonum_pos_test()
{
    auto s = Str_Lit("1");

    auto num = estrtonum(s);

    eassert(num.type == N_INT);
    eassert(num.value.i == 1);
}

void estrtonum_neg_test()
{
    auto s = Str_Lit("-1");

    auto num = estrtonum(s);

    eassert(num.type == N_INT);
    eassert(num.value.i == -1);
}

void estrtonum_tens_pos_test()
{
    auto s = Str_Lit("10");

    auto num = estrtonum(s);

    eassert(num.type == N_INT);
    eassert(num.value.i == 10);
}

void estrtonum_tens_neg_test()
{
    auto s = Str_Lit("-12");

    auto num = estrtonum(s);

    eassert(num.type == N_INT);
    eassert(num.value.i == -12);
}

void estrtonum_hundreds_pos_test()
{
    auto s = Str_Lit("100");

    auto num = estrtonum(s);

    eassert(num.type == N_INT);
    eassert(num.value.i == 100);
}

void estrtonum_hundreds_neg_test()
{
    auto s = Str_Lit("-123");

    auto num = estrtonum(s);

    eassert(num.type == N_INT);
    eassert(num.value.i == -123);
}

void estrtonum_thousands_pos_test()
{
    auto s = Str_Lit("1000");

    auto num = estrtonum(s);

    eassert(num.type == N_INT);
    eassert(num.value.i == 1000);
}

void estrtonum_thousands_neg_test()
{
    auto s = Str_Lit("-1234");

    auto num = estrtonum(s);

    eassert(num.type == N_INT);
    eassert(num.value.i == -1234);
}

void estrtonum_ten_thousands_pos_test()
{
    auto s = Str_Lit("10000");

    auto num = estrtonum(s);

    eassert(num.type == N_INT);
    eassert(num.value.i == 10000);
}

void estrtonum_ten_thousands_neg_test()
{
    auto s = Str_Lit("-12345");

    auto num = estrtonum(s);

    eassert(num.type == N_INT);
    eassert(num.value.i == -12345);
}

void estrtonum_hundred_thousands_pos_test()
{
    auto s = Str_Lit("100000");

    auto num = estrtonum(s);

    eassert(num.type == N_INT);
    eassert(num.value.i == 100000);
}

void estrtonum_hundred_thousands_neg_test()
{
    auto s = Str_Lit("-123456");

    auto num = estrtonum(s);

    eassert(num.type == N_INT);
    eassert(num.value.i == -123456);
}

void str_get_evaluates_once_test()
{
    char* words[] = {"a", "bbb"};
    int i = 0;
    Str str = Str_Get(words[i++]);
    eassert(i == 1 && is(str, "a"));
    eassert(is(*&Str_Get(words[1]), "bbb")); // callers take its address
    eassert(is(Str_Get(""), ""));
}

void str_init_test()
{
    static const Str table[] = {Str_Init("one"), Str_Init("")};
    eassert(is(table[0], "one") && is(table[1], ""));
}

void estrcmp_null_value_is_not_equal_test()
{
    Str null = {.value = NULL, .length = sizeof("hello")}; // the same length
    eassert(!estrcmp(null, Str_Lit("hello")) && !estrcmp(Str_Lit("hello"), null));
    eassert(!estrcmp_s(null, "hello", sizeof("hello")) && !estrcmp_s(Str_Lit("hello"), NULL, sizeof("hello")));
    eassert(!estrcmp_a(NULL, 6, "hello", 6) && !estrcmp_a("hello", 6, NULL, 6));
}

void estrcmp_s_test()
{
    eassert(estrcmp_s(Str_Lit("hello"), "hello", sizeof("hello")));
    eassert(estrcmp_s(Str_Lit(""), "", 1));
    eassert(!estrcmp_s(Str_Lit("hello"), "help!", sizeof("help!")));
    eassert(!estrcmp_s(Str_Lit("hello"), "hell", sizeof("hell")));
    eassert(!estrcmp_s(Str_Empty, "", 0));
}

void estrsplit_exact_test()
{
    EXACTLY(strs, estrsplit(Str_Lit("a=b"), '=', &s));
    eassert(strs && is(strs[0], "a") && is(strs[1], "b"));
    EXACTLY_TEARDOWN;
}

void estrsplit_edges_test()
{
    SCRATCH_ARENA_TEST_SETUP;
    eassert(!estrsplit(Str_Lit("=value"), '=', &s));
    eassert(!estrsplit(Str_Lit("value"), '=', &s));
    eassert(!estrsplit(Str_Lit("="), '=', &s));
    Str* strs = estrsplit(Str_Lit("A=b=c"), '=', &s); // at the first one
    eassert(strs && is(strs[0], "A") && is(strs[1], "b=c"));
    SCRATCH_ARENA_TEST_TEARDOWN;
}

void estrjoin_exact_test()
{
    EXACTLY(str, estrjoin(&Str_Lit("hello"), &Str_Lit(""), '/', &s));
    eassert(str && is(*str, "hello/"));
    EXACTLY_TEARDOWN;
}

void estrcat_exact_test()
{
    EXACTLY(str, estrcat(&Str_Lit("hello"), &Str_Lit(", world"), &s));
    eassert(str && is(*str, "hello, world"));
    EXACTLY_TEARDOWN;
}

void estrtoarr_exact_test()
{
    Str strs[] = {Str_Lit("ls"), Str_Lit("-l")};
    EXACTLY(array, estrtoarr(strs, 2, &s));
    eassert(array[0] == strs[0].value && array[1] == strs[1].value && !array[2]);
    EXACTLY_TEARDOWN;
}

void estrtoarr_none_test()
{
    EXACTLY(array, estrtoarr(NULL, 0, &s));
    eassert(array && !array[0]);
    EXACTLY_TEARDOWN;
}

void estrtrim_only_blanks_test()
{
    SCRATCH_ARENA_TEST_SETUP;
    char* texts[] = {"", " ", "   ", "a ", " a b  "};
    char* trimmed[] = {"", "", "", "a", " a b"};
    for (size_t i = 0; i < 5; ++i) {
        Str* str = estrdup(&Str_Get(texts[i]), &s);
        estrtrim(str);
        eassert(is(*str, trimmed[i]));
    }
    Str none = Str_Empty;
    estrtrim(&none);
    eassert(!none.value && !none.length);
    SCRATCH_ARENA_TEST_TEARDOWN;
}

void estrnew_exact_test()
{
    EXACTLY(str, estrnew("hello", &s));
    eassert(is(*str, "hello"));
    EXACTLY_TEARDOWN;
}

void estrdup_exact_test()
{
    char text[] = "hello";
    EXACTLY(str, estrdup(&Str_Get(text), &s));
    text[0] = 'j'; // it's a copy
    eassert(is(*str, "hello"));
    EXACTLY_TEARDOWN;
}

void estrdup_empty_test()
{
    EXACTLY(str, estrdup(&Str_Empty, &s));
    eassert(is(*str, ""));
    EXACTLY_TEARDOWN;
}

void estrndup_exact_test()
{
    EXACTLY(str, estrndup("hello", 4, &s));
    eassert(is(str, "hell"));
    EXACTLY_TEARDOWN;
}

void estrndup_nothing_test()
{
    EXACTLY(str, estrndup(NULL, 0, &s));
    eassert(is(str, ""));
    EXACTLY_TEARDOWN;
}

void estrown_test()
{
    char text[] = "hello";
    Str str = estrown(Str_Get(text));
    text[0] = 'j';
    eassert(is(str, "hello"));
    free(str.value);
    str = estrown(Str_Empty);
    eassert(is(str, ""));
    free(str.value);
}

void estrorder_test()
{
    Str strs[] = {Str_Lit("b"), Str_Lit("ab"), Str_Lit(""), Str_Lit("a"), Str_Lit("\xc3\xa9")};
    qsort(strs, 5, sizeof(Str), estrorder);
    eassert(is(strs[0], "") && is(strs[1], "a") && is(strs[2], "ab") && is(strs[3], "b") && is(strs[4], "\xc3\xa9"));
}

void estrset_test()
{
    SCRATCH_ARENA_TEST_SETUP;
    Str out = {0};
    estrset(&out, &Str_Lit("hello"), &s);
    eassert(is(out, "hello"));
    estrset(&out, &Str_Empty, &s);
    eassert(is(out, ""));
    SCRATCH_ARENA_TEST_TEARDOWN;
}

void sb_skips_empty_test()
{
    SCRATCH_ARENA_TEST_SETUP;
    Str_Builder* sb = sb_new(&s);
    sb_add(&Str_Lit(""), sb, &s);
    sb_add(&Str_Empty, sb, &s);
    eassert(!sb->n && is(*sb_to_str(sb, &s), ""));
    SCRATCH_ARENA_TEST_TEARDOWN;
}

// for the next ones: a builder with n parts, in its own memory
static Str_Builder* sb_of(size_t n, Arena* arena)
{
    Str_Builder* sb = sb_new(arena);
    for (size_t i = 0; i < n; ++i) {
        sb_add(&Str_Lit("ab"), sb, arena);
    }
    return sb;
}

void sb_to_str_exact_test()
{
    ARENA_TEST_SETUP;
    Str_Builder* sb = sb_of(3, &arena);
    EXACTLY(str, sb_to_str(sb, &s));
    eassert(is(*str, "ababab"));
    EXACTLY_TEARDOWN;
    ARENA_TEST_TEARDOWN;
}

// one byte was missing for every joiner
void sb_joined_exact_test()
{
    ARENA_TEST_SETUP;
    Str_Builder* sb = sb_of(5, &arena);
    EXACTLY(str, sb_to_joined_str(sb, ':', &s));
    eassert(is(*str, "ab:ab:ab:ab:ab"));
    EXACTLY_TEARDOWN;
    ARENA_TEST_TEARDOWN;
}

void estrsjoin_exact_test()
{
    Str strs[] = {Str_Lit("echo"), Str_Lit("a"), Str_Lit("b"), Str_Lit("c")};
    EXACTLY(str, estrsjoin(strs, 4, ' ', &s));
    eassert(str && is(*str, "echo a b c"));
    EXACTLY_TEARDOWN;
}

// each one has its place, also when it's empty
void estrsjoin_empty_parts_test()
{
    SCRATCH_ARENA_TEST_SETUP;
    Str strs[] = {Str_Lit(""), Str_Lit("a"), Str_Lit(""), Str_Empty, Str_Lit("b"), Str_Lit("")};
    eassert(is(*estrsjoin(strs, 6, '-', &s), "-a---b-"));
    eassert(is(*estrsjoin(strs, 1, '-', &s), "") && is(*estrsjoin(strs + 1, 1, '-', &s), "a"));
    eassert(is(*estrsjoin(strs, 2, '-', &s), "-a") && is(*estrsjoin(strs + 2, 2, '-', &s), "-"));
    SCRATCH_ARENA_TEST_TEARDOWN;
}

void estrisnum_not_numbers_test()
{
    eassert(!estrisnum(Str_Lit("-")) && !estrisnum(Str_Lit("")) && !estrisnum(Str_Empty));
    eassert(!estrisnum(Str_Lit("a")) && !estrisnum(Str_Lit("1a")) && !estrisnum(Str_Lit("-a")));
    eassert(!estrisnum(Str_Lit("+1")) && !estrisnum(Str_Lit("1.5")) && !estrisnum(Str_Lit("--1")));
    eassert(!estrisnum(Str_Lit("1-")) && !estrisnum(Str_Lit("/")) && !estrisnum(Str_Lit(":")));
    eassert(estrisnum(Str_Lit("0")) && estrisnum(Str_Lit("9")) && estrisnum(Str_Lit("-09")));
}

void numtostr_test()
{
    SCRATCH_ARENA_TEST_SETUP;
    eassert(is(*numtostr((Num){.type = N_INT, .value.i = INT_MIN}, &s), "-2147483648"));
    eassert(is(*numtostr((Num){.type = N_DBL, .value.d = 1.5}, &s), "1.500000"));
    SCRATCH_ARENA_TEST_TEARDOWN;
}

void numtostr_long_double_test() // has 301 digits before the point
{
    EXACTLY(str, numtostr((Num){.type = N_DBL, .value.d = -1e300}, &s));
    eassert(str->length == sizeof("-.000000") + 301 && str->length == strlen(str->value) + 1);
    EXACTLY_TEARDOWN;
}

void num_compare_test()
{
    Num one = {.type = N_INT, .value.i = 1}, two = {.type = N_INT, .value.i = 2};
    Num half = {.type = N_DBL, .value.d = 0.5}, more = {.type = N_DBL, .value.d = 0.75};
    eassert(numeq(one, one) && !numeq(one, two) && numeq(half, half) && !numeq(half, more));
    eassert(numlt(one, two) && !numlt(one, one) && numlt(half, more) && !numlt(half, half));
    eassert(numle(one, one) && !numle(two, one) && numle(half, half) && !numle(more, half));
    eassert(numgt(two, one) && !numgt(one, one) && numgt(more, half) && !numgt(half, half));
    eassert(numge(one, one) && !numge(one, two) && numge(half, half) && !numge(half, more));
    // of different types: never
    eassert(!numeq(one, half) && !numlt(half, one) && !numle(half, one) && !numgt(one, half) && !numge(one, half));
}

static int powi(int base, int exp)
{
    return numpowi((Num){.type = N_INT, .value.i = base}, (Num){.type = N_INT, .value.i = exp});
}

void numpowi_test()
{
    eassert(powi(2, 10) == 1024 && powi(3, 5) == 243 && powi(-2, 3) == -8 && powi(7, 1) == 7);
    eassert(powi(5, 0) == 1 && powi(5, -1) == 1 && powi(0, 0) == 1);
    eassert(powi(2, 31) == INT_MIN && powi(2, 32) == 0); // wraps around
    eassert(powi(1, INT_MAX) == 1);
}

void estrnum_test()
{
    {
        SCRATCH_ARENA_TEST_SETUP;
        eassert(is(estrnum(0, &s), "0") && is(estrnum(-15, &s), "-15"));
        eassert(is(estrnum(LLONG_MAX, &s), "9223372036854775807"));
        SCRATCH_ARENA_TEST_TEARDOWN;
    }

    EXACTLY(longest, estrnum(LLONG_MIN, &s));
    eassert(is(longest, "-9223372036854775808"));
    EXACTLY_TEARDOWN;
}

void estrquote_test()
{
    char* cases[][2] = {{"", "''"}, {"a b", "'a b'"}, {"it's", "'it'\\''s'"}, {"''", "''\\'''\\'''"}, {"$x\\", "'$x\\'"}};
    for (size_t i = 0; i < sizeof(cases) / sizeof(cases[0]); ++i) {
        EXACTLY(str, estrquote(Str_Get(cases[i][0]), &s));
        eassert(is(str, cases[i][1]));
        EXACTLY_TEARDOWN;
    }
    EXACTLY(str, estrquote(Str_Empty, &s));
    eassert(is(str, "''"));
    EXACTLY_TEARDOWN;
}

void sbuf_empty_test()
{
    SCRATCH_ARENA_TEST_SETUP;
    Str_Buffer b = {.arena = &s};
    eassert(is(sbuf_str(&b), ""));
    sbuf_add(&b, "", 0);
    eassert(is(sbuf_str(&b), "") && !b.used);
    SCRATCH_ARENA_TEST_TEARDOWN;
}

void sbuf_add_test()
{
    SCRATCH_ARENA_TEST_SETUP;
    Str_Buffer b = {.arena = &s};
    sbuf_add(&b, "one, ", 5);
    sbuf_add(&b, "two and more", 3); // only what's asked for
    eassert(is(sbuf_str(&b), "one, two") && b.used == 8);
    sbuf_add(&b, "!", 1); // it can go on after sbuf_str
    eassert(is(sbuf_str(&b), "one, two!"));
    SCRATCH_ARENA_TEST_TEARDOWN;
}

static Str sbuf_of(size_t n, size_t step, Arena* restrict a) // n characters, step at a time
{
    char text[1000];
    memset(text, 'x', sizeof(text));
    Str_Buffer b = {.arena = a};
    for (size_t i = 0; i < n; i += step) {
        sbuf_add(&b, text, step);
    }
    return sbuf_str(&b);
}

void sbuf_grows_test()
{
    // around where it grows, and by more than twice what it has
    size_t sizes[] = {1, 2, 126, 127, 128, 129, 255, 256, 257, 1000};
    for (size_t i = 0; i < sizeof(sizes) / sizeof(sizes[0]); ++i) {
        for (size_t all = 0; all < 2; ++all) {
            EXACTLY(str, sbuf_of(sizes[i], all ? sizes[i] : 1, &s));
            eassert(str.length == sizes[i] + 1 && strlen(str.value) == sizes[i]);
            eassert(strspn(str.value, "x") == sizes[i]);
            EXACTLY_TEARDOWN;
        }
    }
}

static Str sbuf_of_file(FILE* file, const char* before, Arena* restrict a)
{
    rewind(file);
    Str_Buffer b = {.arena = a};
    sbuf_add(&b, before, strlen(before));
    return sbuf_read(&b, file) ? sbuf_str(&b) : Str_Empty;
}

void sbuf_read_test()
{
    size_t sizes[] = {0, 1, 4094, 4095, 4096, 4097, 8191, 8192, 20000}; // around where it grows
    for (size_t i = 0; i < sizeof(sizes) / sizeof(sizes[0]); ++i) {
        FILE* file = tmpfile();
        eassert(file);
        for (size_t k = 0; k < sizes[i]; ++k) {
            fputc('a' + (int)(k % 26), file);
        }
        EXACTLY(str, sbuf_of_file(file, "", &s));
        eassert(str.length == sizes[i] + 1 && strlen(str.value) == sizes[i]);
        for (size_t k = 0; k < sizes[i]; ++k) {
            eassert(str.value[k] == 'a' + (char)(k % 26));
        }
        EXACTLY_TEARDOWN;
        fclose(file);
    }
}

void sbuf_read_after_add_test()
{
    FILE* file = tmpfile();
    eassert(file);
    fputs("of the file\n", file);
    EXACTLY(str, sbuf_of_file(file, "text ", &s));
    eassert(is(str, "text of the file\n"));
    EXACTLY_TEARDOWN;
    fclose(file);
}

void sbuf_read_directory_test()
{
    FILE* file = fopen("/", "r"); // opens, but can't be read
    eassert(file);
    SCRATCH_ARENA_TEST_SETUP;
    Str_Buffer b = {.arena = &s};
    eassert(!sbuf_read(&b, file));
    eassert(sbuf_str(&b).length == 1);
    SCRATCH_ARENA_TEST_TEARDOWN;
    fclose(file);
}

void char_hex_value_test()
{
    const char* digits = "0123456789abcdef";
    for (int i = 0; i < 16; ++i) {
        eassert(char_hex_value(digits[i]) == i);
    }
    eassert(char_hex_value('A') == 10 && char_hex_value('F') == 15);
    eassert(char_hex_value('g') == -1 && char_hex_value('G') == -1 && char_hex_value('/') == -1);
    eassert(char_hex_value(':') == -1 && char_hex_value(0) == -1 && char_hex_value('`') == -1);
}

void char_to_utf8_test()
{
    struct {
        uint32_t cp;
        const char* utf8;
    } cases[] = {{'a', "a"},           {0x7F, "\x7F"},         {0x80, "\xC2\x80"},         {0x7FF, "\xDF\xBF"},
                 {0x800, "\xE0\xA0\x80"}, {0xFFFF, "\xEF\xBF\xBF"}, {0x10000, "\xF0\x90\x80\x80"},
                 {0x10FFFF, "\xF4\x8F\xBF\xBF"}, {0x110000, ""},       {UINT32_MAX, ""}};
    for (size_t i = 0; i < sizeof(cases) / sizeof(cases[0]); ++i) {
        char out[CHAR_UTF8_MAX];
        size_t n = char_to_utf8(cases[i].cp, out);
        eassert(n == strlen(cases[i].utf8) && !memcmp(out, cases[i].utf8, n));
    }
}

void str_tests()
{
    etest_start();

    etest_run(estrcmp_no_length_test);
    etest_run(estrcmp_null_test);
    etest_run(estrcmp_s1_null_test);
    etest_run(estrcmp_empty_string_test);
    etest_run(estrcmp_true_test);
    etest_run(estrcmp_false_test);
    etest_run(estrcmp_mismatched_lengths_false_test);
    etest_run(estrcmp_partial_comparison_true_test);
    etest_run(estrcmp_partial_comparison_false_test);

    etest_run(estrcmp_a_no_length_test);
    etest_run(estrcmp_a_null_test);
    etest_run(estrcmp_a_s1_null_test);
    etest_run(estrcmp_a_empty_string_test);
    etest_run(estrcmp_a_true_test);
    etest_run(estrcmp_a_false_test);
    etest_run(estrcmp_a_mismatched_lengths_false_test);
    etest_run(estrcmp_a_partial_comparison_true_test);
    etest_run(estrcmp_a_partial_comparison_false_test);

    etest_run(estrsplit_bad_value_returns_null_test);
    etest_run(estrsplit_last_pos_splitter_returns_null_test);
    etest_run(estrsplit_valid_input_returns_strs_test);
    etest_run(estrsplit_first_part_null_terminated_test);
    etest_run(estrtonum_test);
    etest_run(estrsplit_valid_input_alternate_splitter_returns_strs_test);

    etest_run(estrjoin_bad_value_returns_null_test);
    etest_run(estrjoin_one_bad_value_returns_null_test);
    etest_run(estrjoin_other_bad_value_returns_null_test);
    etest_run(estrjoin_valid_values_returns_joined_str_test);

    etest_run(estrcat_bad_value_returns_null_test);
    etest_run(estrcat_one_bad_value_returns_null_test);
    etest_run(estrcat_other_bad_value_returns_null_test);
    etest_run(estrcat_valid_values_returns_concatted_str_test);
    etest_run(estrcat_valid_mixed_values_returns_concatted_str_test);

    etest_run(estridx_returns_idx_test);
    etest_run(estridx_not_found_returns_negative_one_test);

    etest_run(estrtoarr_single_test);
    etest_run(estrtoarr_two_test);
    etest_run(estrtoarr_multiple_test);

    etest_run(estrtrim_test);
    etest_run(estrtrim_nothing_to_trim_test);

    etest_run(sb_test);
    etest_run(sb_many_test);
    etest_run(sb_realloc_test);
    etest_run(sb_multiple_realloc_test);

    etest_run(sb_joined_test);
    etest_run(sb_joined_empty_test);
    etest_run(sb_joined_many_test);
    etest_run(sb_joined_realloc_test);
    etest_run(sb_joined_multiple_realloc_test);
    etest_run(sb_joined_path_test);
    etest_run(sb_joined_path_in_scratch_to_perm_test);

    etest_run(estrisnum_test);

    etest_run(estrtonum_pos_test);
    etest_run(estrtonum_neg_test);
    etest_run(estrtonum_tens_pos_test);
    etest_run(estrtonum_tens_neg_test);
    etest_run(estrtonum_hundreds_pos_test);
    etest_run(estrtonum_hundreds_neg_test);
    etest_run(estrtonum_thousands_pos_test);
    etest_run(estrtonum_thousands_neg_test);
    etest_run(estrtonum_ten_thousands_pos_test);
    etest_run(estrtonum_ten_thousands_neg_test);
    etest_run(estrtonum_hundred_thousands_pos_test);
    etest_run(estrtonum_hundred_thousands_neg_test);

    etest_run(str_get_evaluates_once_test);
    etest_run(str_init_test);
    etest_run(estrcmp_null_value_is_not_equal_test);
    etest_run(estrcmp_s_test);
    etest_run(estrsplit_exact_test);
    etest_run(estrsplit_edges_test);
    etest_run(estrjoin_exact_test);
    etest_run(estrcat_exact_test);
    etest_run(estrtoarr_exact_test);
    etest_run(estrtoarr_none_test);
    etest_run(estrtrim_only_blanks_test);
    etest_run(estrnew_exact_test);
    etest_run(estrdup_exact_test);
    etest_run(estrdup_empty_test);
    etest_run(estrndup_exact_test);
    etest_run(estrndup_nothing_test);
    etest_run(estrown_test);
    etest_run(estrorder_test);
    etest_run(estrset_test);
    etest_run(sb_skips_empty_test);
    etest_run(sb_to_str_exact_test);
    etest_run(sb_joined_exact_test);
    etest_run(estrsjoin_exact_test);
    etest_run(estrsjoin_empty_parts_test);
    etest_run(estrisnum_not_numbers_test);
    etest_run(estrnum_test);
    etest_run(estrquote_test);
    etest_run(sbuf_empty_test);
    etest_run(sbuf_add_test);
    etest_run(sbuf_grows_test);
    etest_run(sbuf_read_test);
    etest_run(sbuf_read_after_add_test);
    etest_run(sbuf_read_directory_test);
    etest_run(char_hex_value_test);
    etest_run(char_to_utf8_test);

    etest_run(numtostr_test);
    etest_run(numtostr_long_double_test);
    etest_run(num_compare_test);
    etest_run(numpowi_test);

    etest_finish();
}

#ifndef TEST_ALL
int main()
{
    str_tests();

    return EXIT_SUCCESS;
}
#endif /* ifndef TEST_ALL */
