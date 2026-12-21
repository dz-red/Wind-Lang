// SPDX-License-Identifier: GPL-3.0-only
// Дополнительное разрешение: LICENSES/Wind-Output-and-Runtime-Exception.txt.
#ifndef WIND_HOSTED_CLOCK_H
#define WIND_HOSTED_CLOCK_H

#include <stdint.h>

#define WIND_CLOCK_UNAVAILABLE UINT64_MAX
#define WIND_NS_PER_SECOND UINT64_C(1000000000)
uint64_t wind_monotonic_ns(void);

static inline uint64_t wind_elapsed_ns(uint64_t start, uint64_t end) {
    return start == WIND_CLOCK_UNAVAILABLE || end == WIND_CLOCK_UNAVAILABLE || end < start ? 0 : end - start;
}

static inline uint64_t wind_sum_ns(uint64_t total, uint64_t elapsed) {
    return elapsed > UINT64_MAX - total ? UINT64_MAX : total + elapsed;
}

#endif
