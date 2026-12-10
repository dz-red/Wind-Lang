// SPDX-License-Identifier: GPL-3.0-only

#ifndef WIND_TARGET_H
#define WIND_TARGET_H

#include "ast/ast.h"

#define WIND_FS_ALLOC_SYMBOL "wind_fs_alloc"
#define WIND_FS_FREE_SYMBOL "wind_fs_free"

typedef struct {
    const char *name, *abi;
    unsigned byte_bits, int_bits, pointer_bits;
    unsigned elf_machine, elf_class, elf_data;
    uint64_t max_static_bytes;
} WindTargetSpec;

typedef struct {
    WindTargetMode mode;
    const char *profile;
    int conflicting_modes, conflicting_profiles;
} WindTargetOptions;

typedef struct {
    WindTargetMode mode;
    const WindTargetSpec *profile;
} WindBuildTarget;

int wind_target_parse_option(WindTargetOptions *options, const char *arg);
int wind_target_resolve(const WindTargetOptions *options, WindTargetDecl declaration,
                        const WindSource *source, WindDiagnostics *diags, WindBuildTarget *out);

#endif
