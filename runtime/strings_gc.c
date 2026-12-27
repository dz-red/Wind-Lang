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
static _Thread_local WindStrRoot *roots;
static _Thread_local WindStrTemps *temps;
#ifndef WIND_THREADS
static size_t new_blocks;
#endif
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
#ifdef WIND_THREADS
#include "hosted_sync.h"
#include "hosted_thread.h"
#include <errno.h>
#include <stdatomic.h>
typedef struct Mutator {
    struct Mutator *next;
    WindGcLocal local;
    WindStrState snapshot;
    size_t blocks, bytes;
    int blocked;
} Mutator;
static _Thread_local Mutator current;
static Mutator *mutators;
static WindLock world = WIND_LOCK_INIT;
static WindCondition changed = WIND_CONDITION_INIT;
static size_t running;
static int collecting;
_Atomic int wind_str_needs_collection;

void wind_str_attach(void) {
    wind_lock(&world);
    while (collecting) wind_wait(&changed, &world);
    if (stress < 0) stress = getenv("WGC_STRESS") != NULL;
    current = (Mutator){.next = mutators};
    mutators = &current;
    running++;
    wind_unlock(&world);
}

void wind_str_detach(void) {
    wind_lock(&world);
    Mutator **link = &mutators;
    while (*link && *link != &current) link = &(*link)->next;
    if (!*link || current.blocked || roots || temps) abort();
    wind_gc_local_release(&strings, &current.local);
    *link = current.next;
    if (--running == 0 && collecting) wind_wake_all(&changed);
    wind_unlock(&world);
}

static void park(void) {
    if (current.blocked || !running) abort();
    current.snapshot = wind_str_snapshot();
    current.blocked = 1;
    if (--running == 0 && collecting) wind_wake_all(&changed);
}

static void resume(void) {
    if (!current.blocked) abort();
    while (collecting) wind_wait(&changed, &world);
    current.blocked = 0;
    running++;
}

void wind_str_block(void) {
    wind_lock(&world);
    park();
    wind_unlock(&world);
}

void wind_str_resume(void) {
    int saved_errno = errno;
#ifdef _WIN32
    DWORD saved_error = GetLastError();
#endif
    wind_lock(&world);
    resume();
    wind_unlock(&world);
    errno = saved_errno;
#ifdef _WIN32
    SetLastError(saved_error);
#endif
}
#else
int wind_str_needs_collection;
#endif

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
#if WIND_MEMCHECK && defined(WIND_THREADS)
        wind_gc_temporary(sizeof *temp, 0);
#elif WIND_MEMCHECK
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
#if WIND_MEMCHECK && defined(WIND_THREADS)
    wind_gc_temporary(sizeof *temp, 1);
#elif WIND_MEMCHECK
    wind_mc_metrics.temporary += sizeof *temp;
    wind_mc_reserved();
#endif
    temp->value = value;
    temp->next = temps->head;
    temps->head = temp;
    return value;
}

void *wind_str_alloc_traced(size_t size, WindGcTrace trace) {
#ifdef WIND_THREADS
    void *data = wind_gc_local_alloc(&strings, &current.local, size, trace);
    if (!data) _wt_fatal("cannot allocate managed memory");
    current.bytes += size;
    current.blocks++;
    if (stress || current.blocks >= next_gc
#if WIND_GC_POLICY != 0
        || current.bytes >= next_bytes
#endif
    ) atomic_store_explicit(&wind_str_needs_collection, 1, memory_order_relaxed);
#else
    void *data = trace ? wind_gc_alloc_traced(&strings, size, trace) : wind_gc_alloc(&strings, size);
    if (!data) _wt_fatal("cannot allocate managed memory");
    new_blocks++;
    if (stress < 0) stress = getenv("WGC_STRESS") != NULL;
    if (stress || new_blocks >= next_gc) wind_str_needs_collection = 1;
#if WIND_GC_POLICY != 0
    if (strings.bytes - live_bytes >= next_bytes) wind_str_needs_collection = 1;
#endif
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

static void trace_state(WindStrState state, WindGcVisit visit, void *context) {
    for (WindStrRoot *root = state.roots; root; root = root->prev) {
#if WIND_MEMCHECK >= 3
        wind_gc_memcheck_root(visit, context, root->name);
#endif
        root->trace(root->slot, root->count, visit, context);
    }
#if WIND_MEMCHECK >= 3
    wind_gc_memcheck_root(visit, context, "temporary root");
#endif
    for (WindStrTemps *scope = state.temps; scope; scope = scope->prev) {
        for (size_t i = 0; i < scope->used; i++) visit(context, scope->small[i]);
        for (struct WindStrTemp *temp = scope->head; temp; temp = temp->next)
            visit(context, temp->value);
    }
}

static void trace_roots(const void *data, WindGcVisit visit, void *context) {
    (void)data;
#ifdef WIND_THREADS
    for (Mutator *m = mutators; m; m = m->next)
        trace_state(m == &current ? wind_str_snapshot() : m->snapshot, visit, context);
#else
    trace_state(wind_str_snapshot(), visit, context);
#endif
}

static void collect(void) {
    if (!strings.count) { wind_str_needs_collection = 0; return; }
#if WIND_GC_POLICY >= 2
    size_t before = strings.bytes;
#endif
    wind_gc_collect_with(&strings, NULL, trace_roots);
#ifndef WIND_THREADS
    new_blocks = 0;
#endif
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

void wind_str_collect(void) {
#ifdef WIND_THREADS
    wind_lock(&world);
    park();
    if (!collecting) {
        collecting = 1;
        wind_str_needs_collection = 1;
        while (running) wind_wait(&changed, &world);
        for (Mutator *m = mutators; m; m = m->next) {
            wind_gc_local_release(&strings, &m->local);
            m->blocks = m->bytes = 0;
        }
        collect();
        wind_resource_sweep(&strings);
        collecting = 0;
        wind_wake_all(&changed);
    }
    resume();
    wind_unlock(&world);
    wind_resource_drain();
#else
    collect();
#endif
}

void wind_str_destroy(void) {
#ifdef WIND_THREADS
    wind_gc_local_release(&strings, &current.local);
#endif
    wind_gc_destroy(&strings);
#ifndef WIND_THREADS
    new_blocks = 0;
#endif
    next_gc = MIN_BLOCKS;
#if WIND_GC_POLICY != 0
    live_bytes = 0;
    next_bytes = WIND_GC_POLICY == 3 ? 2 * MIN_BYTES : MIN_BYTES;
#endif
    wind_str_needs_collection = 0;
}

#if WIND_MEMCHECK
int wind_str_memcheck_finish(int status, const char *reason) {
#ifdef WIND_THREADS
    wind_gc_local_release(&strings, &current.local);
#endif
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
