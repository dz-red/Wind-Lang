// SPDX-License-Identifier: GPL-3.0-only
#include "sema/escape.h"
#include "sema/nominal.h"
#include "sema/operands.h"

static int plain_scalar(TypeId type) {
    return type == WT_INT || type == WT_FRAC || type == WT_BOOL || wind_is_fixed_integer(type);
}

static const Expr *ungroup(const Expr *e) {
    while (e && e->kind == EX_GROUP) e = e->as.group.inner;
    return e;
}

static int scalar_field(const Expr *e) {
    return e && e->kind == EX_DOT && e->field.reference &&
           e->resolved_view.ck == CK_SCALAR && plain_scalar(e->resolved_type);
}

static int scalar_input(const Expr *value, const Stmt *constructor) {
    const Expr *e = ungroup(value);
    if (!plain_scalar(e->resolved_type)) return 0;
    if (e->kind == EX_INT || e->kind == EX_FRAC) return 1;
    if (e->kind != EX_IDENT && e->kind != EX_TYPED) return 0;
    for (int i = 0; i < constructor->as.func.nparams; ++i)
        if (e->symbol == constructor->as.func.params[i].symbol) return 1;
    return 0;
}

static int private_constructor(const Stmt *constructor, const WindStruct *object) {
    if (!constructor || !constructor->as.func.constructor || !constructor->as.func.object_receiver ||
        constructor->as.func.owner_type != object->id || !constructor->as.func.self_symbol) return 0;
    const Block *body = &constructor->as.func.body;
    if (body->n < 2) return 0;
    const Stmt *result = body->items[body->n - 1];
    if (result->kind != ST_RETURN || !result->as.ret.constructor_result ||
        result->as.ret.value->symbol != constructor->as.func.self_symbol) return 0;
    for (int i = 1; i < body->n - 1; ++i) {
        const Stmt *s = body->items[i];
        if (s->kind != ST_ASSIGN || s->as.assign.op != TK_ASSIGN) return 0;
        const Expr *field = ungroup(s->as.assign.target);
        if (!scalar_field(field) || ungroup(field->as.dot.obj)->symbol != constructor->as.func.self_symbol ||
            !scalar_input(s->as.assign.value, constructor)) return 0;
    }
    return 1;
}

typedef struct {
    SymbolId symbol;
    int escaped, opaque_use;
} EscapeWalk;

static void check_use(const Expr *e, void *context) {
    EscapeWalk *walk = context;
    if (!e || walk->escaped) return;
    if (!walk->opaque_use && scalar_field(e)) {
        const Expr *owner = ungroup(e->as.dot.obj);
        if ((owner->kind == EX_IDENT || owner->kind == EX_TYPED) && owner->symbol == walk->symbol) return;
    }
    if (e->symbol == walk->symbol) walk->escaped = 1;
    wind_visit_operands(e, check_use, context);
}

static int escapes(const WindCfg *g, const WindDeferPlan *defer, size_t candidate) {
    for (size_t i = 0; i < defer->site_count; ++i)
        for (size_t j = 0; j < defer->sites[i].count; ++j)
            if (defer->sites[i].captures[j] == candidate) return 1;
    EscapeWalk walk = {.symbol = defer->slots[candidate].symbol};
    for (size_t i = 0; i < g->node_count && !walk.escaped; ++i) {
        const WindCfgNode *n = &g->nodes[i];
        walk.opaque_use = n->effects & (WIND_CFG_ALIAS | WIND_CFG_FOREIGN | WIND_CFG_DISPATCH);
        check_use(n->expression, &walk);
    }
    return walk.escaped;
}

void wind_escape_build(WindEscape *plan, const WindCfg *g, const WindDeferPlan *defer, const Program *program) {
    *plan = (WindEscape){0};
    for (size_t i = 0; i < g->node_count; ++i)
        if (g->nodes[i].kind == WIND_CFG_CATCH) return;
    unsigned checked = 0;
    for (size_t i = 0; i < defer->slot_count && checked < WIND_STACK_SITES; ++i) {
        const WindDeferSlot *slot = &defer->slots[i];
        const Stmt *s = slot->statement;
        if (!s || s->kind != ST_VAR_DECL || slot->view.ck != CK_SCALAR || slot->view.elem >= 0) continue;
        const Expr *init = ungroup(s->as.decl.init);
        if (!init || init->kind != EX_CALL || init->call_plan.form != WIND_CALL_OBJECT_NEW ||
            init->resolved_type != slot->view.elem) continue;
        const WindStruct *object = wind_nominal_by_id(program, slot->view.elem);
        if (!object || object->kind != WIND_NOMINAL_CLASS || object->base != WT_UNKNOWN || object->nfields > 8) continue;
        int scalar = 1;
        for (int field = 0; field < object->nfields; ++field) scalar &= plain_scalar(object->fields[field].resolved);
        if (!scalar || !private_constructor(init->call_plan.target, object)) continue;
        ++checked;
        if (!escapes(g, defer, i))
            plan->stack[plan->count++] = s;
    }
}

int wind_escape_on_stack(const WindEscape *plan, const Stmt *declaration) {
    for (size_t i = 0; i < plan->count; ++i)
        if (plan->stack[i] == declaration) return 1;
    return 0;
}
