// SPDX-License-Identifier: GPL-3.0-only
// Дополнительное разрешение: LICENSES/Wind-Output-and-Runtime-Exception.txt.

#include "strings_gc.h"
#include "gc.h"
#include "hosted_control.h"
#include "memcheck.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static WindGc strings;
static WindStrRoot *roots;
static WindStrTemps *temps;
static size_t new_blocks;
enum { MIN_BLOCKS = 128, MIN_BYTES = 64 * 1024 };
#ifndef WIND_GC_POLICY
#define WIND_GC_POLICY 3
#endif
#if WIND_GC_POLICY < 0 || WIND_GC_POLICY > 3
#error Unsupported WGC benchmark policy
#endif
static size_t next_gc = MIN_BLOCKS;
#if WIND_GC_POLICY != 0
static size_t live_bytes;
static size_t next_bytes = WIND_GC_POLICY == 3 ? 2 * MIN_BYTES : MIN_BYTES;
#endif
static int stress = -1;
int wind_str_needs_collection;

struct WindStrTemp {
    void *value;
    struct WindStrTemp *next;
};

void wind_str_root_enter(WindStrRoot *root, const volatile void *slot, size_t count, WindRootTrace trace) {
    root->slot = slot;
    root->count = count;
    root->trace = trace;
#if WIND_MEMCHECK >= 3
    root->name = "runtime root";
#endif
    root->prev = roots;
    roots = root;
}

void wind_str_trace_slots(const volatile void *slot, size_t count, WindGcVisit visit, void *context) {
    char *const volatile *strings = slot;
    for (size_t i = 0; i < count; i++) visit(context, strings[i]);
}

void wind_ref_trace_slots(const volatile void *slot, size_t count, WindGcVisit visit, void *context) {
    void *const volatile *refs = slot;
    for (size_t i = 0; i < count; i++) visit(context, refs[i]);
}

void wind_cstr_trace_slots(const volatile void *slot, size_t count, WindGcVisit visit, void *context) {
    const char *const volatile *strings = slot;
    for (size_t i = 0; i < count; i++) visit(context, strings[i]);
}

void wind_str_root_leave(WindStrRoot *root) {
    if (roots != root) _wt_fatal("unbalanced WGC roots");
    roots = root->prev;
}

void wind_str_temps_enter(WindStrTemps *scope) {
    scope->prev = temps;
    scope->head = NULL;
    scope->used = 0;
    temps = scope;
}

void wind_str_temps_leave(WindStrTemps *scope) {
    if (!scope || temps != scope) _wt_fatal("unbalanced WGC temporaries");
    while (scope->head) {
        struct WindStrTemp *temp = scope->head;
        scope->head = temp->next;
#if WIND_MEMCHECK
        wind_mc_metrics.temporary -= sizeof *temp;
#endif
        free(temp);
    }
    temps = scope->prev;
}

void *wind_str_keep(void *value) {
    if (!temps || !value) return value;
    if (temps->used < sizeof temps->small / sizeof *temps->small) {
        temps->small[temps->used++] = value;
        return value;
    }
    struct WindStrTemp *temp = malloc(sizeof *temp);
    if (!temp) _wt_fatal("cannot protect temporary value");
#if WIND_MEMCHECK
    wind_mc_metrics.temporary += sizeof *temp;
    wind_mc_reserved();
#endif
    temp->value = value;
    temp->next = temps->head;
    temps->head = temp;
    return value;
}

void *wind_str_alloc_traced(size_t size, WindGcTrace trace) {
    void *data = trace ? wind_gc_alloc_traced(&strings, size, trace) : wind_gc_alloc(&strings, size);
    if (!data) _wt_fatal("cannot allocate managed memory");
    new_blocks++;
    if (stress < 0) stress = getenv("WGC_STRESS") != NULL;
    if (stress || new_blocks >= next_gc) wind_str_needs_collection = 1;
#if WIND_GC_POLICY != 0
    if (strings.bytes - live_bytes >= next_bytes) wind_str_needs_collection = 1;
#endif
    return wind_str_keep(data);
}

void *wind_str_alloc(size_t size) {
    return wind_str_alloc_traced(size, NULL);
}

void *wind_str_grow(const void *old, size_t used, size_t size) {
    if (used > size || (used && !old)) _wt_fatal("invalid WGC buffer growth");
    void *data = wind_str_alloc(size);
    if (old && used) memcpy(data, old, used);
    return data;
}

char *wind_str_at(const char *s, int index) {
    if (!s || index < 0 || (size_t)index >= strlen(s)) {
        /* Поведение строковых индексов не меняется вместе с массивами. */
        fprintf(stderr, "str index %d out of range\n", index);
        exit(EXIT_FAILURE);
    }
    char *part = wind_str_alloc(2);
    part[0] = s[index];
    part[1] = '\0';
    return part;
}

static void trace_roots(const void *data, WindGcVisit visit, void *context) {
    (void)data;
    for (WindStrRoot *root = roots; root; root = root->prev) {
#if WIND_MEMCHECK >= 3
        wind_gc_memcheck_root(visit, context, root->name);
#endif
        root->trace(root->slot, root->count, visit, context);
    }
#if WIND_MEMCHECK >= 3
    wind_gc_memcheck_root(visit, context, "temporary root");
#endif
    for (WindStrTemps *scope = temps; scope; scope = scope->prev) {
        for (size_t i = 0; i < scope->used; i++) visit(context, scope->small[i]);
        for (struct WindStrTemp *temp = scope->head; temp; temp = temp->next)
            visit(context, temp->value);
    }
}

void wind_str_collect(void) {
    if (!strings.count) { wind_str_needs_collection = 0; return; }
#if WIND_GC_POLICY >= 2
    size_t before = strings.bytes;
#endif
    wind_gc_collect_with(&strings, NULL, trace_roots);
    new_blocks = 0;
#if WIND_GC_POLICY >= 2
    /* Если почти всё выжило, реже обходим тот же граф. */
    size_t divisor = strings.bytes > before - before / 4 ? 1 :
                     strings.bytes < before / 2 ? 4 : 2;
#else
    size_t divisor = 2;
#endif
    next_gc = MIN_BLOCKS + strings.count / divisor;
#if WIND_GC_POLICY != 0
    live_bytes = strings.bytes;
    size_t floor = WIND_GC_POLICY == 3 ? 2 * MIN_BYTES : MIN_BYTES;
    size_t allowance = live_bytes / divisor;
    if (WIND_GC_POLICY == 3) {
        /* Повторный обход большого живого графа дороже нескольких буферов. */
        allowance = allowance > SIZE_MAX / 2 ? SIZE_MAX : allowance * 2;
    }
    next_bytes = allowance > SIZE_MAX - floor ? SIZE_MAX : floor + allowance;
#endif
    wind_str_needs_collection = stress > 0 && strings.count != 0;
}

void wind_str_destroy(void) {
    wind_gc_destroy(&strings);
    new_blocks = 0;
    next_gc = MIN_BLOCKS;
#if WIND_GC_POLICY != 0
    live_bytes = 0;
    next_bytes = WIND_GC_POLICY == 3 ? 2 * MIN_BYTES : MIN_BYTES;
#endif
    wind_str_needs_collection = 0;
}

#if WIND_MEMCHECK
int wind_str_memcheck_finish(int status, const char *reason) {
    wind_gc_memcheck_snapshot(&strings, trace_roots);
    if (status && !strcmp(reason, "uncaught-exception")) wind_str_unwind((WindStrState){0});
    wind_str_destroy();
    return wind_mc_finish(status, reason);
}
#endif

WindStrState wind_str_snapshot(void) {
    return (WindStrState){roots, temps};
}

void wind_str_unwind(WindStrState state) {
    while (temps != state.temps) wind_str_temps_leave(temps);
    roots = state.roots;
}
