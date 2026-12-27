// SPDX-License-Identifier: GPL-3.0-only
// Дополнительное разрешение: LICENSES/Wind-Output-and-Runtime-Exception.txt.

#if !defined(_WIN32) && !defined(_POSIX_C_SOURCE)
#define _POSIX_C_SOURCE 200112L
#endif

#include "gc.h"
#include "memcheck.h"
#if defined(WIND_GC_PROFILE) || WIND_MEMCHECK
#include "hosted_clock.h"
#endif

#include <stdbool.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#ifdef _WIN32
#include <malloc.h>
#endif

#ifndef __has_feature
#define __has_feature(feature) 0
#endif
#if defined(__SANITIZE_ADDRESS__) || __has_feature(address_sanitizer)
#include <sanitizer/asan_interface.h>
#else
#define ASAN_POISON_MEMORY_REGION(p, size) ((void)0)
#define ASAN_UNPOISON_MEMORY_REGION(p, size) ((void)0)
#endif

#ifdef WIND_GC_PROFILE
#include <inttypes.h>
#include <stdio.h>

static struct {
    uint64_t allocations, allocation_samples, alloc_ns;
    uint64_t collections, released, mark_ns, sweep_ns, destroy_ns;
    uint64_t max_pause_ns;
    size_t peak_payload_bytes;
} profile;

static void print_profile(void) {
    fprintf(stderr,
            "WGC_PROFILE {\"allocations\":%" PRIu64 ",\"allocation_samples\":%" PRIu64
            ",\"alloc_sample_ns\":%" PRIu64 ",\"collections\":%" PRIu64
            ",\"released\":%" PRIu64 ",\"mark_ns\":%" PRIu64 ",\"sweep_ns\":%" PRIu64
            ",\"destroy_ns\":%" PRIu64 ",\"max_pause_ns\":%" PRIu64 ",\"peak_payload_bytes\":%zu}\n",
            profile.allocations, profile.allocation_samples, profile.alloc_ns,
            profile.collections, profile.released, profile.mark_ns, profile.sweep_ns, profile.destroy_ns,
            profile.max_pause_ns, profile.peak_payload_bytes);
}
#endif

/* Payload and per-slot metadata are separate. A page is an aligned 4 KiB
 * payload area, not necessarily an OS page. Only allocated exact slot starts
 * are accepted as managed references. No speculative pointer dereferences. */
enum { PAGE_BYTES = 4096, CLASS_COUNT = 6, BIT_WORDS = 4 };
_Static_assert(_Alignof(max_align_t) <= 16, "WGC size classes require max alignment <= 16");

struct WindGcBlock {
    WindGcTrace trace;
    struct WindGcBlock *pending_next;
    void *data;
    size_t size_and_mark; /* mark bit used only for large allocations */
#if WIND_MEMCHECK >= 3
    const WindMcSite *site;
    struct WindGcBlock *parent;
    const char *root;
#endif
};

struct WindGcLarge {
    _Alignas(max_align_t) struct WindGcBlock meta;
    struct WindGcLarge *next;
};

struct WindGcPage {
    struct WindGcPage *next, *available_next;
    unsigned char *data;
    uint16_t slots, live;
    uint8_t cls, shift, first_free_word;
    uint64_t allocated[BIT_WORDS], marked[BIT_WORDS];
    struct WindGcBlock meta[];
};

struct WindGcIndexEntry {
    uintptr_t key; /* page base | 1, or exact large allocation address */
    void *value;
};

static unsigned first_bit(uint64_t bits) {
    return (unsigned)__builtin_ctzll((unsigned long long)bits);
}

static unsigned size_class(size_t size) {
    unsigned cls = 0;
    while (size > ((size_t)16 << cls)) ++cls;
    return cls;
}

static unsigned page_words(const struct WindGcPage *p) {
    return (p->slots + 63) / 64;
}

static uint64_t valid_bits(const struct WindGcPage *p, unsigned w) {
    unsigned left = p->slots - w * 64;
    return left >= 64 ? UINT64_MAX : (UINT64_C(1) << left) - 1;
}

static size_t page_bytes(unsigned cls) {
    return PAGE_BYTES + sizeof(struct WindGcPage) +
        (PAGE_BYTES / ((size_t)16 << cls)) * sizeof(struct WindGcBlock);
}

static uintptr_t page_key(const void *ref) {
    return ((uintptr_t)ref & ~(uintptr_t)(PAGE_BYTES - 1)) | 1;
}

static size_t bucket_of(uintptr_t key, size_t capacity) {
    uintptr_t bits = (key & 1) ? key >> 12 : key >> 3;
    bits ^= bits >> 17;
    bits *= (uintptr_t)UINT64_C(0x9e3779b97f4a7c15);
    return (bits ^ (bits >> (sizeof bits * 4))) & (capacity - 1);
}

static void *index_find(const WindGc *gc, uintptr_t key) {
    if (!gc->capacity) return NULL;
    size_t mask = gc->capacity - 1, i = bucket_of(key, gc->capacity);
    while (gc->index[i].key) {
        if (gc->index[i].key == key) return gc->index[i].value;
        i = (i + 1) & mask;
    }
    return NULL;
}

#ifdef WIND_THREADS
int wind_gc_has_block(const WindGc *gc, const void *value) {
    if (!gc->capacity) return 0;
    uintptr_t addr = (uintptr_t)value;
    struct WindGcPage *page = index_find(gc, page_key(value));
    if (!page) return index_find(gc, addr) != NULL;
    uintptr_t offset = addr - (uintptr_t)page->data;
    if (offset >= PAGE_BYTES || (offset & (((size_t)1 << page->shift) - 1))) return 0;
    size_t i = offset >> page->shift;
    return (page->allocated[i / 64] >> (i % 64)) & 1;
}
#endif

static void index_put(WindGc *gc, uintptr_t key, void *value) {
    size_t mask = gc->capacity - 1, i = bucket_of(key, gc->capacity);
    while (gc->index[i].key) i = (i + 1) & mask;
    gc->index[i] = (struct WindGcIndexEntry){key, value};
    ++gc->index_used;
}

static bool grow_index(WindGc *gc) {
    if (gc->capacity && gc->index_used < gc->capacity / 4 * 3) return true;
    if (gc->capacity > SIZE_MAX / 2 / sizeof *gc->index) return false;
    size_t capacity = gc->capacity ? gc->capacity * 2 : 64;
    struct WindGcIndexEntry *index = calloc(capacity, sizeof *index);
    if (!index) return false;
    struct WindGcIndexEntry *old = gc->index;
    size_t old_capacity = gc->capacity;
    gc->index = index;
    gc->capacity = capacity;
    gc->index_used = 0;
    for (size_t i = 0; i < old_capacity; ++i)
        if (old[i].key) index_put(gc, old[i].key, old[i].value);
    free(old);
#if WIND_MEMCHECK
    wind_mc_metrics.index = capacity * sizeof *index;
    wind_mc_reserved();
#endif
    return true;
}

/* Backward-shift deletion preserves probing, with no tombstones. */
static void index_remove(WindGc *gc, uintptr_t key) {
    size_t mask = gc->capacity - 1, hole = bucket_of(key, gc->capacity);
    while (gc->index[hole].key != key) {
        if (!gc->index[hole].key) abort(); /* broken internal invariant */
        hole = (hole + 1) & mask;
    }
    for (size_t i = (hole + 1) & mask; gc->index[i].key; i = (i + 1) & mask) {
        size_t home = bucket_of(gc->index[i].key, gc->capacity);
        if (((hole - home) & mask) < ((i - home) & mask)) {
            gc->index[hole] = gc->index[i];
            hole = i;
        }
    }
    gc->index[hole] = (struct WindGcIndexEntry){0};
    --gc->index_used;
}

static struct WindGcPage *page_new(unsigned cls) {
    size_t bytes = page_bytes(cls);
    void *mem = NULL;
#ifdef _WIN32
    mem = _aligned_malloc(bytes, PAGE_BYTES);
#else
    if (posix_memalign(&mem, PAGE_BYTES, bytes)) return NULL;
#endif
    if (!mem) return NULL;
    struct WindGcPage *p = (struct WindGcPage *)((unsigned char *)mem + PAGE_BYTES);
    *p = (struct WindGcPage){.data = mem, .cls = cls, .shift = cls + 4,
                            .slots = PAGE_BYTES >> (cls + 4)};
    ASAN_POISON_MEMORY_REGION(mem, PAGE_BYTES);
#if WIND_MEMCHECK
    wind_mc_metrics.pages += bytes;
#endif
    return p;
}

static void page_free(struct WindGcPage *p) {
    unsigned char *data = p->data;
#if WIND_MEMCHECK
    wind_mc_metrics.pages -= page_bytes(p->cls);
#endif
    ASAN_UNPOISON_MEMORY_REGION(data, PAGE_BYTES);
#ifdef _WIN32
    _aligned_free(data);
#else
    free(data);
#endif
}

static struct WindGcPage *available_page(WindGc *gc, unsigned cls) {
    struct WindGcPage *p = gc->available[cls];
    if (!p) {
        if (!grow_index(gc)) return NULL;
        p = gc->empty_pages[cls];
        if (p) gc->empty_pages[cls] = NULL;
        else p = page_new(cls);
        if (!p) return NULL;
        p->next = gc->pages;
        gc->pages = p;
        p->available_next = NULL;
        gc->available[cls] = p;
        index_put(gc, page_key(p->data), p);
    }
    return p;
}

static struct WindGcBlock *allocate_slot(struct WindGcPage *p, size_t size) {
    for (unsigned w = p->first_free_word; w < page_words(p); ++w) {
        uint64_t free_bits = ~p->allocated[w] & valid_bits(p, w);
        if (!free_bits) continue;
        unsigned bit = first_bit(free_bits), i = w * 64 + bit;
        uint64_t mask = UINT64_C(1) << bit;
        p->allocated[w] |= mask;
        p->first_free_word = w + (free_bits == mask);
        ++p->live;
        struct WindGcBlock *block = &p->meta[i];
        block->data = p->data + ((size_t)i << p->shift);
        ASAN_UNPOISON_MEMORY_REGION(block->data, size);
        return block;
    }
    abort(); /* a page on the available list must contain a free slot */
}

static void free_large(struct WindGcLarge *large) {
#if WIND_MEMCHECK
    wind_mc_metrics.large_headers -= sizeof *large;
    wind_mc_metrics.large_payload -= large->meta.size_and_mark >> 1;
#endif
    free(large);
}

void *wind_gc_alloc(WindGc *gc, size_t size) {
    return wind_gc_alloc_traced(gc, size, NULL);
}

static struct WindGcBlock *alloc_block(WindGc *gc, size_t size, WindGcTrace trace) {
    if (!size || size > SIZE_MAX / 2 || size > SIZE_MAX - sizeof(struct WindGcLarge) ||
        size > SIZE_MAX - gc->bytes) return NULL;
    struct WindGcBlock *block;
    if (size <= 512) {
        unsigned cls = size_class(size);
        struct WindGcPage *p = available_page(gc, cls);
        if (!p) return NULL;
        block = allocate_slot(p, size);
        if (p->live == p->slots) gc->available[cls] = p->available_next;
    } else {
        if (!grow_index(gc)) return NULL;
        struct WindGcLarge *large = malloc(sizeof *large + size);
        if (!large) return NULL;
        large->next = gc->head;
        gc->head = large;
        block = &large->meta;
        block->data = large + 1;
        index_put(gc, (uintptr_t)block->data, block);
#if WIND_MEMCHECK
        wind_mc_metrics.large_headers += sizeof *large;
        wind_mc_metrics.large_payload += size;
#endif
    }
    block->trace = trace;
    block->size_and_mark = size << 1;
    block->pending_next = NULL;
    ++gc->count;
    gc->bytes += size;
    return block;
}

#ifdef WIND_THREADS
#include "hosted_sync.h"
static WindLock pages_lock = WIND_LOCK_INIT;
#if WIND_MEMCHECK
void wind_gc_temporary(size_t amount, int added) {
    wind_lock(&pages_lock);
    if (added) {
        wind_mc_metrics.temporary += amount;
        wind_mc_reserved();
    } else wind_mc_metrics.temporary -= amount;
    wind_unlock(&pages_lock);
}
#endif

void wind_gc_local_release(WindGc *gc, WindGcLocal *local) {
    wind_lock(&pages_lock);
    for (unsigned i = 0; i < 6; i++) {
        struct WindGcPage *page = local->pages[i];
        if (page) {
            page->available_next = gc->available[i];
            gc->available[i] = page;
        }
    }
    gc->count += local->count;
    gc->bytes += local->bytes;
    *local = (WindGcLocal){0};
    wind_unlock(&pages_lock);
}

void *wind_gc_local_alloc(WindGc *gc, WindGcLocal *local, size_t size, WindGcTrace trace) {
#if !WIND_MEMCHECK && !defined(WIND_GC_PROFILE)
    if (size && size <= 512) {
        unsigned cls = size_class(size);
        struct WindGcPage *page = local->pages[cls];
        if (!page) {
            wind_lock(&pages_lock);
            page = available_page(gc, cls);
            if (page) gc->available[cls] = page->available_next;
            wind_unlock(&pages_lock);
            if (!page) return NULL;
            local->pages[cls] = page;
        }
        struct WindGcBlock *block = allocate_slot(page, size);
        if (page->live == page->slots) local->pages[cls] = NULL;
        block->trace = trace;
        block->size_and_mark = size << 1;
        block->pending_next = NULL;
        local->count++;
        local->bytes += size;
        return block->data;
    }
#else
    (void)local;
#endif
    wind_lock(&pages_lock);
    void *result = wind_gc_alloc_traced(gc, size, trace);
    wind_unlock(&pages_lock);
    return result;
}
#endif

void *wind_gc_alloc_traced(WindGc *gc, size_t size, WindGcTrace trace) {
#ifdef WIND_GC_PROFILE
    if (!profile.allocations) atexit(print_profile);
    bool sample = (profile.allocations++ % 64) == 0;
    uint64_t start = sample ? wind_monotonic_ns() : WIND_CLOCK_UNAVAILABLE;
#endif
    struct WindGcBlock *block = alloc_block(gc, size, trace);
    void *data = block ? block->data : NULL;
#if WIND_MEMCHECK
    if (data) {
        ++wind_mc_metrics.allocations;
        wind_mc_metrics.current += size;
        if (wind_mc_metrics.current > wind_mc_metrics.peak) wind_mc_metrics.peak = wind_mc_metrics.current;
        wind_mc_reserved();
#if WIND_MEMCHECK >= 3
        block->site = wind_mc_site;
#endif
    } else ++wind_mc_metrics.failed;
#endif
#ifdef WIND_GC_PROFILE
    if (data && gc->bytes > profile.peak_payload_bytes) profile.peak_payload_bytes = gc->bytes;
    if (sample) {
        profile.alloc_ns = wind_sum_ns(profile.alloc_ns, wind_elapsed_ns(start, wind_monotonic_ns()));
        profile.allocation_samples++;
    }
#endif
    return data;
}

typedef struct {
    WindGc *gc;
    struct WindGcBlock *pending;
    struct WindGcPage *cached_page;
    uintptr_t cached_key;
#if WIND_MEMCHECK >= 3
    struct WindGcBlock *parent;
    const char *root;
    int snapshot;
#endif
} MarkState;

static void mark(void *context, const void *ref) {
    MarkState *state = context;
    if (!ref || !state->gc->capacity) return;
    uintptr_t addr = (uintptr_t)ref;
    if (addr & (_Alignof(max_align_t) - 1)) return;
    uintptr_t key = page_key(ref);
    struct WindGcPage *p = key == state->cached_key ? state->cached_page :
        index_find(state->gc, key);
    struct WindGcBlock *block;
    if (p) {
        state->cached_key = key;
        state->cached_page = p;
        size_t offset = addr - (uintptr_t)p->data;
        if (offset >= PAGE_BYTES || (offset & (((size_t)1 << p->shift) - 1))) return;
        unsigned i = (unsigned)(offset >> p->shift), w = i / 64;
        uint64_t mask = UINT64_C(1) << (i % 64);
        if (!(p->allocated[w] & mask) || (p->marked[w] & mask)) return;
        p->marked[w] |= mask;
        block = &p->meta[i];
    } else {
        block = index_find(state->gc, addr);
        if (!block || (block->size_and_mark & 1)) return;
        block->size_and_mark |= 1;
    }
#if WIND_MEMCHECK >= 3
    if (state->snapshot) {
        block->parent = state->parent;
        block->root = state->parent ? state->parent->root : state->root;
    }
#endif
    if (block->trace) {
        block->pending_next = state->pending;
        state->pending = block;
    }
}

static void finish_mark(MarkState *state) {
    while (state->pending) {
        struct WindGcBlock *block = state->pending;
        state->pending = block->pending_next;
        block->pending_next = NULL;
#if WIND_MEMCHECK >= 3
        state->parent = block;
#endif
        block->trace(block->data, mark, state);
    }
}

static void account_dead(WindGc *gc, const struct WindGcBlock *block) {
    size_t size = block->size_and_mark >> 1;
    gc->bytes -= size;
#if WIND_MEMCHECK
    wind_mc_metrics.current -= size;
    ++wind_mc_metrics.sweep;
#endif
}

static size_t sweep_pages(WindGc *gc) {
    size_t released = 0;
    memset(gc->available, 0, sizeof gc->available);
    struct WindGcPage **link = &gc->pages;
    while (*link) {
        struct WindGcPage *p = *link;
        p->first_free_word = 0;
        for (unsigned w = 0; w < page_words(p); ++w) {
            uint64_t dead = p->allocated[w] & ~p->marked[w];
            p->allocated[w] &= p->marked[w];
            p->marked[w] = 0;
            while (dead) {
                unsigned bit = first_bit(dead), i = w * 64 + bit;
                dead &= dead - 1;
                account_dead(gc, &p->meta[i]);
                ASAN_POISON_MEMORY_REGION(p->data + ((size_t)i << p->shift), (size_t)1 << p->shift);
                --p->live;
                ++released;
            }
        }
        if (!p->live) {
            *link = p->next;
            index_remove(gc, page_key(p->data));
            if (gc->empty_pages[p->cls]) page_free(p);
            else gc->empty_pages[p->cls] = p;
        } else {
            if (p->live < p->slots) {
                p->available_next = gc->available[p->cls];
                gc->available[p->cls] = p;
            }
            link = &p->next;
        }
    }
    return released;
}

static size_t sweep_large(WindGc *gc) {
    size_t released = 0;
    struct WindGcLarge **link = &gc->head;
    while (*link) {
        struct WindGcLarge *large = *link;
        struct WindGcBlock *b = &large->meta;
        if (b->size_and_mark & 1) {
            b->size_and_mark &= ~(size_t)1;
            link = &large->next;
        } else {
            *link = large->next;
            index_remove(gc, (uintptr_t)b->data);
            account_dead(gc, b);
            free_large(large);
            ++released;
        }
    }
    return released;
}

static size_t finish_collection(MarkState *state, uint64_t start) {
    finish_mark(state);

#ifdef WIND_GC_PROFILE
    uint64_t start_sweep = wind_monotonic_ns();
    profile.mark_ns = wind_sum_ns(profile.mark_ns, wind_elapsed_ns(start, start_sweep));
#else
    (void)start;
#endif
    size_t released = sweep_pages(state->gc) + sweep_large(state->gc);
    state->gc->count -= released;
    /* Оставляем только небольшую таблицу для следующей короткой серии. */
    if (!state->gc->count && state->gc->capacity > 256) {
        free(state->gc->index);
        state->gc->index = NULL;
        state->gc->capacity = 0;
        /* Последняя кэшированная страница может удерживать свободный хвост кучи. */
        for (unsigned cls = 0; cls < CLASS_COUNT; ++cls) {
            if (!state->gc->empty_pages[cls]) continue;
            page_free(state->gc->empty_pages[cls]);
            state->gc->empty_pages[cls] = NULL;
        }
#if WIND_MEMCHECK
        wind_mc_metrics.index = 0;
#endif
    }
#ifdef WIND_GC_PROFILE
    uint64_t end = wind_monotonic_ns(), elapsed = wind_elapsed_ns(start, end);
    profile.sweep_ns = wind_sum_ns(profile.sweep_ns, wind_elapsed_ns(start_sweep, end));
    if (elapsed > profile.max_pause_ns) profile.max_pause_ns = elapsed;
    profile.collections++;
    profile.released += released;
#endif
    return released;
}

#if WIND_MEMCHECK
static void record_collection(uint64_t start) {
    uint64_t elapsed = wind_elapsed_ns(start, wind_monotonic_ns());
    ++wind_mc_metrics.collections;
    wind_mc_metrics.collection_ns = wind_sum_ns(wind_mc_metrics.collection_ns, elapsed);
    if (elapsed > wind_mc_metrics.max_pause_ns) wind_mc_metrics.max_pause_ns = elapsed;
}
#endif

size_t wind_gc_collect(WindGc *gc, const void *const *roots, size_t count) {
    uint64_t start = 0;
#ifdef WIND_GC_PROFILE
    start = wind_monotonic_ns();
#endif
    MarkState state = {.gc = gc};
#if WIND_MEMCHECK
    uint64_t mc_start = wind_monotonic_ns();
#endif
    for (size_t i = 0; i < count; i++)
        mark(&state, roots[i]);
    size_t released = finish_collection(&state, start);
#if WIND_MEMCHECK
    record_collection(mc_start);
#endif
    return released;
}

size_t wind_gc_collect_with(WindGc *gc, const void *data, WindGcTrace trace_roots) {
    uint64_t start = 0;
#ifdef WIND_GC_PROFILE
    start = wind_monotonic_ns();
#endif
#if WIND_MEMCHECK
    uint64_t mc_start = wind_monotonic_ns();
#endif
    MarkState state = {.gc = gc};
    trace_roots(data, mark, &state);
    size_t released = finish_collection(&state, start);
#if WIND_MEMCHECK
    record_collection(mc_start);
#endif
    return released;
}

#if WIND_MEMCHECK >= 2
static void snapshot_block(WindMcMetrics *m, struct WindGcBlock *block, bool marked) {
    size_t bytes = block->size_and_mark >> 1;
    if (marked) {
        ++m->live;
        m->live_bytes += bytes;
#if WIND_MEMCHECK >= 3
        if (wind_mc_path_available(1)) {
            const WindMcSite *path[16];
            size_t n = 0;
            struct WindGcBlock *parent = block;
            for (; parent && n < sizeof path / sizeof *path; parent = parent->parent) path[n++] = parent->site;
            wind_mc_path(bytes, path, n, block->root ? block->root : "unknown root", parent != NULL, 1);
        }
#endif
    } else {
        ++m->garbage;
        m->garbage_bytes += bytes;
#if WIND_MEMCHECK >= 3
        wind_mc_path(bytes, &block->site, 1, NULL, 0, 0);
#endif
    }
}
#endif

#if WIND_MEMCHECK
void wind_gc_memcheck_snapshot(WindGc *gc, WindGcTrace trace_roots) {
    WindMcMetrics *m = &wind_mc_metrics;
    m->snapshot = 1;
    m->snapshot_current = gc->bytes;
    m->snapshot_pages = m->pages;
    m->snapshot_index = m->index;
    m->snapshot_headers = m->large_headers;
    m->snapshot_large_payload = m->large_payload;
    m->snapshot_temporary = m->temporary;
#if WIND_MEMCHECK >= 2
    MarkState s = {.gc = gc};
#if WIND_MEMCHECK >= 3
    s.snapshot = 1;
#endif
    trace_roots(NULL, mark, &s);
    finish_mark(&s);
    for (struct WindGcPage *p = gc->pages; p; p = p->next) {
        for (unsigned w = 0; w < page_words(p); ++w) {
            uint64_t bits = p->allocated[w];
            while (bits) {
                unsigned bit = first_bit(bits);
                bits &= bits - 1;
                snapshot_block(m, &p->meta[w * 64 + bit], (p->marked[w] >> bit) & 1);
            }
            p->marked[w] = 0;
        }
    }
    for (struct WindGcLarge *large = gc->head; large; large = large->next) {
        snapshot_block(m, &large->meta, large->meta.size_and_mark & 1);
        large->meta.size_and_mark &= ~(size_t)1;
    }
#else
    (void)trace_roots;
#endif
}
#endif

#if WIND_MEMCHECK >= 3
void wind_gc_memcheck_root(WindGcVisit visit, void *ctx, const char *root) {
    if (visit == mark && ((MarkState *)ctx)->snapshot) ((MarkState *)ctx)->root = root;
}
#endif

void wind_gc_destroy(WindGc *gc) {
#ifdef WIND_GC_PROFILE
    uint64_t start = wind_monotonic_ns();
#endif
#if WIND_MEMCHECK
    wind_mc_metrics.current -= gc->bytes;
    wind_mc_metrics.destroy += gc->count;
#endif
    while (gc->head) {
        struct WindGcLarge *large = gc->head;
        gc->head = large->next;
        free_large(large);
    }
    while (gc->pages) {
        struct WindGcPage *p = gc->pages;
        gc->pages = p->next;
        page_free(p);
    }
    for (unsigned i = 0; i < CLASS_COUNT; ++i)
        if (gc->empty_pages[i]) page_free(gc->empty_pages[i]);
    free(gc->index);
#if WIND_MEMCHECK
    wind_mc_metrics.index = 0;
#endif
    *gc = (WindGc){0};
#ifdef WIND_GC_PROFILE
    profile.destroy_ns = wind_sum_ns(profile.destroy_ns, wind_elapsed_ns(start, wind_monotonic_ns()));
#endif
}
