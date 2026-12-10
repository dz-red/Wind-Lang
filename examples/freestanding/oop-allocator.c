// SPDX-License-Identifier: GPL-3.0-only
#include <stddef.h>

extern unsigned char wind_example_storage[];
static size_t used_size, used_align;

void *wind_fs_alloc(size_t size, size_t align) {
    if (used_size || !size || size > 256 || !align || align > 64 || 64 % align) return NULL;
    used_size = size;
    used_align = align;
    return wind_example_storage;
}

void wind_fs_free(void *ptr, size_t size, size_t align) {
    if (ptr != wind_example_storage || !used_size || size != used_size || align != used_align)
        __builtin_trap();
    used_size = used_align = 0;
}
