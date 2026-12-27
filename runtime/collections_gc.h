// SPDX-License-Identifier: GPL-3.0-only
// Дополнительное разрешение: LICENSES/Wind-Output-and-Runtime-Exception.txt.

#ifndef WIND_COLLECTIONS_GC_H
#define WIND_COLLECTIONS_GC_H

#include <stddef.h>
#include <stdint.h>
#ifndef WIND_USE_BOEHM
#include "gc.h"
#endif

typedef enum { WL_VALUES, WL_STRINGS, WL_LISTS, WL_STRUCTS, WL_REFERENCES } WindListStorage;
typedef struct {
    void *data;
    int len, cap, esz, iterators;
    WindListStorage storage;
#ifndef WIND_USE_BOEHM
    void (*trace_elements)(const volatile void *, size_t, WindGcVisit, void *);
#endif
} _wl;
typedef struct _wde { struct _wde *next; uint64_t key, val; } _wde;
typedef struct { _wde **b, **index; size_t capacity; int count, ks, vs, iterators; } _wd;

_wl *_wl_new(int esz, WindListStorage storage);
void _wl_init_literal(_wl *l, const void *values, int count);
void _wl_push_value(_wl *l, const void *value);
void _wl_set_value(_wl *l, int i, const void *value);
void *_wl_at(_wl *l, int i);
void _wl_push_list(_wl *l, _wl *v);
_wl *_wl_get_list(_wl *l, int i);
void _wl_set_list(_wl *l, int i, _wl *v);
void _wl_push_ref(_wl *l, void *v);
void *_wl_get_ref(_wl *l, int i);
void _wl_set_ref(_wl *l, int i, void *v);
void _wl_push_int(_wl *l, int v);
void _wl_push_frac(_wl *l, double v);
void _wl_push_str(_wl *l, char *v);
int _wl_get_int(_wl *l, int i);
double _wl_get_frac(_wl *l, int i);
char *_wl_get_str(_wl *l, int i);
void _wl_set_int(_wl *l, int i, int v);
void _wl_set_frac(_wl *l, int i, double v);
void _wl_set_str(_wl *l, int i, char *v);
int _wl_len(const _wl *l);
void _wl_pop(_wl *l);

_wd *_wd_clone(const _wd *source);
_wd *_wd_new(int string_keys, int string_values);
uint64_t _wd_packf(double value);
double _wd_unpackf(uint64_t value);
void _wd_set(_wd *d, uint64_t key, uint64_t value);
uint64_t _wd_get(_wd *d, uint64_t key);
int _wd_has(_wd *d, uint64_t key);
int _wd_len(const _wd *d);
_wde *_wd_next(const _wd *d, int *bucket, _wde *prev);
#ifndef WIND_USE_BOEHM
void _wl_trace_slots(const volatile void *slot, size_t count, WindGcVisit visit, void *context);
void _wd_trace_slots(const volatile void *slot, size_t count, WindGcVisit visit, void *context);
#endif
char *wstr_dup(const char *s);

#endif
