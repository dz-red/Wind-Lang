// SPDX-License-Identifier: GPL-3.0-only
// Дополнительное разрешение: LICENSES/Wind-Output-and-Runtime-Exception.txt.

#include "hosted_control.h"
#include "hosted_alloc.h"
#include "memcheck.h"
#ifdef WIND_THREADS
#include "hosted_thread.h"
#endif
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#ifndef WIND_USE_BOEHM
#include "strings_gc.h"
static _Thread_local WindStrState saved_roots[32];
#endif

_Thread_local jmp_buf _wt_jb[32];
_Thread_local int _wt_depth;
_Thread_local const char *_wt_msg = "";
_Thread_local int _wind_cb_floor = -1;
static _Thread_local WindCleanup *active_cleanup;
static _Thread_local WindCleanup *saved_cleanup[32];
#if WIND_MEMCHECK >= 3
static _Thread_local const WindMcSite *saved_sites[32];
#endif

typedef struct WindExceptionNote {
    struct WindExceptionNote *next;
    const char *message;
} WindExceptionNote;

typedef WindFailure WindException;

static _Thread_local WindException *unwinding;
static _Thread_local WindException arrived;

int wind_unwinding(void) { return unwinding != NULL; }

#ifndef WIND_USE_BOEHM
static void trace_exception(const volatile void *data, size_t count, WindGcVisit visit, void *ctx) {
    const volatile WindException *error = data;
    (void)count;
    visit(ctx, error->message);
    visit(ctx, error->first);
}

static void trace_note(const void *data, WindGcVisit visit, void *ctx) {
    const WindExceptionNote *note = data;
    visit(ctx, note->message);
    visit(ctx, note->next);
}
#endif

void wind_cleanup_enter(WindCleanup *guard, void (*action)(void *), void *context) {
    *guard = (WindCleanup){active_cleanup, action, context};
    active_cleanup = guard;
}

void wind_cleanup_disarm(WindCleanup *guard) {
    if (!guard->action) return;
    if (active_cleanup != guard) _wt_fatal("unbalanced runtime cleanup");
    active_cleanup = guard->prev;
    guard->action = NULL;
}

void wind_cleanup_leave(WindCleanup *guard) {
    void (*action)(void *) = guard->action;
    wind_cleanup_disarm(guard);
    if (action) action(guard->context);
}

void wind_cleanup_unwind(WindCleanup *target) {
#ifdef WIND_THREADS
    if (unwinding) {
        for (WindCleanup *c = active_cleanup; c && c != target; c = c->prev) {
            if (c->action == wind_task_cleanup) {
                WindTask *task = *(WindTask *volatile *)c->context;
                if (task) wind_task_stop(task);
            }
        }
    }
#endif
    while (active_cleanup != target) {
        if (!active_cleanup) _wt_fatal("invalid cleanup checkpoint");
        wind_cleanup_leave(active_cleanup);
    }
}

static void release_iteration(void *context) { --*(int *)context; }

void _wind_iter_enter(_wind_iteration *guard, int *count) {
    if (*count == INT_MAX) _wt_fatal("too many active iterators");
    ++*count;
    wind_cleanup_enter(guard, release_iteration, count);
}

void _wind_iter_leave(_wind_iteration *guard) { wind_cleanup_leave(guard); }

_wt_frame _wt_enter(void) {
    if (_wt_depth >= 32) _wt_fatal("try: too deep");
#ifndef WIND_USE_BOEHM
    saved_roots[_wt_depth] = wind_str_snapshot();
#endif
    saved_cleanup[_wt_depth] = active_cleanup;
#if WIND_MEMCHECK >= 3
    saved_sites[_wt_depth] = wind_mc_site;
#endif
    return (_wt_frame){_wt_depth++};
}

void _wt_leave(_wt_frame *frame) {
    if (_wt_depth == frame->index + 1) --_wt_depth;
}

static _Noreturn void deliver_exception(WindException error) {
    if (_wind_cb_floor >= 0 && _wt_depth <= _wind_cb_floor) {
        _wt_fatal("exception cannot escape a C callback");
    }
    WindException *outer = unwinding;
    unwinding = &error;
#ifndef WIND_USE_BOEHM
    WindStrRoot error_root;
    wind_str_root_enter(&error_root, &error, 1, trace_exception);
#endif
    if (_wt_depth) {
        int index = _wt_depth - 1;
        wind_cleanup_unwind(saved_cleanup[index]);
#ifndef WIND_USE_BOEHM
        wind_str_unwind(saved_roots[index]);
#endif
        _wt_depth = index;
#if WIND_MEMCHECK >= 3
        wind_mc_site = saved_sites[index];
#endif
        arrived = error;
        _wt_msg = error.message;
        unwinding = outer;
        longjmp(_wt_jb[index], 1);
    }
    wind_cleanup_unwind(NULL);
    fprintf(stderr, "uncaught: %s\n", error.message);
    for (WindExceptionNote *note = error.first; note; note = note->next)
        fprintf(stderr, "suppressed: %s\n", note->message);
#if WIND_MEMCHECK
    exit(wind_str_memcheck_finish(1, "uncaught-exception"));
#elif !defined(WIND_USE_BOEHM)
    wind_str_unwind((WindStrState){0});
    wind_str_destroy();
#endif
    exit(1);
}

_Noreturn void _wt_throw(const char *message) {
    deliver_exception((WindException){.message = message ? message : ""});
}

void _wt_caught(void) {
    arrived = (WindException){0};
    _wt_msg = "";
}

static WindException invoke_defer(const volatile WindDeferAction *action) {
    _wt_frame frame = _wt_enter();
    WindException *outer = unwinding;
    if (setjmp(_wt_jb[frame.index]) == 0) {
        unwinding = NULL;
        action->invoke(action->context);
        unwinding = outer;
        _wt_leave(&frame);
        return (WindException){0};
    }
    WindException error = arrived;
    _wt_caught();
    unwinding = outer;
    return error;
}

static void append_error(WindException *pending, WindException error) {
    if (!pending->message) { *pending = error; return; }
    WindExceptionNote *note = wind_str_alloc_traced(sizeof *note, trace_note);
    *note = (WindExceptionNote){error.first, error.message};
    if (pending->last) pending->last->next = note;
    else pending->first = note;
    pending->last = error.last ? error.last : note;
}

#ifdef WIND_THREADS
void wind_task_invoke(void (*body)(void *), void *packet, WindFailure *failure) {
    _wt_frame frame = _wt_enter();
    if (setjmp(_wt_jb[frame.index]) == 0) {
        body(packet);
        _wt_leave(&frame);
    } else {
        *failure = arrived;
        _wt_caught();
    }
}

void wind_task_raise(WindFailure failure) {
    if (unwinding) append_error(unwinding, failure);
    else deliver_exception(failure);
}
#endif

void wind_defer_push(volatile WindDeferStack *stack, volatile WindDeferAction *action) {
    action->previous = stack->head;
    stack->head = action;
}

#ifndef WIND_USE_BOEHM
static void trace_action(const volatile WindDeferAction *action, WindGcVisit visit, void *ctx) {
    visit(ctx, action->allocation);
    visit(ctx, action->context);
    if (action->trace) action->trace(action->context, visit, ctx);
}

void wind_defer_trace(const volatile void *data, size_t count, WindGcVisit visit, void *ctx) {
    const volatile WindDeferStack *stack = data;
    (void)count;
    if (stack->running) trace_action(stack->running, visit, ctx);
    for (const volatile WindDeferAction *a = stack->head; a; a = a->previous) trace_action(a, visit, ctx);
}
#endif

void wind_defer_drain(void *context) {
    volatile WindDeferStack *stack = context;
    if (!stack->head) return;
    WindException local = {0};
#ifndef WIND_USE_BOEHM
    WIND_ROOT(&local, defer_error, 1, trace_exception);
#endif
    WindException *pending = unwinding ? unwinding : &local;
    while (stack->head) {
        volatile WindDeferAction *action = stack->head;
        stack->head = action->previous;
        stack->running = action;
        WindException error = invoke_defer(action);
        if (error.message) append_error(pending, error);
        stack->running = NULL;
        if (action->dispose) action->dispose(action->context);
    }
    if (local.message) deliver_exception(local);
}

_Noreturn void _wt_fatal(const char *message) {
    fprintf(stderr, "Wind: %s\n", message);
#if WIND_MEMCHECK
    wind_mc_abort(message);
#endif
    exit(EXIT_FAILURE);
}
