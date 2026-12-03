// SPDX-License-Identifier: GPL-3.0-only
// Дополнительное разрешение: LICENSES/Wind-Output-and-Runtime-Exception.txt.

#ifndef WIND_GC_H
#define WIND_GC_H

#include <stddef.h>

struct WindGcBlock;
struct WindGcPage;

typedef struct {
    struct WindGcBlock *head;
    struct WindGcBlock **index;
    struct WindGcPage *partial_page;
    struct WindGcPage *empty_page;
    size_t capacity;
    size_t count;
} WindGc;

void *wind_gc_alloc(WindGc *gc, size_t size);

typedef void (*WindGcVisit)(void *context, const void *ref);
typedef void (*WindGcTrace)(const void *data, WindGcVisit visit, void *context);

void *wind_gc_alloc_traced(WindGc *gc, size_t size, WindGcTrace trace);

size_t wind_gc_collect(WindGc *gc, const void *const *roots, size_t count);

size_t wind_gc_collect_with(WindGc *gc, const void *data, WindGcTrace trace_roots);

void wind_gc_destroy(WindGc *gc);

#endif
