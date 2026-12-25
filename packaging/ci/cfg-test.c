// SPDX-License-Identifier: MIT
#include "sema/cfg.h"
#include <assert.h>

static size_t locate(const WindCfg *g, const Stmt *s, WindCfgKind kind, const Expr *e) {
    for (size_t i = 0; i < g->node_count; i++)
        if (g->nodes[i].statement == s && g->nodes[i].kind == kind && g->nodes[i].expression == e) return i;
    assert(0);
    return WIND_CFG_NONE;
}

typedef struct { size_t target; int seen; } EdgeCheck;

static void check_edge(size_t target, void *context) {
    EdgeCheck *check = context;
    check->seen |= target == check->target;
}

static int has_edge(const WindCfg *g, size_t from, size_t to) {
    EdgeCheck check = {to, 0};
    wind_cfg_successors(g, from, check_edge, &check);
    return check.seen;
}

int main(void) {
    Expr a = {.kind = EX_CALL}, b = {.kind = EX_CALL}, coll = {.kind = EX_IDENT};
    Expr both = {.kind = EX_BINARY, .as.binary = {TK_AND, &a, &b}};
    Stmt cont = {.kind = ST_CONTINUE}, stop = {.kind = ST_BREAK};
    Stmt ret = {.kind = ST_RETURN, .as.ret.value = &a}, raise = {.kind = ST_THROW, .as.throwc.value = &b};
    IfClause arm = {&both, {.items = (Stmt *[]){&cont}, .n = 1}};
    Stmt branch = {.kind = ST_IF, .as.iff = {&arm, 1, {.items = (Stmt *[]){&stop}, .n = 1}, 1}};
    Stmt local = {.kind = ST_DEFER, .as.defer.body = {.items = (Stmt *[]){&raise}, .n = 1}};
    Stmt dynamic = {.kind = ST_DEFER, .as.defer = {.function_scope = 1}};
    Stmt iterator = {.kind = ST_LOOP, .as.loopl = {.coll = &coll, .body = {
        .items = (Stmt *[]){&local, &dynamic, &branch}, .n = 3}}};
    Stmt attempt = {.kind = ST_TRY, .as.tryc = {.body = {.items = (Stmt *[]){&iterator}, .n = 1},
                                             .catch_b = {.items = (Stmt *[]){&ret}, .n = 1}}};
    Stmt after = {.kind = ST_EXPR, .as.expr.expr = &a};
    Block root = {.items = (Stmt *[]){&attempt, &after}, .n = 2};
    WindCfg g;
    wind_cfg_build(&g, &root, 1);
    size_t caught = locate(&g, &attempt, WIND_CFG_CATCH, NULL);
    size_t lhs = locate(&g, &branch, WIND_CFG_TEST, &a), rhs = locate(&g, &branch, WIND_CFG_TEST, &b);
    size_t advance = locate(&g, &iterator, WIND_CFG_LOOP_STEP, NULL);
    size_t c = locate(&g, &cont, WIND_CFG_EXEC, NULL), x = locate(&g, &stop, WIND_CFG_EXEC, NULL);
    size_t l = locate(&g, &local, WIND_CFG_REGISTER, NULL), d = locate(&g, &dynamic, WIND_CFG_REGISTER, NULL);
    size_t invoke = locate(&g, &raise, WIND_CFG_EXEC, NULL);
    size_t cleanup_error = locate(&g, &local, WIND_CFG_CLEANUP_THROW, NULL);
    assert(g.nodes[lhs].next == rhs && g.nodes[lhs].otherwise == g.nodes[rhs].otherwise);
    assert(g.nodes[lhs].thrown == caught && g.nodes[rhs].thrown == caught);
    assert(g.nodes[c].next == advance);
    assert(g.scopes[wind_cfg_retained_scope(&g, c, advance)].iterator == &iterator);
    assert(g.nodes[x].next == locate(&g, &after, WIND_CFG_EVAL, &a));
    assert(wind_cfg_retained_scope(&g, x, g.nodes[x].next) == g.nodes[g.entry].scope);
    assert(g.nodes[l].registration_scope == g.nodes[l].scope && g.nodes[l].next == d);
    assert(g.nodes[d].registration_scope == g.nodes[g.entry].scope && g.nodes[d].thrown == caught);
    assert(g.nodes[l].cleanup != d && g.nodes[invoke].thrown == cleanup_error);
    assert(g.scopes[g.nodes[l].registration_scope].handler == caught);
    assert(!has_edge(&g, l, g.nodes[l].cleanup));
    assert(has_edge(&g, c, g.nodes[l].cleanup) && has_edge(&g, c, caught));
    assert(has_edge(&g, x, g.nodes[l].cleanup) && !has_edge(&g, x, g.nodes[d].cleanup));
    assert(g.nodes[locate(&g, &ret, WIND_CFG_EVAL, &a)].thrown == g.exception_exit);
    size_t return_node = locate(&g, &ret, WIND_CFG_EXEC, NULL);
    assert(g.nodes[return_node].next == g.exit);
    assert(g.nodes[return_node].input == locate(&g, &ret, WIND_CFG_EVAL, &a));
    assert(has_edge(&g, return_node, g.nodes[d].cleanup));
    assert(g.nodes[rhs].effects & WIND_CFG_FOREIGN);
    assert(g.nodes[caught].effects & WIND_CFG_PUBLISH);
    wind_cfg_destroy(&g);

    Block freestanding = {.items = (Stmt *[]){&ret}, .n = 1};
    wind_cfg_build(&g, &freestanding, 0);
    size_t value = locate(&g, &ret, WIND_CFG_EVAL, &a);
    assert(g.nodes[value].thrown == WIND_CFG_NONE && !(g.nodes[value].effects & WIND_CFG_MAY_GC));
    wind_cfg_destroy(&g);
}
