// SPDX-License-Identifier: GPL-3.0-only
// Дополнительное разрешение: LICENSES/Wind-Output-and-Runtime-Exception.txt.
#ifndef WIND_FS_MEMCHECK_INTERNAL_H
#define WIND_FS_MEMCHECK_INTERNAL_H

#include "wind_fs_memcheck_v1.h"

typedef struct {
    const char *file, *function;
    uint32_t line, column;
} WindFsMcSite;

void wind_fs_mc_before_alloc(void);
void wind_fs_mc_after_alloc(void *p, size_t size, size_t align, const WindFsMcSite *site, unsigned flags);
int wind_fs_mc_before_free(uintptr_t address, size_t shape[2], const WindFsMcSite *site, unsigned flags);
void wind_fs_mc_after_free(uintptr_t address, size_t size, size_t align, const WindFsMcSite *site, unsigned flags);

#define WIND_FS_MC_SITE(f, fn, line, col) \
    ({ static const WindFsMcSite wind$site __attribute__((aligned(8))) = {f, fn, line, col}; &wind$site; })

#endif
