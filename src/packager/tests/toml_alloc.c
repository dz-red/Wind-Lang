// SPDX-License-Identifier: GPL-3.0-only
#include "toml.h"
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>

static size_t remaining, live;

static void *allocate(size_t size) {
    if (!remaining) return NULL;
    --remaining;
    void *p = malloc(size);
    if (p) ++live;
    return p;
}

static void release(void *p) {
    if (p) --live;
    free(p);
}

int main(void) {
    char input[] = "arrays=[[1,2], [3,4], [{ key = 'text' }]]\n"
                   "[parent.child.inner]\nvalue=1\n[[items]]\nvalue=2\n[[items]]\nvalue=3\n";
    toml_set_memutil(allocate, release);
    for (size_t allowance = 0; allowance < 256; ++allowance) {
        remaining = allowance;
        char error[128];
        toml_table_t *table = toml_parse(input, error, sizeof error);
        int parsed = table != NULL;
        toml_free(table);
        assert(!live);
        if (parsed) {
            printf("TOML allocation failure checked at %zu allocation sites\n", allowance);
            return 0;
        }
    }
    return 1;
}
