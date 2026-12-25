// SPDX-License-Identifier: GPL-3.0-only
// Дополнительное разрешение: LICENSES/Wind-Output-and-Runtime-Exception.txt.
#if !defined(_WIN32) && !defined(_POSIX_C_SOURCE)
#define _POSIX_C_SOURCE 200809L
#endif
#include "hosted_clock.h"

#ifdef _WIN32
#include <windows.h>
#else
#include <time.h>
#endif

static uint64_t compose_ns(uint64_t seconds, uint64_t fraction) {
    if (seconds > (UINT64_MAX - 1 - fraction) / WIND_NS_PER_SECOND) return WIND_CLOCK_UNAVAILABLE;
    return seconds * WIND_NS_PER_SECOND + fraction;
}

#if defined(_WIN32) || defined(WIND_CLOCK_TEST)
static uint64_t ticks_ns(uint64_t ticks, uint64_t frequency) {
    if (!frequency) return WIND_CLOCK_UNAVAILABLE;
    uint64_t rest = ticks % frequency, fraction = 0;
    if (rest <= UINT64_MAX / WIND_NS_PER_SECOND) fraction = rest * WIND_NS_PER_SECOND / frequency;
    else {
        /* По битам накапливаем частное и остаток, не перемножая большие числа. */
        uint64_t remainder = 0;
        for (uint64_t bit = UINT64_C(1) << 29; bit; bit >>= 1) {
            fraction *= 2;
            if (remainder >= frequency - remainder) { remainder -= frequency - remainder; ++fraction; }
            else remainder *= 2;
            if (WIND_NS_PER_SECOND & bit) {
                if (remainder >= frequency - rest) { remainder -= frequency - rest; ++fraction; }
                else remainder += rest;
            }
        }
    }
    return compose_ns(ticks / frequency, fraction);
}
#endif

uint64_t wind_monotonic_ns(void) {
#ifdef _WIN32
    LARGE_INTEGER rate, ticks;
    if (!QueryPerformanceFrequency(&rate) || rate.QuadPart <= 0 ||
        !QueryPerformanceCounter(&ticks) || ticks.QuadPart < 0) return WIND_CLOCK_UNAVAILABLE;
    return ticks_ns((uint64_t)ticks.QuadPart, (uint64_t)rate.QuadPart);
#else
    struct timespec ts;
    if (clock_gettime(CLOCK_MONOTONIC, &ts) != 0 || ts.tv_sec < 0 ||
        ts.tv_nsec < 0 || (uint64_t)ts.tv_nsec >= WIND_NS_PER_SECOND) return WIND_CLOCK_UNAVAILABLE;
    return compose_ns((uint64_t)ts.tv_sec, (uint64_t)ts.tv_nsec);
#endif
}
