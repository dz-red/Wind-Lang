// SPDX-License-Identifier: GPL-3.0-only
#ifndef WIND_DEFER_H
#define WIND_DEFER_H

#include "ast/ast.h"

typedef struct {
    SymbolId symbol;
    const Stmt *statement;
    const Block *owner;
    TypeId type;
    VType view;
    uint64_t count;
    int repeated, extended;
} WindDeferSlot;

typedef struct {
    const Stmt *statement;
    const Block *owner;
    size_t *captures;
    size_t count, capacity;
    int repeated;
} WindDeferSite;

typedef struct {
    WindDeferSlot *slots;
    WindDeferSite *sites;
    size_t slot_count, slot_capacity, site_count, site_capacity;
} WindDeferPlan;

void wind_plan_defer(WindDeferPlan *plan, const Block *body, const Stmt *function);
void wind_defer_plan_destroy(WindDeferPlan *plan);

#endif
