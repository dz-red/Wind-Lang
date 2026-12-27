// SPDX-License-Identifier: GPL-3.0-only
// Дополнительное разрешение: LICENSES/Wind-Output-and-Runtime-Exception.txt.

#ifndef WIND_HOSTED_CONTROL_H
#define WIND_HOSTED_CONTROL_H

#if defined(__MINGW32__) && defined(__x86_64__) && !defined(__USE_MINGW_SETJMP_NON_SEH)
/* Перед longjmp очистку выполняет Wind. */
#define __USE_MINGW_SETJMP_NON_SEH
#endif
#include <setjmp.h>
#include <stdint.h>
#ifndef WIND_USE_BOEHM
#include "gc.h"
#endif

typedef struct { int index; } _wt_frame;
extern _Thread_local jmp_buf _wt_jb[32];
extern _Thread_local int _wt_depth;
extern _Thread_local const char *_wt_msg;
extern _Thread_local int _wind_cb_floor;

_wt_frame _wt_enter(void);
void _wt_leave(_wt_frame *frame);
_Noreturn void _wt_throw(const char *message);
_Noreturn void _wt_fatal(const char *message);
void _wt_caught(void);
int wind_unwinding(void);

typedef struct {
    const char *message;
    struct WindExceptionNote *first, *last;
} WindFailure;
#ifdef WIND_THREADS
void wind_task_invoke(void (*body)(void *), void *packet, WindFailure *failure);
void wind_task_raise(WindFailure failure);
#endif

static inline uint64_t _wind_array_index(int64_t index, uint64_t count) {
    if (index < 0 || (uint64_t)index >= count) _wt_throw("array index out of bounds");
    return (uint64_t)index;
}

typedef struct WindCleanup {
    struct WindCleanup *prev;
    void (*action)(void *);
    void *context;
} WindCleanup;

/* Внутренние обработчики не бросают исключения. */
void wind_cleanup_enter(WindCleanup *guard, void (*action)(void *), void *context);
void wind_cleanup_disarm(WindCleanup *guard);
void wind_cleanup_leave(WindCleanup *guard);
void wind_cleanup_unwind(WindCleanup *target);

#define WIND_CLEANUP(name, fn, context) \
    WindCleanup name __attribute__((cleanup(wind_cleanup_leave))); \
    wind_cleanup_enter(&name, fn, context)

typedef struct WindDeferAction {
    volatile struct WindDeferAction *previous;
    void (*invoke)(void *);
    void (*dispose)(void *);
    void *context;
#ifndef WIND_USE_BOEHM
    WindGcTrace trace;
    void *allocation;
#endif
} WindDeferAction;

typedef struct {
    volatile WindDeferAction *volatile head;
    volatile WindDeferAction *volatile running;
} WindDeferStack;

void wind_defer_push(volatile WindDeferStack *stack, volatile WindDeferAction *action);
void wind_defer_drain(void *context);
#ifndef WIND_USE_BOEHM
void wind_defer_trace(const volatile void *data, size_t count, WindGcVisit visit, void *ctx);
#endif

typedef WindCleanup _wind_iteration;

void _wind_iter_enter(_wind_iteration *guard, int *count);
void _wind_iter_leave(_wind_iteration *guard);

#endif
