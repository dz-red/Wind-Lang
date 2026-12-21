// SPDX-License-Identifier: GPL-3.0-only
// Дополнительное разрешение: LICENSES/Wind-Output-and-Runtime-Exception.txt.
#ifndef WIND_FS_MEMCHECK_V1_H
#define WIND_FS_MEMCHECK_V1_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

enum {
    WIND_FS_MC_ABI_V1 = 1,
    WIND_FS_MC_TEXT = 1,
    WIND_FS_MC_JSON = 2,
    WIND_FS_MC_REPORT_MINIMAL = 1u << 0,
    WIND_FS_MC_NORMAL = 0,
    WIND_FS_MC_INFO = 1,
    WIND_FS_MC_WARNING = 2,
    WIND_FS_MC_ERROR = 3,
    WIND_FS_MC_ALLOC = 1,
    WIND_FS_MC_ALLOC_FAILED = 2,
    WIND_FS_MC_RELEASE = 3,
    WIND_FS_MC_INVALID_RELEASE = 4,
    WIND_FS_MC_INVALID_ALLOC_RESULT = 5,
    WIND_FS_MC_TABLE_FULL = 6,
    WIND_FS_MC_COUNTER_SATURATED = 7,
    WIND_FS_MC_UNVERIFIED_RELEASE = 8,
    WIND_FS_MC_EVENT_INTERNAL = 1u << 0,
    WIND_FS_MC_EVENT_UNTRACKED = 1u << 1,
    WIND_FS_MC_EVENT_INCOMPLETE = 1u << 2,
    WIND_FS_MC_EVENT_SATURATED = 1u << 3,
    WIND_FS_MC_OK = 0,
    WIND_FS_MC_E_INVALID = -1,
    WIND_FS_MC_E_ABI = -2,
    WIND_FS_MC_E_RANGE = -3,
    WIND_FS_MC_E_WORKSPACE = -4,
    WIND_FS_MC_E_NOT_INITIALIZED = -5,
    WIND_FS_MC_E_ALREADY_INITIALIZED = -6,
    WIND_FS_MC_E_NO_WRITER = -7,
    WIND_FS_MC_E_WRITE = -8,
    WIND_FS_MC_E_REENTRANT = -9
};

struct wind_fs_mc_event_v1 {
    uint32_t abi_version, struct_size;
    uint32_t kind, severity, flags;
    uint32_t line, column, reserved;
    uint64_t operation_id, allocation_id;
    uintptr_t address;
    size_t size, alignment;
    const char *file, *function;
};

typedef int (*wind_fs_mc_write_v1)(void *user, const char *bytes, size_t length);
typedef void (*wind_fs_mc_event_fn_v1)(void *user, const struct wind_fs_mc_event_v1 *event);

struct wind_fs_mc_config_v1 {
    uint32_t abi_version, struct_size;
    size_t capacity;
    void *workspace;
    size_t workspace_size;
    wind_fs_mc_write_v1 write;
    wind_fs_mc_event_fn_v1 on_event;
    void *user;
};

struct wind_fs_mc_workspace_v1 { size_t size, alignment; };

int wind_fs_mc_requirements_v1(size_t capacity, struct wind_fs_mc_workspace_v1 *out);
int wind_fs_mc_init_v1(const struct wind_fs_mc_config_v1 *config);
int wind_fs_mc_report_v1(uint32_t format, uint32_t flags);

#ifdef __cplusplus
}
#endif

#if defined(__x86_64__) && defined(__ELF__)
#ifdef __cplusplus
#define WIND_FS_MC_ASSERT(e) static_assert((e), #e)
#define WIND_FS_MC_ALIGNOF(t) alignof(t)
#else
#define WIND_FS_MC_ASSERT(e) _Static_assert((e), #e)
#define WIND_FS_MC_ALIGNOF(t) _Alignof(t)
#endif
#define WIND_FS_MC_LAYOUT(t, n) WIND_FS_MC_ASSERT(sizeof(struct t) == (n)); \
    WIND_FS_MC_ASSERT(WIND_FS_MC_ALIGNOF(struct t) == 8)
#define WIND_FS_MC_FIELD(t, f, n) WIND_FS_MC_ASSERT(offsetof(struct t, f) == (n))
WIND_FS_MC_LAYOUT(wind_fs_mc_event_v1, 88);
WIND_FS_MC_FIELD(wind_fs_mc_event_v1, abi_version, 0);
WIND_FS_MC_FIELD(wind_fs_mc_event_v1, struct_size, 4);
WIND_FS_MC_FIELD(wind_fs_mc_event_v1, kind, 8);
WIND_FS_MC_FIELD(wind_fs_mc_event_v1, severity, 12);
WIND_FS_MC_FIELD(wind_fs_mc_event_v1, flags, 16);
WIND_FS_MC_FIELD(wind_fs_mc_event_v1, line, 20);
WIND_FS_MC_FIELD(wind_fs_mc_event_v1, column, 24);
WIND_FS_MC_FIELD(wind_fs_mc_event_v1, reserved, 28);
WIND_FS_MC_FIELD(wind_fs_mc_event_v1, operation_id, 32);
WIND_FS_MC_FIELD(wind_fs_mc_event_v1, allocation_id, 40);
WIND_FS_MC_FIELD(wind_fs_mc_event_v1, address, 48);
WIND_FS_MC_FIELD(wind_fs_mc_event_v1, size, 56);
WIND_FS_MC_FIELD(wind_fs_mc_event_v1, alignment, 64);
WIND_FS_MC_FIELD(wind_fs_mc_event_v1, file, 72);
WIND_FS_MC_FIELD(wind_fs_mc_event_v1, function, 80);
WIND_FS_MC_LAYOUT(wind_fs_mc_config_v1, 56);
WIND_FS_MC_FIELD(wind_fs_mc_config_v1, abi_version, 0);
WIND_FS_MC_FIELD(wind_fs_mc_config_v1, struct_size, 4);
WIND_FS_MC_FIELD(wind_fs_mc_config_v1, capacity, 8);
WIND_FS_MC_FIELD(wind_fs_mc_config_v1, workspace, 16);
WIND_FS_MC_FIELD(wind_fs_mc_config_v1, workspace_size, 24);
WIND_FS_MC_FIELD(wind_fs_mc_config_v1, write, 32);
WIND_FS_MC_FIELD(wind_fs_mc_config_v1, on_event, 40);
WIND_FS_MC_FIELD(wind_fs_mc_config_v1, user, 48);
WIND_FS_MC_LAYOUT(wind_fs_mc_workspace_v1, 16);
WIND_FS_MC_FIELD(wind_fs_mc_workspace_v1, size, 0);
WIND_FS_MC_FIELD(wind_fs_mc_workspace_v1, alignment, 8);
#undef WIND_FS_MC_FIELD
#undef WIND_FS_MC_LAYOUT
#undef WIND_FS_MC_ALIGNOF
#undef WIND_FS_MC_ASSERT
#endif
#endif
