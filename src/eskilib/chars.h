/* Copyright ncsh (C) by Alex Eski 2027 */
/* chars.h: characters as numbers, for the escapes of printf and $' ' */

#pragma once

#include <stddef.h>
#include <stdint.h>

/* char_hex_value
 * Returns: the value of a hexadecimal digit, -1 when c isn't one.
 */
[[nodiscard]]
static inline int char_hex_value(char c)
{
    if (c >= '0' && c <= '9') {
        return c - '0';
    }
    if (c >= 'a' && c <= 'f') {
        return c - 'a' + 10;
    }
    if (c >= 'A' && c <= 'F') {
        return c - 'A' + 10;
    }
    return -1;
}

/* char_to_utf8
 * Returns: how many bytes of out the character with code cp takes in UTF-8, 0 when there's no such character.
 */
#define CHAR_UTF8_MAX 4

[[nodiscard]]
static inline size_t char_to_utf8(uint32_t cp, char out[CHAR_UTF8_MAX])
{
    if (cp < 0x80) {
        out[0] = (char)cp;
        return 1;
    }
    if (cp >= 0x110000) {
        return 0;
    }
    size_t n = cp < 0x800 ? 2 : cp < 0x10000 ? 3 : 4;
    for (size_t i = n - 1; i; --i) { // 6 bits in each byte after the first
        out[i] = (char)(0x80 | (cp & 0x3F));
        cp >>= 6;
    }
    out[0] = (char)((n == 2 ? 0xC0 : n == 3 ? 0xE0 : 0xF0) | cp);
    return n;
}
