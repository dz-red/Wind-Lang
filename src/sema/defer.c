// SPDX-License-Identifier: GPL-3.0-only
#include "sema/defer.h"
#include "sema/expression.h"
#include "sema/operands.h"
#include <stdlib.h>

typedef struct CaptureFrame {
    const struct CaptureFrame *outer;
    size_t site;
    size_t local_begin;
} CaptureFrame;

static void *grow(void *old, size_t *capacity, size_t stride) {
    if (*capacity > SIZE_MAX / stride / 2) { fputs("defer plan is too large\n", stderr); exit(1); }
    size_t n = *capacity ? *capacity * 2 : 16;
    void *result = realloc(old, n * stride);
    if (!result) { perror("allocate defer plan"); exit(1); }
    *capacity = n;
    return result;
}

static void add_slot(WindDeferPlan *p, WindDeferSlot slot) {
    if (!slot.symbol) return;
    if (p->slot_count == p->slot_capacity)
        p->slots = grow(p->slots, &p->slot_capacity, sizeof *p->slots);
    p->slots[p->slot_count++] = slot;
}

static void capture(WindDeferPlan *p, const CaptureFrame *frame, const Expr *e) {
    if (!frame || !e->symbol || e->global_slot) return;
    size_t i = p->slot_count;
    while (i && p->slots[i - 1].symbol != e->symbol) --i;
    if (!i) return;
    --i;
    for (; frame && i < frame->local_begin; frame = frame->outer) {
        WindDeferSite *site = &p->sites[frame->site];
        size_t j = 0;
        while (j < site->count && site->captures[j] != i) ++j;
        if (j != site->count) continue;
        if (site->count == site->capacity)
            site->captures = grow(site->captures, &site->capacity, sizeof *site->captures);
        site->captures[site->count++] = i;
        if (site->statement->as.defer.function_scope && p->slots[i].statement)
            p->slots[i].extended = 1;
    }
}

typedef struct { WindDeferPlan *plan; const CaptureFrame *frame; } CaptureWalk;

static void capture_expr(const Expr *e, void *context) {
    if (!e) return;
    CaptureWalk *walk = context;
    capture(walk->plan, walk->frame, e);
    wind_visit_operands(e, capture_expr, context);
}

static void expr(WindDeferPlan *p, const CaptureFrame *f, const Expr *e) {
    if (f) capture_expr(e, &(CaptureWalk){p, f});
}

static void block(WindDeferPlan *p, const CaptureFrame *f, const Block *b, int repeated, const Block *function) {
    for (int i = 0; i < b->n; ++i) {
        const Stmt *s = b->items[i];
        switch (s->kind) {
            case ST_VAR_DECL:
                if (!s->as.decl.is_global) {
                    expr(p, f, s->as.decl.init);
                    add_slot(p, (WindDeferSlot){.symbol = s->symbol, .statement = s,
                        .owner = b == function ? NULL : b, .type = s->scalar_type,
                        .view = s->as.decl.view, .count = s->scalar_count, .repeated = repeated});
                }
                break;
            case ST_DEFER: {
                if (p->site_count == p->site_capacity)
                    p->sites = grow(p->sites, &p->site_capacity, sizeof *p->sites);
                size_t id = p->site_count++;
                p->sites[id] = (WindDeferSite){.statement = s, .owner = b, .repeated = repeated};
                CaptureFrame inner = {f, id, p->slot_count};
                block(p, &inner, &s->as.defer.body, repeated, function);
                break;
            }
            case ST_IF:
                for (int j = 0; j < s->as.iff.nclauses; ++j) {
                    expr(p, f, s->as.iff.clauses[j].cond);
                    block(p, f, &s->as.iff.clauses[j].body, repeated, function);
                }
                if (s->as.iff.has_else) block(p, f, &s->as.iff.else_b, repeated, function);
                break;
            case ST_WHILE:
                expr(p, f, s->as.whilel.cond);
                block(p, f, &s->as.whilel.body, 1, function);
                break;
            case ST_REPEAT: {
                int64_t n;
                expr(p, f, s->as.repeatl.count);
                block(p, f, &s->as.repeatl.body,
                      repeated || !wind_constant_integer(s->as.repeatl.count, &n) || n > 1, function);
                break;
            }
            case ST_FOR: {
                int64_t from, to;
                expr(p, f, s->as.forr.from); expr(p, f, s->as.forr.to);
                int multiple = repeated || !wind_constant_integer(s->as.forr.from, &from) ||
                               !wind_constant_integer(s->as.forr.to, &to) || to - from > 1;
                add_slot(p, (WindDeferSlot){.symbol = s->symbol, .statement = s, .owner = &s->as.forr.body,
                    .type = WT_INT, .view = {CK_SCALAR, WT_INT}, .repeated = multiple});
                block(p, f, &s->as.forr.body, multiple, function);
                break;
            }
            case ST_LOCK: case ST_LOOP: {
                const Expr *coll = s->as.loopl.coll;
                expr(p, f, coll);
                TypeId element = s->kind == ST_LOCK ? s->scalar_type : coll->resolved_view.ck == CK_DICT ? coll->resolved_view.key : coll->resolved_view.elem;
                add_slot(p, (WindDeferSlot){.symbol = s->symbol, .statement = s, .owner = &s->as.loopl.body,
                    .type = element, .view = {CK_SCALAR, element}, .repeated = 1});
                block(p, f, &s->as.loopl.body, 1, function);
                break;
            }
            case ST_TRY:
                block(p, f, &s->as.tryc.body, repeated, function);
                add_slot(p, (WindDeferSlot){.symbol = s->symbol, .statement = s, .owner = &s->as.tryc.catch_b,
                    .type = WT_STR, .view = {CK_SCALAR, WT_STR}, .repeated = repeated});
                block(p, f, &s->as.tryc.catch_b, repeated, function);
                break;
            case ST_ASSIGN: expr(p, f, s->as.assign.target); expr(p, f, s->as.assign.value); break;
            case ST_RETURN: expr(p, f, s->as.ret.value); break;
            case ST_THROW: expr(p, f, s->as.throwc.value); break;
            case ST_EXPR: expr(p, f, s->as.expr.expr); break;
            case ST_HTTP_SERVE:
                expr(p, f, s->as.serve.port);
                for (int j = 0; j < s->as.serve.nroutes; ++j) {
                    expr(p, f, s->as.serve.routes[j].path); expr(p, f, s->as.serve.routes[j].handler);
                }
                break;
            default: break;
        }
    }
}

void wind_plan_defer(WindDeferPlan *p, const Block *body, const Stmt *function) {
    *p = (WindDeferPlan){0};
    if (function) {
        if (!function->as.func.constructor)
            add_slot(p, (WindDeferSlot){.symbol = function->as.func.self_symbol,
                .type = function->as.func.owner_type, .view = {CK_SCALAR, function->as.func.owner_type}});
        for (int i = 0; i < function->as.func.nparams; ++i) {
            const Param *param = &function->as.func.params[i];
            add_slot(p, (WindDeferSlot){.symbol = param->symbol, .type = param->resolved,
                .view = {CK_SCALAR, param->resolved}});
        }
    }
    block(p, NULL, body, 0, body);
    if (function && function->as.func.constructor && function->as.func.object_receiver)
        for (size_t i = 0; i < p->slot_count; ++i)
            if (p->slots[i].symbol == function->as.func.self_symbol) p->slots[i].extended = 0;
}

void wind_defer_plan_destroy(WindDeferPlan *p) {
    for (size_t i = 0; i < p->site_count; ++i) free(p->sites[i].captures);
    free(p->slots);
    free(p->sites);
    *p = (WindDeferPlan){0};
}
