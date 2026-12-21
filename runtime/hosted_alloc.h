// SPDX-License-Identifier: GPL-3.0-only
// Дополнительное разрешение: LICENSES/Wind-Output-and-Runtime-Exception.txt.

#ifndef WIND_HOSTED_ALLOC_H
#define WIND_HOSTED_ALLOC_H

#include <stdint.h>
#include "hosted_control.h"

#ifdef WIND_USE_BOEHM
#include <gc.h>
static inline void *wind_str_alloc(size_t size) {
    void *p = GC_MALLOC(size);
    if (!p) _wt_fatal("cannot allocate managed memory");
    return p;
}
static inline void *wind_boehm_grow(void *old, size_t size) {
    void *p = old ? GC_REALLOC(old, size) : GC_MALLOC(size);
    if (!p) _wt_fatal("cannot allocate managed memory");
    return p;
}
#define wind_str_alloc_traced(size, tracer) wind_str_alloc(size)
#define wind_str_grow(old, used, size) wind_boehm_grow((old), (size))
#else
#include "strings_gc.h"
#endif

typedef struct { char *p; size_t n, cap; } WindTextBuffer;

static inline void wind_text_char(WindTextBuffer *b, char ch) {
    if (b->n + 1 >= b->cap) {
        if (b->cap > SIZE_MAX / 2) _wt_fatal("text buffer is too large");
        b->cap = b->cap ? b->cap * 2 : 32;
        b->p = wind_str_grow(b->p, b->n, b->cap);
    }
    b->p[b->n++] = ch;
}

static inline void wind_text_append(WindTextBuffer *b, const char *s) {
    while (*s) wind_text_char(b, *s++);
}

#endif
