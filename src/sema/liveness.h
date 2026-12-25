// SPDX-License-Identifier: GPL-3.0-only
#ifndef WIND_LIVENESS_H
#define WIND_LIVENESS_H

#include "sema/cfg.h"
#include "sema/defer.h"

typedef struct {
    SymbolId symbol;
    int omit_root;
} WindLiveSlot;

typedef struct {
    const Stmt *statement;
    SymbolId symbol;
} WindLiveDrop;

typedef struct {
    WindLiveSlot *slots;
    WindLiveDrop *drops;
    size_t slot_count, drop_count, drop_capacity;
} WindLiveness;

void wind_liveness_build(WindLiveness *plan, const WindCfg *cfg, const WindDeferPlan *defer);
int wind_liveness_needs_root(const WindLiveness *plan, SymbolId symbol);
size_t wind_liveness_first_drop(const WindLiveness *plan, const Stmt *statement);
void wind_liveness_destroy(WindLiveness *plan);

#endif
