// SPDX-License-Identifier: GPL-3.0-only
// Дополнительное разрешение: LICENSES/Wind-Output-and-Runtime-Exception.txt.

#ifndef WIND_HOSTED_NUMERIC_H
#define WIND_HOSTED_NUMERIC_H

#include <stdint.h>

int wind_parse_frac64(const char *text, double *out);

static inline int wind_frac_to_int32(double value, int32_t *out) {
    /* Проверяем границы после усечения к нулю, до приведения C. */
    if (!(value > -2147483649.0 && value < 2147483648.0)) return 0;
    *out = (int32_t)value;
    return 1;
}

static inline int wind_int_space(char c) {
    return c == ' ' || c == '\t' || c == '\n' || c == '\r' || c == '\f' || c == '\v';
}

static inline int wind_parse_int32(const char *text, int32_t *out) {
    if (!text) return 0;
    while (wind_int_space(*text)) ++text;
    int negative = *text == '-';
    if (negative || *text == '+') ++text;
    if (*text < '0' || *text > '9') return 0;
    uint32_t limit = (uint32_t)INT32_MAX + (uint32_t)negative;
    uint32_t value = 0;
    do {
        uint32_t digit = (uint32_t)(*text++ - '0');
        if (value > (limit - digit) / 10u) return 0;
        value = value * 10u + digit;
    } while (*text >= '0' && *text <= '9');
    while (wind_int_space(*text)) ++text;
    if (*text) return 0;
    *out = negative ? (int32_t)(-(int64_t)value) : (int32_t)value;
    return 1;
}

#endif
