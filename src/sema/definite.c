// SPDX-License-Identifier: GPL-3.0-only

#include <stdlib.h>
#include <string.h>

#include "common/fixedint.h"
#include "sema/definite.h"
#include "sema/expression.h"
#include "sema/nominal.h"

typedef struct { unsigned char *set; int live; } State;
typedef struct { State *caught, *broken, *continued; } Edges;
typedef struct { size_t start, width; } Place;
typedef struct StartupCall {
    const Stmt *function;
    const struct StartupCall *parent;
} StartupCall;
typedef struct {
    const Stmt **decls;
    const Program *program;
    size_t count, cap;
    const WindSource *source;
    WindDiagnostics *diags;
    WindRange interpolation;
    const StartupCall *calls;
    int failed, startup;
    const Stmt *constructor_self;
    int returning_self;
    int in_super_arguments;
} Analysis;

static State state(const Analysis *a, int live) {
    State s = {calloc(a->count ? a->count : 1, 1), live};
    if (!s.set) { perror("calloc"); exit(1); }
    return s;
}

static State copy(const Analysis *a, State input) {
    State s = state(a, input.live);
    memcpy(s.set, input.set, a->count);
    return s;
}

static void join(const Analysis *a, State *into, State from) {
    if (!into || !from.live) return;
    if (!into->live) memcpy(into->set, from.set, a->count);
    else for (size_t i = 0; i < a->count; i++) into->set[i] &= from.set[i];
    into->live = 1;
}

static size_t width(const Analysis *a, TypeId type) {
    const WindStruct *s = wind_struct_by_id(a->program, type);
    return s ? s->leaves : 1;
}

static size_t decl_width(const Analysis *a, const Stmt *s) {
    if (s == a->constructor_self) return wind_nominal_by_id(a->program, s->as.decl.dtype.nominal)->leaves;
    return s->as.decl.dtype.kind == DT_SCALAR ? width(a, s->as.decl.dtype.nominal) : 1;
}

static size_t index_of(const Analysis *a, SymbolId id) {
    if (id) for (size_t i = 0; i < a->count; i++)
        if (a->decls[i]->symbol == id)
            return i;
    return a->count;
}

static void track(Analysis *a, const Stmt *s) {
    if ((s->as.decl.init && !s->as.decl.is_global) || s->as.decl.dtype.kind == DT_ARRAY || !s->symbol) return;
    size_t n = decl_width(a, s);
    if (a->count + n > a->cap) {
        a->cap = a->cap ? a->cap * 2 : 16;
        if (a->cap < a->count + n) a->cap = a->count + n;
        const Stmt **items = realloc(a->decls, a->cap * sizeof *items);
        if (!items) { perror("realloc"); exit(1); }
        a->decls = items;
    }
    for (size_t i = 0; i < n; i++) a->decls[a->count++] = s;
}

static void collect(Analysis *a, const Block *b) {
    for (int i = 0; i < b->n; i++) {
        const Stmt *s = b->items[i];
        switch (s->kind) {
            case ST_VAR_DECL: if (!s->as.decl.is_global) track(a, s); break;
            case ST_IF:
                for (int j = 0; j < s->as.iff.nclauses; j++) collect(a, &s->as.iff.clauses[j].body);
                if (s->as.iff.has_else) collect(a, &s->as.iff.else_b);
                break;
            case ST_WHILE: collect(a, &s->as.whilel.body); break;
            case ST_FOR: collect(a, &s->as.forr.body); break;
            case ST_REPEAT: collect(a, &s->as.repeatl.body); break;
            case ST_LOOP: collect(a, &s->as.loopl.body); break;
            case ST_TRY: collect(a, &s->as.tryc.body); collect(a, &s->as.tryc.catch_b); break;
            default: break;
        }
    }
}

static Place place(const Analysis *a, const Expr *e) {
    while (e->kind == EX_GROUP) e = e->as.group.inner;
    if (e->place.kind == WIND_PLACE_FIELD && e->field.owner < 0) {
        Place base = place(a, e->as.dot.obj);
        if (!base.width) return base;
        const WindStruct *s = wind_nominal_by_id(a->program, e->field.owner);
        if (e->field.reference && (!a->constructor_self || a->constructor_self->as.decl.dtype.nominal != s->id ||
            a->decls[base.start] != a->constructor_self)) return (Place){0};
        for (int i = 0; i < e->field.slot; i++) base.start += width(a, s->fields[i].resolved);
        return (Place){base.start, width(a, e->resolved_type)};
    }
    if (e->place.kind != WIND_PLACE_SLOT) return (Place){0};
    size_t j = index_of(a, e->symbol);
    return j == a->count ? (Place){0} : (Place){j, decl_width(a, a->decls[j])};
}

static int truth(const Expr *e) {
    while (e->kind == EX_GROUP) e = e->as.group.inner;
    if (e->kind == EX_INT && e->integer.is_bool) return (int)e->as.ival;
    if (e->kind == EX_BINARY && (e->as.binary.op == TK_AND || e->as.binary.op == TK_OR)) {
        int decisive = e->as.binary.op == TK_OR;
        int left = truth(e->as.binary.l);
        if (left == decisive) return decisive;
        int right = truth(e->as.binary.r);
        if (right == decisive) return decisive;
        if (left >= 0 && right >= 0) return !decisive;
    }
    return -1;
}

static int count_literal(const Expr *e, int64_t *n) {
    const Expr *digits;
    int negative;
    return wind_integer_literal(e, &digits, &negative) && wind_integer_value(WT_INT, digits, negative, n);
}

static void check_read(Analysis *a, State s, size_t j, int line, int col) {
    if (!a->failed && j != a->count && !s.set[j]) {
        const Stmt *decl = a->decls[j];
        const char *name = decl->as.decl.name;
        char message[256];
        snprintf(message, sizeof message, a->startup && decl->as.decl.is_global && decl->as.decl.init ?
            "global '%.125s' may be read before initialization (cyclic or forward dependency)" :
            "variable '%.160s' may be read before initialization", name);
        wind_diag_emit(a->diags, &(WindDiagnostic){
            .code = WD_UNINITIALIZED, .source = a->source, .message = message,
            .primary = a->interpolation.line ? a->interpolation : (WindRange){line, col, line, col + 1},
        });
        a->failed = 1;
    }
}

static void block(Analysis *a, State *s, Edges edges, const Block *b);

static void startup_call(Analysis *a, State s, const Stmt *f) {
    if (!a->startup || !f || a->failed) return;
    for (const StartupCall *frame = a->calls; frame; frame = frame->parent)
        if (frame->function == f) return;
    StartupCall frame = {f, a->calls};
    const WindSource *old = a->source;
    WindRange old_range = a->interpolation;
    a->calls = &frame;
    if (f->source) a->source = f->source;
    a->interpolation = (WindRange){0};
    const Stmt *old_self = a->constructor_self;
    int old_super_arguments = a->in_super_arguments, old_returning_self = a->returning_self;
    a->constructor_self = f->as.func.constructor && f->as.func.object_receiver ? f->as.func.body.items[0] : NULL;
    a->in_super_arguments = a->returning_self = 0;
    State work = copy(a, s);
    block(a, &work, (Edges){0}, &f->as.func.body);
    free(work.set);
    a->interpolation = old_range;
    a->constructor_self = old_self;
    a->in_super_arguments = old_super_arguments;
    a->returning_self = old_returning_self;
    a->source = old;
    a->calls = frame.parent;
}

static void read_expr(Analysis *a, State s, Edges edges, const Expr *e) {
    if (!e || !s.live || a->failed) return;
    if (a->constructor_self && e->symbol && e->symbol == a->constructor_self->symbol && !a->returning_self) {
        wind_diag_emit(a->diags, &(WindDiagnostic){.code = WD_UNINITIALIZED, .source = a->source,
            .primary = {e->line, e->col, e->line, e->col + 1}, .message = "self cannot escape or be used as a receiver during construction"});
        a->failed = 1;
        return;
    }
    if (a->in_super_arguments && e->field.reference && e->kind == EX_DOT) {
        const Expr *obj = e->as.dot.obj;
        while (obj->kind == EX_GROUP) obj = obj->as.group.inner;
        if (a->constructor_self && obj->symbol == a->constructor_self->symbol) {
            read_expr(a, s, edges, obj);
            return;
        }
    }
    Place p = place(a, e);
    if (p.width) {
        for (size_t j = 0; j < p.width && !a->failed; j++) check_read(a, s, p.start + j, e->line, e->col);
        return;
    }
    switch (e->kind) {
        case EX_GROUP: read_expr(a, s, edges, e->as.group.inner); break;
        case EX_UNARY: read_expr(a, s, edges, e->as.unary.e); break;
        case EX_BINARY: {
            read_expr(a, s, edges, e->as.binary.l);
            int left = truth(e->as.binary.l);
            if (!((e->as.binary.op == TK_AND && left == 0) || (e->as.binary.op == TK_OR && left == 1)))
                read_expr(a, s, edges, e->as.binary.r);
            break;
        }
        case EX_DOT: {
            const Expr *receiver = e->as.dot.obj;
            while (receiver->kind == EX_GROUP) receiver = receiver->as.group.inner;
            if (!e->field.reference || !a->constructor_self || receiver->symbol != a->constructor_self->symbol)
                read_expr(a, s, edges, e->as.dot.obj);
            break;
        }
        case EX_INDEX:
            read_expr(a, s, edges, e->as.index.coll);
            read_expr(a, s, edges, e->as.index.idx);
            break;
        case EX_CALL: {
            read_expr(a, s, edges, e->call_plan.receiver ? e->call_plan.receiver : e->as.call.callee);
            int old = a->in_super_arguments;
            if (e->call_plan.form == WIND_CALL_SUPER && e->call_plan.target->as.func.constructor) a->in_super_arguments = 1;
            for (int i = 0; i < e->as.call.nargs; i++) read_expr(a, s, edges, e->as.call.args[i]);
            a->in_super_arguments = old;
            if (a->startup) {
                int cursor = 0;
                const Stmt *impl;
                while (!a->failed && (impl = wind_next_call_target(a->program, &e->call_plan, &cursor)))
                    startup_call(a, s, impl);
            }
            for (int i = 0; i < e->as.call.nargs; i++) {
                const Expr *arg = e->as.call.args[i];
                if (arg->kind == EX_IDENT) startup_call(a, s, arg->call_plan.target);
            }
            join(a, edges.caught, s);
            break;
        }
        case EX_INTERP: {
            WindRange old = a->interpolation;
            for (int i = 0; i < e->as.interp.n; i++) {
                if (!old.line) a->interpolation = e->as.interp.ranges[i];
                read_expr(a, s, edges, e->as.interp.exprs[i]);
            }
            a->interpolation = old;
            break;
        }
        case EX_LIST:
            for (int i = 0; i < e->as.list.n; i++) read_expr(a, s, edges, e->as.list.items[i]);
            break;
        case EX_STRUCT:
            for (int i = 0; i < e->as.structure.n; i++) read_expr(a, s, edges, e->as.structure.values[i]);
            break;
        case EX_DICT:
            for (int i = 0; i < e->as.dict.n; i++) {
                read_expr(a, s, edges, e->as.dict.keys[i]);
                read_expr(a, s, edges, e->as.dict.vals[i]);
            }
            break;
        default: break;
    }
}

static void branch(Analysis *a, State *s, Edges edges, const Stmt *st) {
    State out = state(a, 0);
    for (int i = 0; s->live && i < st->as.iff.nclauses; i++) {
        IfClause clause = st->as.iff.clauses[i];
        read_expr(a, *s, edges, clause.cond);
        int condition = truth(clause.cond);
        if (condition != 0) {
            State next = copy(a, *s);
            block(a, &next, edges, &clause.body);
            join(a, &out, next);
            free(next.set);
        }
        if (condition == 1) s->live = 0;
    }
    if (st->as.iff.has_else) block(a, s, edges, &st->as.iff.else_b);
    join(a, &out, *s);
    free(s->set);
    *s = out;
}

static void loop(Analysis *a, State *s, Edges edges, const Block *body,
                 int enters, int can_skip, int can_finish_iteration) {
    if (!enters) return;
    State work = copy(a, *s), exits = state(a, 0), next = state(a, 0);
    block(a, &work, (Edges){edges.caught, &exits, &next}, body);
    if (can_skip) join(a, &exits, *s);
    if (can_finish_iteration) {
        join(a, &exits, work);
        join(a, &exits, next);
    }
    free(work.set);
    free(next.set);
    free(s->set);
    *s = exits;
}

static void block(Analysis *a, State *s, Edges edges, const Block *b) {
    for (int i = 0; i < b->n && s->live && !a->failed; i++) {
        const Stmt *st = b->items[i];
        const WindSource *old = a->source;
        if (st->source) a->source = st->source;
        switch (st->kind) {
            case ST_VAR_DECL:
                if (!st->as.decl.is_global) {
                    read_expr(a, *s, edges, st->as.decl.init);
                    size_t j = index_of(a, st->symbol);
                    if (j != a->count) memset(s->set + j, st == a->constructor_self &&
                        !wind_nominal_by_id(a->program, st->as.decl.dtype.nominal)->nfields, decl_width(a, st));
                }
                break;
            case ST_ASSIGN: {
                const Expr *target = st->as.assign.target;
                Place p = place(a, target);
                if (!p.width || st->as.assign.op != TK_ASSIGN) read_expr(a, *s, edges, target);
                read_expr(a, *s, edges, st->as.assign.value);
                if (p.width) memset(s->set + p.start, 1, p.width);
                break;
            }
            case ST_IF: branch(a, s, edges, st); break;
            case ST_WHILE: {
                read_expr(a, *s, edges, st->as.whilel.cond);
                int cond = truth(st->as.whilel.cond);
                loop(a, s, edges, &st->as.whilel.body, cond != 0, cond != 1, cond != 1);
                break;
            }
            case ST_REPEAT: {
                read_expr(a, *s, edges, st->as.repeatl.count);
                int64_t n;
                int known = count_literal(st->as.repeatl.count, &n);
                loop(a, s, edges, &st->as.repeatl.body, !known || n > 0, !known, 1);
                break;
            }
            case ST_FOR: {
                read_expr(a, *s, edges, st->as.forr.from);
                read_expr(a, *s, edges, st->as.forr.to);
                int64_t from, to;
                int known = count_literal(st->as.forr.from, &from) && count_literal(st->as.forr.to, &to);
                loop(a, s, edges, &st->as.forr.body, !known || from < to, !known, 1);
                break;
            }
            case ST_LOOP:
                read_expr(a, *s, edges, st->as.loopl.coll);
                loop(a, s, edges, &st->as.loopl.body, 1, 1, 1);
                break;
            case ST_TRY: {
                State caught = state(a, 0);
                block(a, s, (Edges){&caught, edges.broken, edges.continued}, &st->as.tryc.body);
                block(a, &caught, edges, &st->as.tryc.catch_b);
                join(a, s, caught);
                free(caught.set);
                break;
            }
            case ST_BREAK: join(a, edges.broken, *s); s->live = 0; break;
            case ST_CONTINUE: join(a, edges.continued, *s); s->live = 0; break;
            case ST_RETURN:
                a->returning_self = st->as.ret.constructor_result;
                read_expr(a, *s, edges, st->as.ret.value);
                a->returning_self = 0;
                s->live = 0;
                break;
            case ST_THROW:
                read_expr(a, *s, edges, st->as.throwc.value);
                join(a, edges.caught, *s);
                s->live = 0;
                break;
            case ST_EXPR: read_expr(a, *s, edges, st->as.expr.expr); break;
            case ST_OUTPUT: read_expr(a, *s, edges, st->as.output.value); break;
            case ST_HTTP_SERVE:
                read_expr(a, *s, edges, st->as.serve.port);
                for (int j = 0; j < st->as.serve.nroutes; j++) {
                    read_expr(a, *s, edges, st->as.serve.routes[j].path);
                    read_expr(a, *s, edges, st->as.serve.routes[j].handler);
                }
                break;
            default: break;
        }
        a->source = old;
    }
}

int wind_check_definite(const Program *p, const WindSource *source, WindDiagnostics *diags, int freestanding) {
    Analysis a = {.source = source, .diags = diags, .program = p};
    for (int i = 0; i < p->body.n; i++) {
        const Stmt *s = p->body.items[i];
        if (s->kind == ST_VAR_DECL && s->as.decl.is_global) track(&a, s);
    }
    size_t globals = a.count;
    for (int i = 0; i < p->body.n && !a.failed; i++) {
        const Stmt *f = p->body.items[i];
        if (f->kind != ST_FUNC || f->as.func.linkage == WIND_FUNC_EXTERN) continue;
        a.constructor_self = f->as.func.constructor && f->as.func.object_receiver ? f->as.func.body.items[0] : NULL;
        collect(&a, &f->as.func.body);
        if (a.count) {
            State entry = state(&a, 1);
            for (size_t j = 0; j < globals; j++) entry.set[j] = a.decls[j]->as.decl.init != NULL;
            a.source = f->source ? f->source : source;
            block(&a, &entry, (Edges){0}, &f->as.func.body);
            free(entry.set);
        }
        a.count = globals;
    }
    if (!a.failed && !freestanding) {
        a.constructor_self = NULL;
        a.source = source;
        collect(&a, &p->body);
        if (a.count) {
            State entry = state(&a, 1);
            a.startup = 1;
            for (int i = 0; i < p->nglobals && !a.failed; i++) {
                const Stmt *s = p->globals[i];
                a.source = s->source ? s->source : source;
                read_expr(&a, entry, (Edges){0}, s->as.decl.init);
                size_t j = index_of(&a, s->symbol);
                if (j != a.count && s->as.decl.init) memset(entry.set + j, 1, decl_width(&a, s));
            }
            a.startup = 0;
            a.source = source;
            block(&a, &entry, (Edges){0}, &p->body);
            free(entry.set);
        }
    }
    free(a.decls);
    return !a.failed;
}
