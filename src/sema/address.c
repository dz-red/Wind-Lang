// SPDX-License-Identifier: GPL-3.0-only

#include <stdlib.h>
#include <string.h>

#include "sema/address.h"
#include "sema/expression.h"

WindAddressEffects wind_address_call_effects(const Program *p, const WindCallPlan *plan) {
    WindAddressEffects effects = {0};
    int cursor = 0;
    const Stmt *impl;
    while ((impl = wind_next_call_target(p, plan, &cursor))) {
        effects.result |= impl->as.func.address_result;
        effects.capture |= impl->as.func.address_capture;
    }
    return effects;
}

static SymbolId root(const Expr *e) {
    return e && e->place.root ? e->place.root->symbol : 0;
}

static uint64_t origin(const Program *p, const Expr *e, const uint64_t *slots, SymbolId self) {
    if (!e) return 0;
    switch (e->kind) {
        case EX_GROUP: return origin(p, e->as.group.inner, slots, self);
        case EX_IDENT: case EX_TYPED: return slots[e->symbol];
        case EX_DOT: return e->symbol ? slots[e->symbol] : origin(p, e->as.dot.obj, slots, self);
        case EX_STRUCT: {
            uint64_t mask = 0;
            for (int i = 0; i < e->as.structure.n; i++) mask |= origin(p, e->as.structure.values[i], slots, self);
            return mask;
        }
        case EX_CALL: {
            if (e->call_plan.form == WIND_CALL_ADDR) {
                const Expr *base = e->as.call.args[0]->place.root;
                if (base->kind == EX_CALL && base->call_plan.form == WIND_CALL_DEREF)
                    return origin(p, base->as.call.args[0], slots, self);
                if (base->field.reference) return origin(p, base->as.dot.obj, slots, self);
                return self && base->symbol == self ? WIND_ADDRESS_SELF : 0;
            }
            if (!e->call_plan.target) return 0;
            uint64_t deps = wind_address_call_effects(p, &e->call_plan).result, mask = 0;
            for (int i = 0; i < e->as.call.nargs; i++)
                if (deps == UINT64_MAX || (i < 63 && (deps & (UINT64_C(1) << i))))
                    mask |= origin(p, e->as.call.args[i], slots, self);
            if (deps & WIND_ADDRESS_SELF)
                mask |= e->call_plan.form == WIND_CALL_SUPER && self ? slots[self] : origin(p, e->call_plan.receiver, slots, self);
            return mask;
        }
        default: return 0;
    }
}

static void add(uint64_t *slot, uint64_t mask, int *changed) {
    if (mask & ~*slot) {
        *slot |= mask;
        *changed = 1;
    }
}

static void effects(const Program *p, const Expr *e, uint64_t *slots, SymbolId self, int *changed) {
    if (!e) return;
    switch (e->kind) {
        case EX_GROUP: effects(p, e->as.group.inner, slots, self, changed); break;
        case EX_DOT: effects(p, e->as.dot.obj, slots, self, changed); break;
        case EX_INDEX:
            effects(p, e->as.index.coll, slots, self, changed);
            effects(p, e->as.index.idx, slots, self, changed);
            break;
        case EX_UNARY: effects(p, e->as.unary.e, slots, self, changed); break;
        case EX_BINARY:
            effects(p, e->as.binary.l, slots, self, changed);
            effects(p, e->as.binary.r, slots, self, changed);
            break;
        case EX_STRUCT:
            for (int i = 0; i < e->as.structure.n; i++) effects(p, e->as.structure.values[i], slots, self, changed);
            break;
        case EX_CALL: {
            effects(p, e->as.call.callee, slots, self, changed);
            for (int i = 0; i < e->as.call.nargs; i++) effects(p, e->as.call.args[i], slots, self, changed);
            SymbolId target = e->call_plan.form == WIND_CALL_SUPER ? self : root(e->call_plan.receiver);
            if (!target) break;
            uint64_t capture = wind_address_call_effects(p, &e->call_plan).capture;
            for (int i = 0; i < e->as.call.nargs; i++)
                if (capture == UINT64_MAX || (i < 63 && (capture & (UINT64_C(1) << i))))
                    add(&slots[target], origin(p, e->as.call.args[i], slots, self), changed);
            break;
        }
        default: break;
    }
}

static void walk(const Program *p, const Block *b, uint64_t *slots, SymbolId self, uint64_t *result, int *changed) {
    for (int i = 0; i < b->n; i++) {
        const Stmt *s = b->items[i];
        switch (s->kind) {
            case ST_VAR_DECL:
                effects(p, s->as.decl.init, slots, self, changed);
                add(&slots[s->symbol], origin(p, s->as.decl.init, slots, self), changed);
                break;
            case ST_ASSIGN: {
                effects(p, s->as.assign.target, slots, self, changed);
                effects(p, s->as.assign.value, slots, self, changed);
                SymbolId slot = root(s->as.assign.target);
                if (slot) add(&slots[slot], origin(p, s->as.assign.value, slots, self), changed);
                break;
            }
            case ST_RETURN:
                effects(p, s->as.ret.value, slots, self, changed);
                add(result, origin(p, s->as.ret.value, slots, self), changed);
                break;
            case ST_EXPR: effects(p, s->as.expr.expr, slots, self, changed); break;
            case ST_IF:
                for (int j = 0; j < s->as.iff.nclauses; j++) {
                    effects(p, s->as.iff.clauses[j].cond, slots, self, changed);
                    walk(p, &s->as.iff.clauses[j].body, slots, self, result, changed);
                }
                if (s->as.iff.has_else) walk(p, &s->as.iff.else_b, slots, self, result, changed);
                break;
            case ST_WHILE: effects(p, s->as.whilel.cond, slots, self, changed); walk(p, &s->as.whilel.body, slots, self, result, changed); break;
            case ST_REPEAT: effects(p, s->as.repeatl.count, slots, self, changed); walk(p, &s->as.repeatl.body, slots, self, result, changed); break;
            case ST_DEFER: walk(p, &s->as.defer.body, slots, self, result, changed); break;
            case ST_FOR:
                effects(p, s->as.forr.from, slots, self, changed);
                effects(p, s->as.forr.to, slots, self, changed);
                walk(p, &s->as.forr.body, slots, self, result, changed);
                break;
            default: break;
        }
    }
}

void wind_summarize_addresses(Program *p, SymbolId last) {
    uint64_t *slots = calloc((size_t)last + 1, sizeof *slots);
    if (!slots) { perror("allocate address provenance"); exit(1); }
    for (int i = 0; i < p->body.n; i++) {
        Stmt *f = p->body.items[i];
        if (f->kind == ST_FUNC && (f->as.func.linkage == WIND_FUNC_EXTERN || f->as.func.nparams > 63)) {
            f->as.func.address_result = UINT64_MAX;
            f->as.func.address_capture = UINT64_MAX;
        }
    }
    int changed;
    do {
        changed = 0;
        for (int i = 0; i < p->body.n; i++) {
            Stmt *f = p->body.items[i];
            if (f->kind != ST_FUNC || f->as.func.address_result == UINT64_MAX) continue;
            if (f->as.func.self_symbol) slots[f->as.func.self_symbol] |= WIND_ADDRESS_SELF;
            for (int j = 0; j < f->as.func.nparams; j++) slots[f->as.func.params[j].symbol] |= UINT64_C(1) << j;
            walk(p, &f->as.func.body, slots, f->as.func.self_symbol, &f->as.func.address_result, &changed);
            if (f->as.func.self_symbol)
                add(&f->as.func.address_capture, slots[f->as.func.self_symbol] & ~WIND_ADDRESS_SELF, &changed);
        }
    } while (changed);
    free(slots);
}
