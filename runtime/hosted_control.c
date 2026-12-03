// SPDX-License-Identifier: GPL-3.0-only
// Дополнительное разрешение: LICENSES/Wind-Output-and-Runtime-Exception.txt.

#include "hosted_control.h"
#include <stdio.h>
#include <stdlib.h>
#ifndef WIND_USE_BOEHM
#include "strings_gc.h"
static WindStrState saved_roots[32];
#endif

jmp_buf _wt_jb[32];
int _wt_depth;
const char *_wt_msg = "";
_Thread_local int _wind_cb_floor = -1;
static _Thread_local _wind_iteration *active;
static _wind_iteration *saved_iterators[32];

void _wind_iter_enter(_wind_iteration *guard, int *count) {
    *guard = (_wind_iteration){active, count};
    active = guard;
    ++*count;
}

void _wind_iter_leave(_wind_iteration *guard) {
    if (!guard->count) return;
    --*guard->count;
    active = guard->prev;
    guard->count = NULL;
}

static void unwind_iterators(_wind_iteration *saved) {
    while (active != saved) _wind_iter_leave(active);
}

void _wind_iter_clear(void) { unwind_iterators(NULL); }

_wt_frame _wt_enter(void) {
    if (_wt_depth >= 32) { fputs("try: too deep\n", stderr); exit(1); }
#ifndef WIND_USE_BOEHM
    saved_roots[_wt_depth] = wind_str_snapshot();
#endif
    saved_iterators[_wt_depth] = active;
    return (_wt_frame){_wt_depth++};
}

void _wt_leave(_wt_frame *frame) {
    if (_wt_depth == frame->index + 1) --_wt_depth;
}

_Noreturn void _wt_throw(const char *message) {
    if (_wind_cb_floor >= 0 && _wt_depth <= _wind_cb_floor) {
        fputs("Wind: exception cannot escape a C callback\n", stderr);
        exit(EXIT_FAILURE);
    }
    _wt_msg = message ? message : "";
    if (_wt_depth) {
        int index = --_wt_depth;
        unwind_iterators(saved_iterators[index]);
#ifndef WIND_USE_BOEHM
        wind_str_unwind(saved_roots[index]);
#endif
        longjmp(_wt_jb[index], 1);
    }
    fprintf(stderr, "uncaught: %s\n", _wt_msg);
    exit(1);
}
