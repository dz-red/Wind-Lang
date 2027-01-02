// SPDX-License-Identifier: MIT
#include "hosted_thread.h"
#include "hosted_alloc.h"
#include <assert.h>
#include <string.h>
#include <stdio.h>
#include <stdlib.h>
#include <time.h>

typedef struct { char *input, *output; int count; } Packet;
#ifndef WIND_USE_BOEHM
static void trace(const void *p, WindGcVisit visit, void *ctx) {
    const Packet *packet = p;
    visit(ctx, packet->input);
    visit(ctx, packet->output);
}
#endif

static void work(void *data) {
    Packet *packet = data;
    assert(wind_thread_id() > 1);
    for (int i = 0; i < packet->count; i++) {
        char *next = wind_str_alloc(16);
        strcpy(next, packet->input);
        packet->output = next;
#ifndef WIND_USE_BOEHM
        WIND_CHECKPOINT();
#endif
    }
    if (!packet->count) _wt_throw("worker failed");
}

static void batch(int n, int count) {
    WindTask *tasks[16] = {0};
    Packet *packets[16];
#ifndef WIND_USE_BOEHM
    WindStrRoot roots[16];
#endif
    for (int i = 0; i < n; i++) {
        Packet *packet = wind_str_alloc_traced(sizeof *packet, trace);
        *packet = (Packet){.count=count};
        packet->input = wind_str_alloc(16);
        strcpy(packet->input, "thread");
        packets[i] = packet;
        tasks[i] = wind_task_start(work, packet);
#ifndef WIND_USE_BOEHM
        wind_str_root_enter(&roots[i], &tasks[i], 1, wind_task_trace);
#endif
    }
    for (int i = n - 1; i >= 0; i--) {
        wind_task_join(tasks[i]);
        assert(!strcmp(packets[i]->output, "thread"));
        wind_task_cleanup(&tasks[i]);
#ifndef WIND_USE_BOEHM
        wind_str_root_leave(&roots[i]);
#endif
    }
}

static uint64_t disposed;

static void record_disposal(uint64_t value) { disposed += value; }

static void queue_resources(void) {
    void *channel = wind_resource_channel(3, record_disposal);
#ifndef WIND_USE_BOEHM
    WIND_ROOT(&channel, resource_channel, 1, wind_ref_trace_slots);
#endif
    const uint64_t first = (UINT64_C(1) << 32) | 2;
    const uint64_t second = (UINT64_C(2) << 32) | 1;
    wind_value_send(channel, (WindValue){.bits = first});
    wind_value_send(channel, (WindValue){.bits = second});
    wind_value_send(channel, (WindValue){.bits = 3});
    wind_channel_close(channel);
    assert(wind_value_recv(channel).bits == first);
    uint64_t received = 0;
    assert(wind_value_try_recv(channel, &received, sizeof received));
    assert(received == second);
    assert(disposed == 0);
}

int main(void) {
#ifdef WIND_USE_BOEHM
    GC_INIT();
#endif
    wind_threads_init();
    for (int i = 0; i < 10; i++) batch(4, 500);
    _wt_frame frame = _wt_enter();
    if (!setjmp(_wt_jb[frame.index])) {
        Packet packet = {0};
        WindTask *task = wind_task_start(work, &packet);
#ifndef WIND_USE_BOEHM
        WIND_ROOT(&task, task, 1, wind_task_trace);
#endif
        WIND_CLEANUP(cleanup, wind_task_cleanup, &task);
        wind_task_join(task);
        abort();
    }
    assert(!strcmp(_wt_msg, "worker failed"));
    _wt_caught();
    queue_resources();
#ifndef WIND_USE_BOEHM
    wind_str_collect();
    assert(disposed == 3);
#endif
    wind_resource_shutdown(NULL);
    assert(disposed == 3);
#ifndef WIND_USE_BOEHM
    wind_str_detach();
    wind_str_destroy();
#endif
    puts("threads OK");
}
