// SPDX-License-Identifier: GPL-3.0-only
#ifndef WIND_MEMCHECK_H
#define WIND_MEMCHECK_H

#include <stddef.h>
#include <stdint.h>

#if WIND_MEMCHECK
typedef struct {
    unsigned id;
    const char *file, *function;
    int line, column;
} WindMcSite;

typedef struct {
    size_t allocations, failed, sweep, destroy;
    size_t current, peak, pages, index, large_headers, large_payload, temporary, peak_reserved;
    size_t collections, live, garbage, live_bytes, garbage_bytes;
    size_t snapshot_current, snapshot_pages, snapshot_index, snapshot_headers, snapshot_large_payload, snapshot_temporary;
    uint64_t collection_ns, max_pause_ns;
    int snapshot;
} WindMcMetrics;

extern WindMcMetrics wind_mc_metrics;
extern _Thread_local const WindMcSite *wind_mc_site;
void wind_mc_init(int json, int strict, const char *path);
int wind_mc_finish(int status, const char *reason);
void wind_mc_abort(const char *reason);
void wind_mc_reserved(void);

#if WIND_MEMCHECK >= 3
typedef struct { const WindMcSite *previous; int active; } WindMcSiteGuard;
WindMcSiteGuard wind_mc_site_enter(const WindMcSite *site);
void wind_mc_site_leave(WindMcSiteGuard *guard);
#define WIND_MC_SITE(name, site) \
    WindMcSiteGuard name __attribute__((cleanup(wind_mc_site_leave))) = wind_mc_site_enter(site)
int wind_mc_path_available(int reachable);
void wind_mc_path(size_t bytes, const WindMcSite *const *path, size_t count, const char *root, int truncated, int reachable);
#endif
#endif

#if WIND_MEMCHECK >= 2
void wind_mc_resource_open(const char *kind, uintptr_t key);
void wind_mc_resource_close(const char *kind, uintptr_t key);
void wind_mc_resource_error(const char *message);
#define WIND_MC_OPEN(kind, key) wind_mc_resource_open(kind, (uintptr_t)(key))
#define WIND_MC_CLOSE(kind, key) wind_mc_resource_close(kind, (uintptr_t)(key))
#define WIND_MC_ERROR(message) wind_mc_resource_error(message)
#else
#define WIND_MC_OPEN(kind, key) ((void)0)
#define WIND_MC_CLOSE(kind, key) ((void)0)
#define WIND_MC_ERROR(message) ((void)0)
#endif

#endif
