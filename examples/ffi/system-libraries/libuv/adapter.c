// SPDX-License-Identifier: MIT
#include <uv.h>
#include "qual_uv.h"

struct timer_state { int count, ticks, (*tick)(int); };

static void on_tick(uv_timer_t *timer) {
    struct timer_state *state = timer->data;
    if (!state->tick(++state->ticks) || state->ticks == state->count)
        uv_close((uv_handle_t *)timer, 0);
}

int qual_uv_tick(int count, int (*tick)(int)) {
    if (count < 1) return -1;
    uv_loop_t loop;
    if (uv_loop_init(&loop)) return -1;
    uv_timer_t timer;
    int status = uv_timer_init(&loop, &timer);
    struct timer_state state = {count, 0, tick};
    if (!status) {
        timer.data = &state;
        status = uv_timer_start(&timer, on_tick, 1, 1);
        if (status) uv_close((uv_handle_t *)&timer, 0);
        uv_run(&loop, UV_RUN_DEFAULT);
    }
    int closed = uv_loop_close(&loop);
    return status || closed ? -1 : state.ticks;
}
