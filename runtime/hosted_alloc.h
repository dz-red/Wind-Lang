// SPDX-License-Identifier: GPL-3.0-only
// Дополнительное разрешение: LICENSES/Wind-Output-and-Runtime-Exception.txt.

#ifndef WIND_HOSTED_ALLOC_H
#define WIND_HOSTED_ALLOC_H

#ifdef WIND_USE_BOEHM
#include <gc.h>
#define wind_str_alloc GC_MALLOC
#define wind_str_alloc_traced(size, tracer) GC_MALLOC(size)
#define wind_str_grow(old, used, size) GC_REALLOC((old), (size))
#else
#include "strings_gc.h"
#endif

typedef struct { char *p; size_t n, cap; } WindTextBuffer;

static inline void wind_text_char(WindTextBuffer *b, char ch) {
    if (b->n + 1 >= b->cap) {
        b->cap = b->cap ? b->cap * 2 : 32;
        b->p = wind_str_grow(b->p, b->n, b->cap);
    }
    b->p[b->n++] = ch;
}

static inline void wind_text_append(WindTextBuffer *b, const char *s) {
    while (*s) wind_text_char(b, *s++);
}

#endif
