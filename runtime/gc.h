// SPDX-License-Identifier: GPL-3.0-only
// Дополнительное разрешение: LICENSES/Wind-Output-and-Runtime-Exception.txt.

#ifndef WIND_GC_H
#define WIND_GC_H

#include <stddef.h>

struct WindGcLarge;
struct WindGcIndexEntry;
struct WindGcPage;

typedef struct {
    struct WindGcLarge *head; /* large objects only */
    struct WindGcIndexEntry *index;
    struct WindGcPage *pages;
    struct WindGcPage *available[6];
    struct WindGcPage *empty_pages[6];
    size_t index_used;
    size_t capacity;
    size_t count;
    size_t bytes;
} WindGc;

void *wind_gc_alloc(WindGc *gc, size_t size);

typedef void (*WindGcVisit)(void *context, const void *ref);
typedef void (*WindGcTrace)(const void *data, WindGcVisit visit, void *context);

void *wind_gc_alloc_traced(WindGc *gc, size_t size, WindGcTrace trace);
#ifdef WIND_THREADS
typedef struct {
    struct WindGcPage *pages[6];
    size_t count, bytes;
} WindGcLocal;
void *wind_gc_local_alloc(WindGc *gc, WindGcLocal *local, size_t size, WindGcTrace trace);
#if WIND_MEMCHECK
void wind_gc_temporary(size_t amount, int added);
#endif
int wind_gc_has_block(const WindGc *gc, const void *value);
void wind_gc_local_release(WindGc *gc, WindGcLocal *local);
#endif

size_t wind_gc_collect(WindGc *gc, const void *const *roots, size_t count);

size_t wind_gc_collect_with(WindGc *gc, const void *data, WindGcTrace trace_roots);

void wind_gc_destroy(WindGc *gc);
#if WIND_MEMCHECK
void wind_gc_memcheck_snapshot(WindGc *gc, WindGcTrace trace_roots);
#endif
#if WIND_MEMCHECK >= 3
void wind_gc_memcheck_root(WindGcVisit visit, void *ctx, const char *root);
#endif

#endif
