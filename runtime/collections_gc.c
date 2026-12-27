// SPDX-License-Identifier: GPL-3.0-only
// Дополнительное разрешение: LICENSES/Wind-Output-and-Runtime-Exception.txt.

#include "collections_gc.h"
#include "hosted_alloc.h"

#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static void check_structure(int iterators) {
    if (!iterators) return;
    fputs("Wind: cannot structurally modify a collection during iteration\n", stderr);
    exit(EXIT_FAILURE);
}

#ifndef WIND_USE_BOEHM
static void trace_list(const void *data, WindGcVisit visit, void *context) {
    const _wl *l = data;
    visit(context, l->data);
    if (l->storage == WL_STRINGS) wind_str_trace_slots(l->data, (size_t)l->len, visit, context);
    if (l->storage == WL_LISTS) _wl_trace_slots(l->data, (size_t)l->len, visit, context);
    if (l->storage == WL_REFERENCES) {
        void *const *items = l->data;
        for (int i = 0; i < l->len; i++) visit(context, items[i]);
    }
    if (l->trace_elements && l->len) l->trace_elements(l->data, (size_t)l->len, visit, context);
}

void _wl_trace_slots(const volatile void *slot, size_t count, WindGcVisit visit, void *context) {
    _wl *const volatile *lists = slot;
    for (size_t i = 0; i < count; i++) visit(context, lists[i]);
}
#endif

_wl *_wl_new(int esz, WindListStorage storage) {
    _wl *l = wind_str_alloc_traced(sizeof *l, trace_list);
    *l = (_wl){.esz = esz, .storage = storage};
    return l;
}

static void grow_list(_wl *l) {
    if (l->len < l->cap) return;
    if (l->cap > INT_MAX / 2 || (size_t)l->esz > SIZE_MAX / (size_t)(l->cap ? l->cap * 2 : 4)) {
        fputs("Wind: list is too large\n", stderr);
        exit(EXIT_FAILURE);
    }
    int cap = l->cap ? l->cap * 2 : 4;
    void *data = wind_str_alloc((size_t)cap * l->esz);
    if (l->len) memcpy(data, l->data, (size_t)l->len * l->esz);
    l->data = data;
    l->cap = cap;
}

/* Called only for a newly created list of scalar/string literals. Use the
   same capacity as repeated pushes, but allocate and copy just once. */
void _wl_init_literal(_wl *l, const void *values, int count) {
    if (!l || l->len || l->cap || l->data || l->esz <= 0 || count <= 0 || !values ||
        (l->storage != WL_VALUES && l->storage != WL_STRINGS))
        _wt_fatal("invalid list literal initialization");
    check_structure(l->iterators);
    int cap = 4;
    while (cap < count) {
        if (cap > INT_MAX / 2) _wt_fatal("Wind: list is too large");
        cap *= 2;
    }
    if ((size_t)l->esz > SIZE_MAX / (size_t)cap) _wt_fatal("Wind: list is too large");
    void *data = wind_str_alloc((size_t)cap * (size_t)l->esz);
    memcpy(data, values, (size_t)count * (size_t)l->esz);
    l->data = data;
    l->cap = cap;
    l->len = count;
}

static void check_index(const _wl *l, int i) {
    if (i >= 0 && i < l->len) return;
    fprintf(stderr, "list index %d out of range (len=%d)\n", i, l->len);
    exit(EXIT_FAILURE);
}

void *_wl_at(_wl *l, int i) {
    check_index(l, i);
    return (unsigned char *)l->data + (size_t)i * l->esz;
}

void _wl_push_value(_wl *l, const void *value) {
    check_structure(l->iterators);
    grow_list(l);
    memcpy((unsigned char *)l->data + (size_t)l->len * l->esz, value, (size_t)l->esz);
    l->len++;
}

void _wl_set_value(_wl *l, int i, const void *value) {
    memcpy(_wl_at(l, i), value, (size_t)l->esz);
}

#define LIST_ACCESSORS(suffix, type) \
    void _wl_push_##suffix(_wl *l, type v) { \
        check_structure(l->iterators); \
        grow_list(l); \
        ((type *)l->data)[l->len++] = v; \
    } \
    type _wl_get_##suffix(_wl *l, int i) { \
        check_index(l, i); \
        return ((type *)l->data)[i]; \
    } \
    void _wl_set_##suffix(_wl *l, int i, type v) { \
        check_index(l, i); \
        ((type *)l->data)[i] = v; \
    }

LIST_ACCESSORS(int, int)
LIST_ACCESSORS(frac, double)
LIST_ACCESSORS(str, char *)
LIST_ACCESSORS(list, _wl *)
LIST_ACCESSORS(ref, void *)

int _wl_len(const _wl *l) { return l->len; }
void _wl_pop(_wl *l) {
    if (l->len) {
        check_structure(l->iterators);
        l->len--;
        if (l->storage == WL_LISTS) ((_wl **)l->data)[l->len] = NULL;
        if (l->storage == WL_REFERENCES) ((void **)l->data)[l->len] = NULL;
        if (l->storage == WL_STRINGS) ((char **)l->data)[l->len] = NULL;
        if (l->storage == WL_STRUCTS) memset((unsigned char *)l->data + (size_t)l->len * l->esz, 0, (size_t)l->esz);
    }
}

/* Цепочки задают прежний порядок обхода независимо от ёмкости индекса. */
enum { DICT_ORDER_BUCKETS = 16 };

#ifndef WIND_USE_BOEHM
static void trace_dict(const void *data, WindGcVisit visit, void *context) {
    const _wd *d = data;
    visit(context, d->b);
    visit(context, d->index);
    for (int i = 0; i < DICT_ORDER_BUCKETS; i++)
        for (_wde *e = d->b[i]; e; e = e->next) {
            visit(context, e);
            if (d->ks) visit(context, (void *)(uintptr_t)e->key);
            if (d->vs) visit(context, (void *)(uintptr_t)e->val);
        }
}

void _wd_trace_slots(const volatile void *slot, size_t count, WindGcVisit visit, void *context) {
    _wd *const volatile *dicts = slot;
    for (size_t i = 0; i < count; i++) visit(context, dicts[i]);
}
#endif

_wd *_wd_new(int string_keys, int string_values) {
    _wd *d = wind_str_alloc_traced(sizeof *d, trace_dict);
    *d = (_wd){.ks = string_keys, .vs = string_values};
    d->b = wind_str_alloc(DICT_ORDER_BUCKETS * sizeof *d->b);
    for (int i = 0; i < DICT_ORDER_BUCKETS; i++) d->b[i] = NULL;
    return d;
}

uint64_t _wd_packf(double value) {
    uint64_t bits;
    memcpy(&bits, &value, sizeof bits);
    return bits;
}

double _wd_unpackf(uint64_t bits) {
    double value;
    memcpy(&value, &bits, sizeof value);
    return value;
}

static uint64_t dict_hash(const _wd *d, uint64_t key) {
    if (!d->ks) return key * 1099511628211ULL + 1234567ULL;
    uint64_t h = 1469598103934665603ULL;
    for (const unsigned char *s = (const unsigned char *)(uintptr_t)key; *s; s++)
        h = (h ^ *s) * 1099511628211ULL;
    return h;
}

static int dict_equal(const _wd *d, uint64_t key, uint64_t old) {
    return key == old || (d->ks && !strcmp((const char *)(uintptr_t)key, (const char *)(uintptr_t)old));
}

static size_t dict_home(uint64_t hash, size_t capacity) {
    hash ^= hash >> 33;
    hash *= UINT64_C(0xff51afd7ed558ccd);
    hash ^= hash >> 33;
    return (size_t)hash & (capacity - 1);
}

static _wde **index_slot(const _wd *d, uint64_t key, uint64_t hash) {
    size_t i = dict_home(hash, d->capacity), mask = d->capacity - 1;
    while (d->index[i] && !dict_equal(d, key, d->index[i]->key)) i = (i + 1) & mask;
    return &d->index[i];
}

static _wde *find_entry(const _wd *d, uint64_t key, uint64_t hash) {
    if (d->index) return *index_slot(d, key, hash);
    for (_wde *e = d->b[hash % DICT_ORDER_BUCKETS]; e; e = e->next)
        if (dict_equal(d, key, e->key)) return e;
    return NULL;
}

static void grow_dict_index(_wd *d) {
    if (d->capacity > SIZE_MAX / 2 / sizeof *d->index) _wt_fatal("dictionary index is too large");
    size_t capacity = d->capacity ? d->capacity * 2 : 32;
    _wde **index = wind_str_alloc(capacity * sizeof *index);
    for (size_t i = 0; i < capacity; ++i) index[i] = NULL;
    d->index = index;
    d->capacity = capacity;
    for (int i = 0; i < DICT_ORDER_BUCKETS; i++)
        for (_wde *e = d->b[i]; e; e = e->next) {
            size_t slot = dict_home(dict_hash(d, e->key), capacity);
            while (index[slot]) slot = (slot + 1) & (capacity - 1);
            index[slot] = e;
        }
}

_wd *_wd_clone(const _wd *source) {
    _wd *copy = _wd_new(source->ks, source->vs);
    for (int i = 0; i < DICT_ORDER_BUCKETS; ++i) {
        _wde **next = &copy->b[i];
        for (const _wde *entry = source->b[i]; entry; entry = entry->next) {
            _wde *item = wind_str_alloc(sizeof *item);
            *item = (_wde){.key = entry->key, .val = entry->val};
            *next = item;
            next = &item->next;
        }
    }
    copy->count = source->count;
    if (source->index) {
        copy->capacity = source->capacity / 2;
        grow_dict_index(copy);
    }
    return copy;
}

void _wd_set(_wd *d, uint64_t key, uint64_t value) {
    uint64_t hash = dict_hash(d, key);
    _wde **slot = d->index ? index_slot(d, key, hash) : NULL;
    _wde *entry = slot ? *slot : find_entry(d, key, hash);
    if (entry) {
        entry->val = value;
        return;
    }
    check_structure(d->iterators);
    if (d->count == INT_MAX) _wt_fatal("dictionary has too many entries");
    size_t limit = d->capacity ? d->capacity - d->capacity / 4 : DICT_ORDER_BUCKETS;
    if ((size_t)d->count == limit) {
        grow_dict_index(d);
        slot = index_slot(d, key, hash);
    }
    _wde *item = wind_str_alloc(sizeof *item);
    size_t bucket = hash % DICT_ORDER_BUCKETS;
    *item = (_wde){.next = d->b[bucket], .key = key, .val = value};
    d->b[bucket] = item;
    if (slot) *slot = item;
    d->count++;
}

uint64_t _wd_get(_wd *d, uint64_t key) {
    _wde *entry = find_entry(d, key, dict_hash(d, key));
    if (entry) return entry->val;
    fputs("dict: key not found\n", stderr);
    exit(EXIT_FAILURE);
}

int _wd_has(_wd *d, uint64_t key) { return find_entry(d, key, dict_hash(d, key)) != NULL; }
int _wd_len(const _wd *d) { return d->count; }

_wde *_wd_next(const _wd *d, int *bucket, _wde *prev) {
    _wde *entry = prev ? prev->next : NULL;
    while (!entry && *bucket < DICT_ORDER_BUCKETS) entry = d->b[(*bucket)++];
    return entry;
}

char *wstr_dup(const char *s) {
    size_t size = strlen(s) + 1;
    char *copy = wind_str_alloc(size);
    memcpy(copy, s, size);
    return copy;
}
