// SPDX-License-Identifier: GPL-3.0-only
// Дополнительное разрешение: LICENSES/Wind-Output-and-Runtime-Exception.txt.

#ifndef WIND_HOSTED_CONTROL_H
#define WIND_HOSTED_CONTROL_H

#include <setjmp.h>

typedef struct { int index; } _wt_frame;
extern jmp_buf _wt_jb[32];
extern int _wt_depth;
extern const char *_wt_msg;
extern _Thread_local int _wind_cb_floor;

_wt_frame _wt_enter(void);
void _wt_leave(_wt_frame *frame);
_Noreturn void _wt_throw(const char *message);

typedef struct _wind_iteration {
    struct _wind_iteration *prev;
    int *count;
} _wind_iteration;

void _wind_iter_enter(_wind_iteration *guard, int *count);
void _wind_iter_leave(_wind_iteration *guard);
void _wind_iter_clear(void);

#endif
