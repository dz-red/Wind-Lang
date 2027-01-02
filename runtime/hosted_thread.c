// SPDX-License-Identifier: GPL-3.0-only
// Дополнительное разрешение: LICENSES/Wind-Output-and-Runtime-Exception.txt.
#if defined(__linux__) && !defined(_GNU_SOURCE)
#define _GNU_SOURCE
#endif
#ifdef WIND_USE_BOEHM
#define GC_THREADS
#define GC_NO_THREAD_REDIRECTS
#endif
#include "hosted_thread.h"
#include "hosted_alloc.h"
#include "hosted_sync.h"
#include <stdatomic.h>
#include <string.h>
#include <stdlib.h>
#include <limits.h>
#ifdef _WIN32
#include <windows.h>
#include <process.h>
#else
#include <pthread.h>
#include <fcntl.h>
#include <poll.h>
#include <unistd.h>
#include <errno.h>
#endif

typedef struct {
    WindLock lock;
    WindCondition changed;
} WaitQueue;

struct WindTask {
#ifdef _WIN32
    HANDLE handle;
    _Atomic(HANDLE) wake;
    atomic_bool cancellable_io;
#else
    pthread_t handle;
    int wake_read;
    atomic_int wake_write;
#endif
    WindTaskBody body;
    void (*dispose)(void *);
    void *packet;
    WindFailure failure;
    atomic_bool stop, finished;
    _Atomic(WaitQueue *) waiting;
    int id;
    bool joined;
};

static WindLock native_lock = WIND_LOCK_INIT;
static _Thread_local bool native_parked;

void wind_native_begin(int serialized) {
#ifndef WIND_USE_BOEHM
    wind_str_block();
#endif
    native_parked = true;
    if (serialized) wind_lock(&native_lock);
}

void wind_native_end(int serialized) {
    if (serialized) wind_unlock(&native_lock);
    native_parked = false;
#ifndef WIND_USE_BOEHM
    wind_str_resume();
#endif
}

int wind_native_callback_enter(void) {
    int parked = native_parked;
    if (parked) wind_native_end(0);
    return parked;
}

void wind_native_callback_leave(int parked) {
    if (parked) wind_native_begin(0);
}

static _Thread_local WindTask *self;
static atomic_uint next_id = 2;

#ifndef _WIN32
static int cancellation_fd(void) {
    if (!self) return -1;
    if (self->wake_read < 0) {
        int fds[2];
#ifdef __linux__
        if (pipe2(fds, O_CLOEXEC | O_NONBLOCK)) _wt_throw("cannot create stop signal");
#else
        if (pipe(fds)) _wt_throw("cannot create stop signal");
        if (fcntl(fds[0], F_SETFD, FD_CLOEXEC) < 0 || fcntl(fds[1], F_SETFD, FD_CLOEXEC) < 0 ||
            fcntl(fds[0], F_SETFL, O_NONBLOCK) < 0 || fcntl(fds[1], F_SETFL, O_NONBLOCK) < 0) {
            close(fds[0]); close(fds[1]);
            _wt_throw("cannot configure stop signal");
        }
#endif
        self->wake_read = fds[0];
        atomic_store(&self->wake_write, fds[1]);
    }
    return self->wake_read;
}

int wind_thread_poll(int fd, short events, int timeout) {
    int signal = cancellation_fd();
    wind_thread_check_stop();
    struct pollfd waits[2] = {{.fd=fd, .events=events}, {.fd=signal, .events=POLLIN}};
    int result = WIND_BLOCKING(poll(waits, 2, timeout));
    wind_thread_check_stop();
    return result;
}
#else
void wind_thread_begin_io(void) {
    if (!self) return;
    wind_thread_check_stop();
    atomic_store(&self->cancellable_io, true);
}

void wind_thread_end_io(void) {
    if (self) atomic_store(&self->cancellable_io, false);
}
#endif

void wind_thread_sleep_ms(unsigned milliseconds) {
    wind_thread_check_stop();
#ifdef _WIN32
    if (self) {
        HANDLE signal = atomic_load(&self->wake);
        if (!signal) {
            signal = CreateEventW(NULL, TRUE, FALSE, NULL);
            if (!signal) _wt_throw("cannot create stop signal");
            atomic_store(&self->wake, signal);
            wind_thread_check_stop();
        }
        DWORD rc = WIND_BLOCKING(WaitForSingleObject(signal, milliseconds));
        if (rc == WAIT_FAILED) _wt_throw("cannot wait for stop signal");
    } else (void)WIND_BLOCKING((Sleep(milliseconds), 0));
#else
    uint64_t remaining = milliseconds;
    while (remaining > (uint64_t)INT_MAX) {
        if (wind_thread_poll(-1, 0, INT_MAX) < 0) return;
        remaining -= INT_MAX;
    }
    wind_thread_poll(-1, 0, (int)remaining);
#endif
    wind_thread_check_stop();
}

int wind_thread_id(void) { return self ? self->id : 1; }
int wind_thread_stop_requested(void) { return self && atomic_load(&self->stop); }
void wind_thread_check_stop(void) {
    if (wind_thread_stop_requested()) _wt_throw("thread stop requested");
}
int wind_task_finished(const WindTask *task) { return atomic_load(&task->finished); }
void wind_task_stop(WindTask *task) {
    if (task->joined || atomic_exchange(&task->stop, true)) return;
    WaitQueue *queue = atomic_load(&task->waiting);
    if (queue) {
        wind_lock(&queue->lock);
        wind_wake_all(&queue->changed);
        wind_unlock(&queue->lock);
    }
#ifdef _WIN32
    HANDLE wake = atomic_load(&task->wake);
    if (wake) SetEvent(wake);
    if (atomic_load(&task->cancellable_io)) CancelSynchronousIo(task->handle);
#else
    int fd = atomic_load(&task->wake_write);
    if (fd >= 0) {
        ssize_t result;
        do result = write(fd, "S", 1); while (result < 0 && errno == EINTR);
    }
#endif
}

void wind_threads_init(void) {
#ifdef WIND_USE_BOEHM
    GC_allow_register_threads();
    GC_set_finalize_on_demand(1);
#else
    wind_str_attach();
#endif
}

#ifndef WIND_USE_BOEHM
void wind_task_trace(const volatile void *slot, size_t count, WindGcVisit visit, void *ctx) {
    (void)count;
    const WindTask *task = *(WindTask *const volatile *)slot;
    if (!task) return;
    visit(ctx, task->packet);
    visit(ctx, task->failure.message);
    visit(ctx, task->failure.first);
}
#endif

static void execute(WindTask *task) {
#ifdef WIND_USE_BOEHM
    struct GC_stack_base base;
    if (GC_get_stack_base(&base) != GC_SUCCESS) _wt_fatal("cannot determine thread stack base");
    int registration = GC_register_my_thread(&base);
    if (registration != GC_SUCCESS && registration != GC_DUPLICATE)
        _wt_fatal("cannot register thread with Boehm");
#else
    wind_str_attach();
#endif
    self = task;
    wind_task_invoke(task->body, task->packet, &task->failure);
    self = NULL;
    atomic_store(&task->finished, true);
#ifdef WIND_USE_BOEHM
    if (registration == GC_SUCCESS && GC_unregister_my_thread() != GC_SUCCESS)
        _wt_fatal("cannot unregister thread with Boehm");
#else
    wind_str_detach();
#endif
}

#ifdef _WIN32
static unsigned __stdcall entry(void *data) {
    execute(data);
    return 0;
}
#else
static void *entry(void *data) {
    execute(data);
    return NULL;
}
#endif

static void release(WindTask *task) {
#ifdef _WIN32
    HANDLE wake = atomic_load(&task->wake);
    if (wake) CloseHandle(wake);
#else
    if (task->wake_read >= 0) close(task->wake_read);
    int fd = atomic_load(&task->wake_write);
    if (fd >= 0) close(fd);
#endif
#ifdef WIND_USE_BOEHM
    GC_FREE(task);
#else
    free(task);
#endif
}

WindTask *wind_task_start(WindTaskBody body, void *packet) {
    return wind_task_start_with_dispose(body, packet, NULL);
}

WindTask *wind_task_start_with_dispose(WindTaskBody body, void *packet, void (*dispose)(void *)) {
    unsigned id = atomic_load(&next_id);
    do {
        if (id > INT_MAX) _wt_throw("thread identifier space exhausted");
    } while (!atomic_compare_exchange_weak(&next_id, &id, id + 1));
#ifdef WIND_USE_BOEHM
    WindTask *task = GC_MALLOC_UNCOLLECTABLE(sizeof *task);
#else
    WindTask *task = calloc(1, sizeof *task);
#endif
    if (!task) _wt_throw("cannot allocate thread descriptor");
    task->id = (int)id;
    task->body = body;
    task->packet = packet;
    task->dispose = dispose;
    task->joined = false;
    task->failure = (WindFailure){0};
    atomic_init(&task->stop, false);
    atomic_init(&task->finished, false);
    atomic_init(&task->waiting, NULL);
#ifdef _WIN32
    atomic_init(&task->cancellable_io, false);
    atomic_init(&task->wake, NULL);
    task->handle = (HANDLE)_beginthreadex(NULL, 0, entry, task, 0, NULL);
    if (task->handle) return task;
#else
    task->wake_read = -1;
    atomic_init(&task->wake_write, -1);
    if (!pthread_create(&task->handle, NULL, entry, task)) return task;
#endif
    release(task);
    _wt_throw("cannot start thread");
}

static void wind_task_wait(WindTask *task) {
    if (task == self || task->joined) _wt_fatal("invalid thread join");
#ifndef WIND_USE_BOEHM
    wind_str_block();
#endif
#ifdef _WIN32
    DWORD result;
    do {
        result = WaitForSingleObject(task->handle, atomic_load(&task->stop) ? 25 : INFINITE);
        if (result == WAIT_TIMEOUT && atomic_load(&task->cancellable_io)) CancelSynchronousIo(task->handle);
    } while (result == WAIT_TIMEOUT);
    if (result != WAIT_OBJECT_0 || !CloseHandle(task->handle)) _wt_fatal("cannot join thread");
#else
    if (pthread_join(task->handle, NULL)) _wt_fatal("cannot join thread");
#endif
#ifndef WIND_USE_BOEHM
    wind_str_resume();
#endif
    task->joined = true;
}

void *wind_task_join(WindTask *task) {
    wind_task_wait(task);
    if (task->failure.message) wind_task_raise(task->failure);
    return task->packet;
}

void wind_task_cleanup(void *slot) {
    WindTask *volatile *owner = slot;
    WindTask *task = *owner;
    if (!task) return;
    WindFailure failure = {0};
    if (!task->joined) {
        wind_task_wait(task);
        failure = task->failure;
    }
    if (task->dispose) task->dispose(task->packet);
    *owner = NULL;
    release(task);
    if (failure.message) wind_task_raise(failure);
}

typedef _Atomic uint64_t AtomicBits;

void *wind_value_atomic(WindValue value) {
    AtomicBits *cell = wind_str_alloc(sizeof *cell);
    atomic_init(cell, value.bits);
    return cell;
}

WindValue wind_value_load(void *cell) {
    return (WindValue){.bits = atomic_load((AtomicBits *)cell)};
}
void wind_value_store(void *cell, WindValue value) { atomic_store((AtomicBits *)cell, value.bits); }
WindValue wind_value_exchange(void *cell, WindValue value) {
    return (WindValue){.bits = atomic_exchange((AtomicBits *)cell, value.bits)};
}
int wind_value_compare_exchange(void *cell, WindValue expected, WindValue replacement) {
    return atomic_compare_exchange_strong((AtomicBits *)cell, &expected.bits, replacement.bits);
}

void *wind_atomic_new(int value) {
    atomic_int *cell = wind_str_alloc(sizeof *cell);
    atomic_init(cell, value);
    return cell;
}

int wind_atomic_load(void *value) { return atomic_load((atomic_int *)value); }
void wind_atomic_store(void *value, int replacement) { atomic_store((atomic_int *)value, replacement); }
int wind_atomic_exchange(void *value, int replacement) { return atomic_exchange((atomic_int *)value, replacement); }
int wind_atomic_compare_exchange(void *value, int expected, int replacement) {
    return atomic_compare_exchange_strong((atomic_int *)value, &expected, replacement);
}

/* Очереди ожидания живут дольше любой ссылки из request_stop. */
#define WAIT_QUEUE {WIND_LOCK_INIT, WIND_CONDITION_INIT}
static WaitQueue queues[] = {
    WAIT_QUEUE, WAIT_QUEUE, WAIT_QUEUE, WAIT_QUEUE, WAIT_QUEUE, WAIT_QUEUE, WAIT_QUEUE, WAIT_QUEUE,
    WAIT_QUEUE, WAIT_QUEUE, WAIT_QUEUE, WAIT_QUEUE, WAIT_QUEUE, WAIT_QUEUE, WAIT_QUEUE, WAIT_QUEUE
};
#undef WAIT_QUEUE

typedef struct ResourceBuffer ResourceBuffer;
typedef struct {
    size_t capacity, head, used;
    bool closed;
    ResourceBuffer *resources;
    WindValue data[];
} Channel;

struct ResourceBuffer {
    ResourceBuffer *next;
    Channel *channel;
    size_t capacity;
    WindResourceDrop drop;
    WindValue data[];
};

static WindLock resource_buffers_lock = WIND_LOCK_INIT;
static ResourceBuffer *resource_buffers, *resource_garbage;
atomic_bool wind_has_resource_channels;

static void enqueue_resource_disposal(ResourceBuffer **link) {
    ResourceBuffer *buffer = *link;
    *link = buffer->next;
    buffer->next = resource_garbage;
    resource_garbage = buffer;
}

#ifdef WIND_USE_BOEHM
static void resource_finalizer(void *object, void *client) {
    (void)object;
    wind_lock(&resource_buffers_lock);
    ResourceBuffer **link = &resource_buffers;
    while (*link && *link != client) link = &(*link)->next;
    if (*link) enqueue_resource_disposal(link);
    wind_unlock(&resource_buffers_lock);
}
#else
void wind_resource_sweep(const WindGc *gc) {
    ResourceBuffer **link = &resource_buffers;
    while (*link) {
        if (wind_gc_has_block(gc, (*link)->channel)) link = &(*link)->next;
        else enqueue_resource_disposal(link);
    }
}
#endif

void wind_resource_drain(void) {
    if (!atomic_load_explicit(&wind_has_resource_channels, memory_order_relaxed)) return;
#ifdef WIND_USE_BOEHM
    GC_invoke_finalizers();
#endif
    wind_lock(&resource_buffers_lock);
    ResourceBuffer *list = resource_garbage;
    resource_garbage = NULL;
    wind_unlock(&resource_buffers_lock);
    while (list) {
        ResourceBuffer *next = list->next;
        for (size_t i = 0; i < list->capacity; ++i) {
            uint64_t id = list->data[i].bits;
            if (id) list->drop(id);
        }
        free(list);
        list = next;
    }
}

#ifdef WIND_USE_BOEHM
void wind_boehm_poll_resources(void) {
    if (GC_should_invoke_finalizers()) wind_resource_drain();
}
#endif

void wind_resource_shutdown(void *context) {
    (void)context;
    wind_resource_drain();
    while (resource_buffers) {
#ifdef WIND_USE_BOEHM
        GC_REGISTER_FINALIZER_NO_ORDER(resource_buffers->channel, NULL, NULL, NULL, NULL);
#endif
        enqueue_resource_disposal(&resource_buffers);
    }
    wind_resource_drain();
}

static WindValue *channel_data(Channel *channel) {
    return channel->resources ? channel->resources->data : channel->data;
}

static WaitQueue *queue_for(void *object) {
    uintptr_t hash = (uintptr_t)object >> 4;
    hash ^= hash >> 8;
    return &queues[hash % (sizeof queues / sizeof *queues)];
}

#ifndef WIND_USE_BOEHM
static void trace_channel(const void *p, WindGcVisit visit, void *ctx) {
    const Channel *channel = p;
    for (size_t i = 0; i < channel->used; i++)
        visit(ctx, channel->data[(channel->head + i) % channel->capacity].p);
}
#endif

void *wind_channel_new(int capacity) { return wind_value_channel(capacity, false); }

void *wind_value_channel(int capacity, bool reference) {
    if (capacity <= 0 || (size_t)capacity > (SIZE_MAX - sizeof(Channel)) / sizeof(WindValue))
        _wt_throw("invalid channel capacity");
    (void)reference;
    Channel *channel = wind_str_alloc_traced(sizeof *channel + sizeof(WindValue) * (size_t)capacity,
                                              reference ? trace_channel : NULL);
    *channel = (Channel){.capacity = (size_t)capacity};
    return channel;
}

void *wind_resource_channel(int capacity, WindResourceDrop drop) {
    if (capacity <= 0 || (size_t)capacity > (SIZE_MAX - sizeof(ResourceBuffer)) / sizeof(WindValue))
        _wt_throw("invalid channel capacity");
    Channel *channel = wind_str_alloc(sizeof *channel);
    ResourceBuffer *buffer = calloc(1, sizeof *buffer + (size_t)capacity * sizeof(WindValue));
    if (!buffer) _wt_throw("cannot allocate resource channel");
    *channel = (Channel){.capacity = (size_t)capacity, .resources = buffer};
    buffer->channel = channel;
    buffer->capacity = (size_t)capacity;
    buffer->drop = drop;
    atomic_store_explicit(&wind_has_resource_channels, true, memory_order_relaxed);
    wind_lock(&resource_buffers_lock);
    buffer->next = resource_buffers;
    resource_buffers = buffer;
    wind_unlock(&resource_buffers_lock);
#ifdef WIND_USE_BOEHM
    GC_REGISTER_FINALIZER_NO_ORDER(channel, resource_finalizer, buffer, NULL, NULL);
#endif
    return channel;
}

static bool wait_change(WaitQueue *queue, bool interruptible) {
    if (self) atomic_store(&self->waiting, queue);
    if (!interruptible || !wind_thread_stop_requested()) {
#ifndef WIND_USE_BOEHM
        wind_str_block();
#endif
        wind_wait(&queue->changed, &queue->lock);
#ifndef WIND_USE_BOEHM
        wind_unlock(&queue->lock);
        wind_str_resume();
        wind_lock(&queue->lock);
#endif
    }
    if (self) atomic_store(&self->waiting, NULL);
    return interruptible && wind_thread_stop_requested();
}

typedef struct {
    void (*work)(void *);
    void (*dispose)(void *);
    void *data;
    bool completed, abandoned;
} NativeIo;

static void native_io_work(NativeIo *job) {
    job->work(job->data);
    WaitQueue *queue = queue_for(job);
    wind_lock(&queue->lock);
    if (!job->abandoned) {
        job->completed = true;
        wind_wake_all(&queue->changed);
        wind_unlock(&queue->lock);
        return;
    }
    wind_unlock(&queue->lock);
    job->dispose(job->data);
    free(job);
}

#ifdef _WIN32
static unsigned __stdcall native_io_entry(void *job) {
    native_io_work(job);
    return 0;
}
#else
static void *native_io_entry(void *job) {
    native_io_work(job);
    return NULL;
}
#endif

void wind_native_io(void (*work)(void *), void (*dispose)(void *), void *data) {
    if (wind_thread_stop_requested()) { dispose(data); wind_thread_check_stop(); }
    NativeIo *job = calloc(1, sizeof *job);
    if (!job) { dispose(data); _wt_throw("cannot allocate I/O job"); }
    *job = (NativeIo){.work = work, .dispose = dispose, .data = data};
    int started = 0;
#ifdef _WIN32
    HANDLE handle = (HANDLE)_beginthreadex(NULL, 0, native_io_entry, job, 0, NULL);
    if (handle) { CloseHandle(handle); started = 1; }
#else
    pthread_attr_t attr;
    pthread_t handle;
    if (!pthread_attr_init(&attr)) {
        started = !pthread_attr_setdetachstate(&attr, PTHREAD_CREATE_DETACHED) &&
                  !pthread_create(&handle, &attr, native_io_entry, job);
        pthread_attr_destroy(&attr);
    }
#endif
    if (!started) { free(job); dispose(data); _wt_throw("cannot start I/O job"); }
    WaitQueue *queue = queue_for(job);
    wind_lock(&queue->lock);
    while (!job->completed && !wait_change(queue, true)) {}
    if (!job->completed) {
        job->abandoned = true;
        wind_unlock(&queue->lock);
        _wt_throw("thread stop requested");
    }
    wind_unlock(&queue->lock);
    free(job);
    if (wind_thread_stop_requested()) { dispose(data); wind_thread_check_stop(); }
}

static void wait_for_change(WaitQueue *queue) {
    if (wait_change(queue, true)) {
        wind_unlock(&queue->lock);
        _wt_throw("thread stop requested");
    }
}

static int send_value(Channel *channel, WindValue value, bool block) {
    WaitQueue *queue = queue_for(channel);
    wind_lock(&queue->lock);
    while (block && !channel->closed && channel->used == channel->capacity) wait_for_change(queue);
    int sent = !channel->closed && channel->used < channel->capacity;
    if (sent) {
        channel_data(channel)[(channel->head + channel->used) % channel->capacity] = value;
        channel->used++;
        wind_wake_all(&queue->changed);
    }
    wind_unlock(&queue->lock);
    return sent;
}

void wind_channel_send(void *channel, int value) { wind_value_send(channel, (WindValue){.i=value}); }

void wind_value_send(void *channel, WindValue value) {
    if (!send_value(channel, value, true)) _wt_throw("send on closed channel");
}

int wind_channel_try_send(void *channel, int value) { return wind_value_try_send(channel, (WindValue){.i=value}); }
int wind_value_try_send(void *channel, WindValue value) { return send_value(channel, value, false); }

int wind_channel_recv(void *object) { return wind_value_recv(object).i; }

WindValue wind_value_recv(void *object) {
    Channel *channel = object;
    WaitQueue *queue = queue_for(channel);
    wind_lock(&queue->lock);
    while (!channel->closed && !channel->used) wait_for_change(queue);
    if (!channel->used) {
        wind_unlock(&queue->lock);
        _wt_throw("receive on closed channel");
    }
    WindValue value = channel_data(channel)[channel->head];
    /* Освобождение читает все 64 бита, включая поколение дескриптора. */
    channel_data(channel)[channel->head].bits = 0;
    channel->head = (channel->head + 1) % channel->capacity;
    channel->used--;
    wind_wake_all(&queue->changed);
    wind_unlock(&queue->lock);
    return value;
}

void wind_channel_close(void *object) {
    Channel *channel = object;
    WaitQueue *queue = queue_for(channel);
    wind_lock(&queue->lock);
    channel->closed = true;
    wind_wake_all(&queue->changed);
    wind_unlock(&queue->lock);
}

static void store_value(volatile void *dst, WindValue value, size_t size) {
    volatile unsigned char *p = dst;
    for (size_t i = 0; i < size; i++) p[i] = ((unsigned char *)&value)[i];
}

int wind_value_try_recv(void *object, volatile void *result, size_t size) {
    Channel *channel = object;
    WaitQueue *queue = queue_for(channel);
    wind_lock(&queue->lock);
    int received = channel->used != 0;
    if (received) {
        store_value(result, channel_data(channel)[channel->head], size);
        channel_data(channel)[channel->head].bits = 0;
        channel->head = (channel->head + 1) % channel->capacity;
        channel->used--;
        wind_wake_all(&queue->changed);
    }
    wind_unlock(&queue->lock);
    return received;
}

typedef struct {
    WindValue value;
    bool held, poisoned;
} Mutex;

static _Thread_local WindGuard *current_guard;

#ifndef WIND_USE_BOEHM
static void trace_mutex(const void *p, WindGcVisit visit, void *ctx) {
    visit(ctx, ((const Mutex *)p)->value.p);
}
#endif

void *wind_mutex_new(int value) { return wind_value_mutex((WindValue){.i=value}, false); }

void *wind_value_mutex(WindValue value, bool reference) {
    (void)reference;
    Mutex *mutex = wind_str_alloc_traced(sizeof *mutex, reference ? trace_mutex : NULL);
    *mutex = (Mutex){.value = value};
    return mutex;
}

static void acquire(WindGuard *guard, bool interruptible) {
    Mutex *mutex = guard->mutex;
    WaitQueue *queue = queue_for(mutex);
    wind_lock(&queue->lock);
    while (mutex->held) {
        if (interruptible) wait_for_change(queue);
        else wait_change(queue, false);
    }
    if (interruptible && mutex->poisoned) {
        wind_unlock(&queue->lock);
        current_guard = NULL;
        _wt_throw("mutex poisoned");
    }
    mutex->held = true;
    store_value(guard->value, mutex->value, guard->size);
    current_guard = guard;
    bool poisoned = mutex->poisoned;
    wind_unlock(&queue->lock);
    if (poisoned) _wt_throw("mutex poisoned");
}

void wind_mutex_enter(WindGuard *guard) {
    if (current_guard) _wt_throw("nested lock");
    acquire(guard, true);
}

void wind_mutex_leave(void *ptr) {
    WindGuard *guard = ptr;
    if (guard != current_guard) return;
    Mutex *mutex = guard->mutex;
    WaitQueue *queue = queue_for(mutex);
    wind_lock(&queue->lock);
    for (size_t i = 0; i < guard->size; i++)
        ((unsigned char *)&mutex->value)[i] = ((volatile unsigned char *)guard->value)[i];
    mutex->held = false;
    mutex->poisoned |= wind_unwinding();
    current_guard = NULL;
    wind_wake_all(&queue->changed);
    wind_unlock(&queue->lock);
}

int wind_mutex_recover(void *ptr, int value) { return wind_value_recover(ptr, (WindValue){.i=value}); }

int wind_value_recover(void *ptr, WindValue value) {
    Mutex *mutex = ptr;
    WaitQueue *queue = queue_for(mutex);
    wind_lock(&queue->lock);
    int poisoned = mutex->poisoned && !mutex->held;
    if (poisoned) {
        mutex->value = value;
        mutex->poisoned = false;
    }
    wind_unlock(&queue->lock);
    return poisoned;
}

typedef struct Waiter {
    struct Waiter *next;
    bool ready;
} Waiter;

typedef struct {
    Waiter *head;
    void *mutex;
} Condition;

void *wind_cond_new(void) {
    Condition *cond = wind_str_alloc(sizeof *cond);
    *cond = (Condition){0};
    return cond;
}

void wind_cond_wait(void *ptr) {
    WindGuard *guard = current_guard;
    if (!guard) _wt_throw("condition wait requires a lock");
    Condition *cond = ptr;
    WaitQueue *queue = queue_for(cond);
    wind_lock(&queue->lock);
    if (cond->head && cond->mutex != guard->mutex) {
        wind_unlock(&queue->lock);
        _wt_throw("condition wait requires the same mutex");
    }
    cond->mutex = guard->mutex;
    Waiter waiter = {.next = cond->head};
    cond->head = &waiter;
    /* Регистрация предшествует unlock, уведомление сохраняется до park. */
    wind_unlock(&queue->lock);
    wind_mutex_leave(guard);
    wind_lock(&queue->lock);
    while (!waiter.ready && !wait_change(queue, true)) {}
    Waiter **link = &cond->head;
    while (*link != &waiter) link = &(*link)->next;
    *link = waiter.next;
    if (!cond->head) cond->mutex = NULL;
    wind_unlock(&queue->lock);
    acquire(guard, false);
    if (wind_thread_stop_requested()) _wt_throw("thread stop requested");
}

static void notify(Condition *cond, bool all) {
    WaitQueue *queue = queue_for(cond);
    wind_lock(&queue->lock);
    for (Waiter *w = cond->head; w; w = w->next) {
        if (w->ready) continue;
        w->ready = true;
        wind_wake_all(&queue->changed);
        if (!all) break;
    }
    wind_unlock(&queue->lock);
}

void wind_cond_notify_one(void *condition) { notify(condition, false); }
void wind_cond_notify_all(void *condition) { notify(condition, true); }

typedef struct {
    const void *key;
    void *copy;
    WindEdges edges;
} SnapshotNode;

struct WindSnapshot {
    SnapshotNode *nodes;
    size_t *slots;
    size_t capacity, used;
};

static size_t *snapshot_slot(WindSnapshot *s, const void *key) {
    uintptr_t hash = (uintptr_t)key >> 3;
    hash ^= hash >> 16;
    hash *= 0x9e3779b1u;
    size_t i = hash & (s->capacity - 1);
    while (s->slots[i] && s->nodes[s->slots[i] - 1].key != key)
        i = (i + 1) & (s->capacity - 1);
    return &s->slots[i];
}

void *wind_snapshot_edge(WindSnapshot *s, const void *key, WindClone clone, WindEdges edges) {
    if (!key) return NULL;
    if (s->used == s->capacity / 2) {
        if (s->capacity > SIZE_MAX / 2 / sizeof(SnapshotNode)) _wt_fatal("snapshot too large");
        s->capacity = s->capacity ? 2 * s->capacity : 16;
        SnapshotNode *nodes = wind_str_alloc(sizeof *nodes * (s->capacity / 2));
        if (s->used) memcpy(nodes, s->nodes, sizeof *nodes * s->used);
        s->nodes = nodes;
        s->slots = wind_str_alloc(sizeof *s->slots * s->capacity);
        memset(s->slots, 0, sizeof *s->slots * s->capacity);
        for (size_t i = 0; i < s->used; i++) *snapshot_slot(s, nodes[i].key) = i + 1;
    }
    size_t *slot = snapshot_slot(s, key);
    if (*slot) return s->nodes[*slot - 1].copy;
    void *copy = clone(key);
    s->nodes[s->used++] = (SnapshotNode){key, copy, edges};
    *slot = s->used;
    return copy;
}

static void snapshot_finish(WindSnapshot *state) {
    /* Узел публикуется в таблице до обхода его рёбер. */
    for (size_t i = 0; i < state->used; ++i) {
        SnapshotNode node = state->nodes[i];
        if (node.edges) node.edges(state, node.copy);
    }
}

void wind_snapshot_inline(void *value, WindEdges edges) {
    WindSnapshot state = {0};
    edges(&state, value);
    snapshot_finish(&state);
}

void *wind_snapshot(const void *source, WindClone clone, WindEdges edges) {
    WindSnapshot state = {0};
    void *root = wind_snapshot_edge(&state, source, clone, edges);
    snapshot_finish(&state);
    return root;
}

#include "collections_gc.h"

void *wind_clone_list(const void *source) {
    const _wl *old = source;
    _wl *list = _wl_new(old->esz, old->storage);
#ifndef WIND_USE_BOEHM
    list->trace_elements = old->trace_elements;
#endif
    if (old->len) {
        size_t bytes = (size_t)old->len * (size_t)old->esz;
        list->data = wind_str_alloc(bytes);
        memcpy(list->data, old->data, bytes);
        list->len = list->cap = old->len;
    }
    return list;
}

void *wind_clone_dict(const void *source) {
    return _wd_clone(source);
}
