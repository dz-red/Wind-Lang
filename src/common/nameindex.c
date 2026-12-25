// SPDX-License-Identifier: GPL-3.0-only
#include "common/nameindex.h"
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

WindNameEntry *wind_name_entries(int count) {
    if (!count) return NULL;
    WindNameEntry *items = (size_t)count <= SIZE_MAX / sizeof *items ? malloc((size_t)count * sizeof *items) : NULL;
    if (!items) { fputs("cannot allocate name index\n", stderr); exit(1); }
    return items;
}

static int by_name(const void *left, const void *right) {
    const WindNameEntry *a = left, *b = right;
    int cmp = strcmp(a->name, b->name);
    return cmp ? cmp : (a->ordinal > b->ordinal) - (a->ordinal < b->ordinal);
}

void wind_name_sort(WindNameIndex *index) {
    if (index->count > 1) qsort(index->items, (size_t)index->count, sizeof *index->items, by_name);
}

static int bound(const WindNameIndex *index, int lo, const char *prefix, size_t length, const char *suffix, int upper) {
    int hi = index->count;
    while (lo < hi) {
        int mid = lo + (hi - lo) / 2;
        const char *name = index->items[mid].name;
        int cmp = length ? strncmp(name, prefix, length) : 0;
        if (!cmp && suffix) cmp = strcmp(name + length, suffix);
        if (cmp < 0 || (!cmp && upper)) lo = mid + 1;
        else hi = mid;
    }
    return lo;
}

WindNameRange wind_name_range(const WindNameIndex *index, const char *prefix, size_t length, const char *suffix) {
    int begin = bound(index, 0, prefix, length, suffix, 0);
    return (WindNameRange){begin, bound(index, begin, prefix, length, suffix, 1)};
}
