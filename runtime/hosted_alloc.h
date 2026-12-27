// SPDX-License-Identifier: GPL-3.0-only
// Дополнительное разрешение: LICENSES/Wind-Output-and-Runtime-Exception.txt.

#ifndef WIND_HOSTED_ALLOC_H
#define WIND_HOSTED_ALLOC_H

#include <stdint.h>
#include "hosted_control.h"

#ifdef WIND_USE_BOEHM
#include <gc.h>
#ifdef WIND_THREADS
#include <stdatomic.h>
#include <stdbool.h>
extern atomic_bool wind_has_resource_channels;
void wind_boehm_poll_resources(void);
static inline void wind_boehm_after_alloc(void) {
    if (atomic_load_explicit(&wind_has_resource_channels, memory_order_relaxed)) wind_boehm_poll_resources();
}
#else
#define wind_boehm_after_alloc() ((void)0)
#endif
static inline void *wind_str_alloc(size_t size) {
    void *p = GC_MALLOC(size);
    if (!p) _wt_fatal("cannot allocate managed memory");
    wind_boehm_after_alloc();
    return p;
}
static inline void *wind_boehm_grow(void *old, size_t size) {
    void *p = old ? GC_REALLOC(old, size) : GC_MALLOC(size);
    if (!p) _wt_fatal("cannot allocate managed memory");
    wind_boehm_after_alloc();
    return p;
}
#define wind_str_alloc_traced(size, tracer) wind_str_alloc(size)
#define wind_str_grow(old, used, size) wind_boehm_grow((old), (size))
#else
#include "strings_gc.h"
#endif

#if defined(WIND_THREADS) && !defined(WIND_USE_BOEHM)
#define WIND_BLOCKING(operation) ({ wind_str_block(); __auto_type wind_result = (operation); \
                                   wind_str_resume(); wind_result; })
#else
#define WIND_BLOCKING(operation) (operation)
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
