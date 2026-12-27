// SPDX-License-Identifier: GPL-3.0-only
// Дополнительное разрешение: LICENSES/Wind-Output-and-Runtime-Exception.txt.
#ifndef WIND_HOSTED_THREAD_H
#define WIND_HOSTED_THREAD_H

#include "hosted_control.h"
#include <stdbool.h>
#include <stddef.h>

typedef struct WindTask WindTask;
typedef struct WindSnapshot WindSnapshot;
typedef void *(*WindClone)(const void *);
typedef void (*WindEdges)(WindSnapshot *, void *);
void *wind_snapshot_edge(WindSnapshot *state, const void *source, WindClone clone, WindEdges edges);
void wind_snapshot_inline(void *source, WindEdges edges);
void *wind_snapshot(const void *source, WindClone clone, WindEdges edges);
void *wind_clone_list(const void *source);
void *wind_clone_dict(const void *source);
typedef void (*WindTaskBody)(void *packet);

void wind_threads_init(void);
void wind_native_begin(int serialized);
void wind_native_end(int serialized);
int wind_native_callback_enter(void);
void wind_native_callback_leave(int parked);
#define WIND_NATIVE_VALUE(serialized, call) ({ wind_native_begin(serialized); \
    __auto_type wind_native_result = (call); wind_native_end(serialized); wind_native_result; })
#define WIND_NATIVE_VOID(serialized, call) ({ wind_native_begin(serialized); \
    (call); wind_native_end(serialized); })
WindTask *wind_task_start(WindTaskBody body, void *packet);
WindTask *wind_task_start_with_dispose(WindTaskBody body, void *packet, void (*dispose)(void *));
void *wind_task_join(WindTask *task);
void wind_task_cleanup(void *task);
void wind_task_stop(WindTask *task);
int wind_task_finished(const WindTask *task);
int wind_thread_stop_requested(void);
void wind_thread_check_stop(void);
void wind_thread_sleep_ms(unsigned milliseconds);
void wind_native_io(void (*work)(void *), void (*dispose)(void *), void *data);
#ifdef _WIN32
void wind_thread_begin_io(void);
void wind_thread_end_io(void);
#else
int wind_thread_poll(int fd, short events, int timeout);
#endif
int wind_thread_id(void);
typedef union {
    int i;
    uint32_t u;
    uint8_t byte;
    double d;
    void *p;
    char *s;
    uint64_t bits;
} WindValue;
typedef struct { void *mutex; volatile void *value; size_t size; } WindGuard;
void *wind_value_mutex(WindValue value, bool reference);
int wind_value_recover(void *mutex, WindValue value);
typedef void (*WindResourceDrop)(uint64_t);
void *wind_resource_channel(int capacity, WindResourceDrop drop);
void wind_resource_drain(void);
void wind_resource_shutdown(void *context);
#ifndef WIND_USE_BOEHM
void wind_resource_sweep(const WindGc *gc);
#endif
void *wind_value_channel(int capacity, bool reference);
void wind_value_send(void *channel, WindValue value);
int wind_value_try_send(void *channel, WindValue value);
WindValue wind_value_recv(void *channel);
int wind_value_try_recv(void *channel, volatile void *destination, size_t size);
void *wind_value_atomic(WindValue value);
WindValue wind_value_load(void *cell);
void wind_value_store(void *cell, WindValue value);
WindValue wind_value_exchange(void *cell, WindValue value);
int wind_value_compare_exchange(void *cell, WindValue expected, WindValue replacement);
void *wind_mutex_new(int value);
void wind_mutex_enter(WindGuard *guard);
void wind_mutex_leave(void *guard);
int wind_mutex_recover(void *mutex, int value);
void *wind_cond_new(void);
void wind_cond_wait(void *condition);
void wind_cond_notify_one(void *condition);
void wind_cond_notify_all(void *condition);
void *wind_atomic_new(int value);
int wind_atomic_load(void *value);
void wind_atomic_store(void *value, int replacement);
int wind_atomic_exchange(void *value, int replacement);
int wind_atomic_compare_exchange(void *value, int expected, int replacement);
void *wind_channel_new(int capacity);
void wind_channel_send(void *channel, int value);
int wind_channel_try_send(void *channel, int value);
int wind_channel_recv(void *channel);
void wind_channel_close(void *channel);
#ifndef WIND_USE_BOEHM
void wind_task_trace(const volatile void *slot, size_t count, WindGcVisit visit, void *ctx);
#endif
#endif
