// SPDX-License-Identifier: GPL-3.0-only
#ifndef WIND_ESCAPE_H
#define WIND_ESCAPE_H

#include "sema/cfg.h"
#include "sema/defer.h"

enum { WIND_STACK_SITES = 16 };

typedef struct {
    const Stmt *stack[WIND_STACK_SITES];
    size_t count;
} WindEscape;

void wind_escape_build(WindEscape *plan, const WindCfg *cfg, const WindDeferPlan *defer, const Program *program);
int wind_escape_on_stack(const WindEscape *plan, const Stmt *declaration);

#endif
