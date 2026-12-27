// SPDX-License-Identifier: GPL-3.0-only
#include "sema/cfg.h"
#include "sema/operands.h"
#include <stdlib.h>

#define NONE WIND_CFG_NONE

typedef struct { size_t scope, handler, broken, continued, returned, routine; } Flow;

static void *grow(void *items, size_t *capacity, size_t size) {
    if (*capacity > SIZE_MAX / 2 / size) { fputs("control-flow graph is too large\n", stderr); exit(1); }
    size_t cap = *capacity ? *capacity * 2 : 32;
    void *result = realloc(items, cap * size);
    if (!result) { perror("allocate control-flow graph"); exit(1); }
    *capacity = cap;
    return result;
}

static size_t node(WindCfg *g, Flow f, WindCfgKind kind, const Stmt *s, const Expr *e, size_t next) {
    if (g->node_count == g->node_capacity) g->nodes = grow(g->nodes, &g->node_capacity, sizeof *g->nodes);
    size_t id = g->node_count++;
    g->nodes[id] = (WindCfgNode){kind, 0, s, e, f.scope, next, NONE, NONE, NONE, NONE, NONE, NONE, NONE};
    return id;
}

static Flow scope(WindCfg *g, Flow f, const Block *b, const Stmt *iterator) {
    if (g->scope_count == g->scope_capacity) g->scopes = grow(g->scopes, &g->scope_capacity, sizeof *g->scopes);
    size_t id = g->scope_count++;
    g->scopes[id] = (WindCfgScope){b, iterator, f.scope, f.handler, NONE};
    f.scope = id;
    return f;
}

static void opaque(WindCfg *g, Flow f, size_t id) {
    g->nodes[id].effects = WIND_CFG_OPAQUE | (g->hosted ? WIND_CFG_MAY_GC : 0);
    if (g->hosted) g->nodes[id].thrown = f.handler;
}

static void expression_effects(const Expr *e, void *context) {
    if (!e) return;
    unsigned *effects = context;
    if (e->kind == EX_CALL) {
        const WindCallPlan *call = &e->call_plan;
        if (call->form == WIND_CALL_DISPATCH) *effects |= WIND_CFG_DISPATCH;
        if ((call->target && call->target->as.func.linkage == WIND_FUNC_EXTERN) ||
            (call->form == WIND_CALL_DIRECT && !call->target))
            *effects |= WIND_CFG_FOREIGN;
        if (call->form == WIND_CALL_ADDR || call->form == WIND_CALL_DEREF)
            *effects |= WIND_CFG_ALIAS;
    }
    wind_visit_operands(e, expression_effects, effects);
}

static void eval_effects(WindCfg *g, Flow f, size_t id) {
    opaque(g, f, id);
    expression_effects(g->nodes[id].expression, &g->nodes[id].effects);
}

static size_t evaluate(WindCfg *g, Flow f, const Stmt *s, const Expr *e, size_t next) {
    if (!e) return next;
    size_t id = node(g, f, WIND_CFG_EVAL, s, e, next);
    eval_effects(g, f, id);
    return id;
}

static size_t test(WindCfg *g, Flow f, const Stmt *s, const Expr *e, size_t yes, size_t no) {
    if (e && e->implicit_conversion == WIND_CONVERT_NONE) {
        if (e->kind == EX_GROUP) return test(g, f, s, e->as.group.inner, yes, no);
        if (e->kind == EX_BINARY && (e->as.binary.op == TK_AND || e->as.binary.op == TK_OR)) {
            size_t right = test(g, f, s, e->as.binary.r, yes, no);
            return e->as.binary.op == TK_AND ? test(g, f, s, e->as.binary.l, right, no) :
                                             test(g, f, s, e->as.binary.l, yes, right);
        }
    }
    size_t id = node(g, f, WIND_CFG_TEST, s, e, yes);
    g->nodes[id].otherwise = no;
    eval_effects(g, f, id);
    return id;
}

static size_t block(WindCfg *g, Flow f, const Block *b, size_t next);

static size_t input(WindCfg *g, Flow f, const Stmt *s, const Expr *e, size_t consumer) {
    if (!e) return consumer;
    size_t id = evaluate(g, f, s, e, consumer);
    g->nodes[consumer].input = id;
    return id;
}

static size_t loop(WindCfg *g, Flow f, const Stmt *s, const Block *body, size_t next) {
    Flow outer = f;
    if (s->kind == ST_LOOP) f = scope(g, f, NULL, s);
    size_t head = node(g, f, WIND_CFG_LOOP_TEST, s, NULL, NONE);
    size_t step = head;
    if (s->kind != ST_WHILE) step = node(g, f, WIND_CFG_LOOP_STEP, s, NULL, head);
    Flow nested = f;
    nested.broken = next;
    nested.continued = step;
    size_t inner = block(g, nested, body, step);
    if (s->kind == ST_WHILE) {
        size_t condition = test(g, f, s, s->as.whilel.cond, inner, next);
        g->nodes[head].next = condition;
        return head;
    }
    g->nodes[head].next = inner;
    g->nodes[head].otherwise = next;
    opaque(g, f, head);
    if (g->hosted) g->nodes[inner].effects |= WIND_CFG_MAY_GC | WIND_CFG_CHECKPOINT;
    if (s->kind == ST_REPEAT) return evaluate(g, outer, s, s->as.repeatl.count, head);
    if (s->kind == ST_FOR) {
        size_t end = evaluate(g, outer, s, s->as.forr.to, head);
        return evaluate(g, outer, s, s->as.forr.from, end);
    }
    size_t enter = node(g, f, WIND_CFG_ITER_ENTER, s, NULL, head);
    opaque(g, f, enter);
    if (g->hosted) g->nodes[enter].effects |= WIND_CFG_PUBLISH;
    return input(g, outer, s, s->as.loopl.coll, enter);
}

static size_t statement(WindCfg *g, Flow f, const Stmt *s, size_t next) {
    switch (s->kind) {
        case ST_IF: {
            size_t other = s->as.iff.has_else ? block(g, f, &s->as.iff.else_b, next) : next;
            for (int i = s->as.iff.nclauses; i-- > 0;) {
                const IfClause *clause = &s->as.iff.clauses[i];
                size_t yes = block(g, f, &clause->body, next);
                other = test(g, f, s, clause->cond, yes, other);
            }
            return other;
        }
        case ST_LOCK:
            return input(g, f, s, s->as.loopl.coll, block(g, f, &s->as.loopl.body, next));
        case ST_WHILE: return loop(g, f, s, &s->as.whilel.body, next);
        case ST_FOR: return loop(g, f, s, &s->as.forr.body, next);
        case ST_REPEAT: return loop(g, f, s, &s->as.repeatl.body, next);
        case ST_LOOP: return loop(g, f, s, &s->as.loopl.body, next);
        case ST_TRY: {
            size_t caught = node(g, f, WIND_CFG_CATCH, s, NULL, block(g, f, &s->as.tryc.catch_b, next));
            if (g->hosted) g->nodes[caught].effects = WIND_CFG_MAY_GC | WIND_CFG_PUBLISH | WIND_CFG_CHECKPOINT;
            f.handler = caught;
            return block(g, f, &s->as.tryc.body, next);
        }
        case ST_DEFER: {
            Flow action = {NONE, NONE, NONE, NONE, NONE, NONE};
            action.returned = node(g, action, WIND_CFG_CLEANUP_EXIT, s, NULL, NONE);
            action.handler = node(g, action, WIND_CFG_CLEANUP_THROW, s, NULL, NONE);
            size_t body = block(g, action, &s->as.defer.body, action.returned);
            size_t id = node(g, f, WIND_CFG_REGISTER, s, NULL, next);
            g->nodes[id].cleanup = body;
            size_t owner = s->as.defer.function_scope ? f.routine : f.scope;
            g->nodes[id].registration_scope = owner;
            g->nodes[id].next_registration = g->scopes[owner].registrations;
            g->scopes[owner].registrations = id;
            if (g->hosted && s->as.defer.function_scope) {
                opaque(g, f, id);
                g->nodes[id].effects |= WIND_CFG_PUBLISH;
            }
            return id;
        }
        case ST_BREAK: return node(g, f, WIND_CFG_EXEC, s, NULL, f.broken);
        case ST_CONTINUE: return node(g, f, WIND_CFG_EXEC, s, NULL, f.continued);
        case ST_RETURN: return input(g, f, s, s->as.ret.value, node(g, f, WIND_CFG_EXEC, s, NULL, f.returned));
        case ST_THROW: {
            size_t id = node(g, f, WIND_CFG_EXEC, s, NULL, NONE);
            g->nodes[id].thrown = f.handler;
            return input(g, f, s, s->as.throwc.value, id);
        }
        case ST_HTTP_SERVE: {
            size_t serve = node(g, f, WIND_CFG_EXEC, s, NULL, NONE);
            opaque(g, f, serve);
            if (g->hosted) g->nodes[serve].effects |= WIND_CFG_CHECKPOINT;
            size_t routes = serve;
            for (int i = s->as.serve.nroutes; i-- > 0;) {
                const Route *route = &s->as.serve.routes[i];
                size_t respond = evaluate(g, f, s, route->handler, serve);
                routes = test(g, f, s, route->path, respond, routes);
            }
            g->nodes[serve].next = routes;
            return evaluate(g, f, s, s->as.serve.port, serve);
        }
        case ST_FUNC: return next;
        default: {
            size_t id = node(g, f, WIND_CFG_EXEC, s, NULL, next);
            opaque(g, f, id);
            if (s->kind == ST_VAR_DECL) {
                if (g->hosted && !s->as.decl.is_global) g->nodes[id].effects |= WIND_CFG_PUBLISH;
                return input(g, f, s, s->as.decl.init, id);
            }
            if (s->kind == ST_EXPR) return input(g, f, s, s->as.expr.expr, id);
            if (s->kind == ST_ASSIGN) {
                size_t rhs = input(g, f, s, s->as.assign.value, id);
                size_t place = node(g, f, WIND_CFG_PLACE, s, s->as.assign.target, rhs);
                eval_effects(g, f, place);
                g->nodes[id].place = place;
                return place;
            }
            return id;
        }
    }
}

static size_t block(WindCfg *g, Flow f, const Block *b, size_t next) {
    f = scope(g, f, b, NULL);
    if (f.routine == NONE) f.routine = f.scope;
    for (int i = b->n; i-- > 0;) next = statement(g, f, b->items[i], next);
    return node(g, f, WIND_CFG_ENTRY, NULL, NULL, next);
}

void wind_cfg_build(WindCfg *g, const Block *body, int hosted) {
    *g = (WindCfg){.hosted = hosted};
    Flow f = {NONE, NONE, NONE, NONE, NONE, NONE};
    f.returned = g->exit = node(g, f, WIND_CFG_EXIT, NULL, NULL, NONE);
    f.handler = g->exception_exit = node(g, f, WIND_CFG_EXCEPTION_EXIT, NULL, NULL, NONE);
    g->entry = block(g, f, body, g->exit);
    if (hosted) g->nodes[g->entry].effects = WIND_CFG_MAY_GC | WIND_CFG_PUBLISH | WIND_CFG_CHECKPOINT;
}

size_t wind_cfg_retained_scope(const WindCfg *g, size_t from, size_t to) {
    if (to == NONE) return NONE;
    size_t a = g->nodes[from].scope, b = g->nodes[to].scope;
    /* Родитель всегда создан раньше потомка. */
    while (a != b && a != NONE && b != NONE) {
        if (a > b) a = g->scopes[a].parent;
        else b = g->scopes[b].parent;
    }
    return a == b ? a : NONE;
}

static void edge(const WindCfg *g, size_t from, size_t to, int unwinding,
                 WindCfgVisit visit, void *context) {
    if (to == NONE) return;
    visit(to, context);
    size_t retained = wind_cfg_retained_scope(g, from, to);
    for (size_t s = g->nodes[from].scope; s != retained; s = g->scopes[s].parent) {
        const WindCfgScope *scope = &g->scopes[s];
        if (scope->registrations == NONE) continue;
        for (size_t r = scope->registrations; r != NONE; r = g->nodes[r].next_registration)
            visit(g->nodes[r].cleanup, context);
        if (g->hosted && !unwinding) edge(g, from, scope->handler, 1, visit, context);
    }
}

void wind_cfg_successors(const WindCfg *g, size_t from, WindCfgVisit visit, void *context) {
    const WindCfgNode *n = &g->nodes[from];
    edge(g, from, n->next, 0, visit, context);
    edge(g, from, n->otherwise, 0, visit, context);
    edge(g, from, n->thrown, 1, visit, context);
}

void wind_cfg_destroy(WindCfg *g) {
    free(g->nodes);
    free(g->scopes);
    *g = (WindCfg){0};
}
