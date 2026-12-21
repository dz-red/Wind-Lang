// SPDX-License-Identifier: GPL-3.0-only
#ifndef WIND_CFG_H
#define WIND_CFG_H

#include "ast/ast.h"

#define WIND_CFG_NONE SIZE_MAX

typedef enum {
    WIND_CFG_ENTRY, WIND_CFG_EXIT, WIND_CFG_EXCEPTION_EXIT,
    WIND_CFG_EVAL, WIND_CFG_PLACE, WIND_CFG_TEST, WIND_CFG_EXEC, WIND_CFG_CATCH,
    WIND_CFG_LOOP_TEST, WIND_CFG_LOOP_STEP, WIND_CFG_ITER_ENTER, WIND_CFG_REGISTER,
    WIND_CFG_CLEANUP_EXIT, WIND_CFG_CLEANUP_THROW
} WindCfgKind;

enum {
    WIND_CFG_MAY_GC = 1, WIND_CFG_OPAQUE = 2, WIND_CFG_CHECKPOINT = 4,
    WIND_CFG_PUBLISH = 8, WIND_CFG_FOREIGN = 16, WIND_CFG_DISPATCH = 32,
    WIND_CFG_ALIAS = 64
};

typedef struct {
    WindCfgKind kind;
    unsigned effects;
    const Stmt *statement;
    const Expr *expression;
    size_t scope, next, otherwise, thrown;
    size_t cleanup, registration_scope;
    size_t input, place, next_registration;
} WindCfgNode;

typedef struct {
    const Block *block;
    const Stmt *iterator;
    size_t parent, handler;
    size_t registrations;
} WindCfgScope;

typedef struct {
    WindCfgNode *nodes;
    WindCfgScope *scopes;
    size_t node_count, node_capacity, scope_count, scope_capacity;
    size_t entry, exit, exception_exit;
    int hosted;
} WindCfg;

void wind_cfg_build(WindCfg *cfg, const Block *body, int hosted);
size_t wind_cfg_retained_scope(const WindCfg *cfg, size_t from, size_t to);
typedef void (*WindCfgVisit)(size_t node, void *context);
void wind_cfg_successors(const WindCfg *cfg, size_t from, WindCfgVisit visit, void *context);
void wind_cfg_destroy(WindCfg *cfg);

#endif
