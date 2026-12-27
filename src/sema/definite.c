// SPDX-License-Identifier: GPL-3.0-only

#include <stdlib.h>
#include <string.h>

#include "common/fixedint.h"
#include "sema/definite.h"
#include "sema/expression.h"
#include "sema/nominal.h"

typedef struct Registration {
    const Stmt *statement;
    const struct Registration *previous;
    struct Registration *allocated;
} Registration;
typedef struct State {
    unsigned char *set;
    int live;
    const Registration *pending;
    struct State *next;
} State;
typedef struct Scope Scope;
typedef struct { State *state; const Scope *scope; } Edge;
typedef struct { int returned, thrown, broken; } LoopExit;
typedef struct { Edge caught, broken, continued; Scope *scope; LoopExit *iteration; int cleanup_body; } Edges;
struct Scope {
    const Scope *parent;
    const Block *body;
    Edge caught;
    LoopExit *iteration;
    int reached, registered, function;
};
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
    int failed, startup, freestanding;
    const Stmt *constructor_self;
    int returning_self;
    int in_super_arguments;
    Registration *registrations;
} Analysis;

static State state(const Analysis *a, int live) {
    State s = {.set = calloc(a->count ? a->count : 1, 1), .live = live};
    if (!s.set) { perror("calloc"); exit(1); }
    return s;
}

static State copy(const Analysis *a, State input) {
    State s = state(a, input.live);
    memcpy(s.set, input.set, a->count);
    s.pending = input.pending;
    return s;
}

static void discard(State *s) {
    free(s->set);
    while (s->next) {
        State *next = s->next;
        s->next = next->next;
        free(next->set);
        free(next);
    }
}

static void join(const Analysis *a, State *into, State from) {
    if (!into) return;
    for (const State *p = &from; p; p = p->next) {
        if (!p->live) continue;
        State *path = into;
        while (path->live && path->pending != p->pending) {
            if (!path->next) {
                path->next = malloc(sizeof *path->next);
                if (!path->next) { perror("allocate defer flow path"); exit(1); }
                *path->next = state(a, 0);
            }
            path = path->next;
        }
        if (!path->live) memcpy(path->set, p->set, a->count);
        else for (size_t i = 0; i < a->count; i++) path->set[i] &= p->set[i];
        path->live = 1;
        path->pending = p->pending;
    }
}

static void register_defer(Analysis *a, State *s, const Stmt *statement) {
    for (const Registration *r = a->registrations; r; r = r->allocated)
        if (r->statement == statement && r->previous == s->pending) {
            s->pending = r;
            return;
        }
    Registration *r = malloc(sizeof *r);
    if (!r) { perror("allocate defer flow registration"); exit(1); }
    *r = (Registration){statement, s->pending, a->registrations};
    a->registrations = r;
    s->pending = r;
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
    if ((s->as.decl.init && !s->as.decl.is_global && !s->task_worker && s->as.decl.dtype.base.ownership != WIND_UNIQUE) ||
        s->as.decl.dtype.kind == DT_ARRAY || !s->symbol) return;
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
            case ST_LOCK: case ST_LOOP: collect(a, &s->as.loopl.body); break;
            case ST_TRY: collect(a, &s->as.tryc.body); collect(a, &s->as.tryc.catch_b); break;
            case ST_DEFER: collect(a, &s->as.defer.body); break;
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
        snprintf(message, sizeof message, decl->task_worker ?
            "thread handle '%.160s' may already have been joined" : decl->as.decl.dtype.base.ownership == WIND_UNIQUE ?
            "unique owner '%.160s' may have been moved" : a->startup && decl->as.decl.is_global && decl->as.decl.init ?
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

static void run_action(Analysis *a, const Stmt *s, State *normal, State *thrown) {
    State caught = state(a, 0);
    Edges local = {.caught = {.state = &caught}, .cleanup_body = 1};
    block(a, thrown, local, &s->as.defer.body);
    join(a, thrown, caught);
    discard(&caught);
    caught = state(a, 0);
    block(a, normal, local, &s->as.defer.body);
    join(a, thrown, caught);
    discard(&caught);
}

static void run_block_defers(Analysis *a, const Scope *scope, State *normal, State *thrown) {
    for (int i = scope->reached; i-- > 0 && !a->failed;) {
        const Stmt *s = scope->body->items[i];
        if (s->task_worker) {
            size_t index = index_of(a, s->symbol);
            if (normal->live && index < a->count && normal->set[index]) join(a, thrown, *normal);
            continue;
        }
        if (s->kind != ST_DEFER || s->as.defer.function_scope) continue;
        run_action(a, s, normal, thrown);
    }
}

static void run_defers(Analysis *a, const Scope *scope, State *normal, State *thrown) {
    if (scope->registered) run_block_defers(a, scope, normal, thrown);
    if (scope->function) {
        const Registration *pending = normal->live ? normal->pending : thrown->pending;
        normal->pending = thrown->pending = NULL;
        for (; pending && !a->failed; pending = pending->previous)
            run_action(a, pending->statement, normal, thrown);
    }
}

static void leave_edge(Analysis *a, const Scope *scope, Edge edge, State input, int throwing) {
    if (input.next) {
        State head = input;
        head.next = NULL;
        leave_edge(a, scope, edge, head, throwing);
        leave_edge(a, scope, edge, *input.next, throwing);
        return;
    }
    if (!input.live || a->failed) return;
    while (scope != edge.scope) {
        if (scope->iteration) {
            if (throwing) scope->iteration->thrown = 1;
            else if (!edge.scope) scope->iteration->returned = 1;
        }
        if (scope->registered || (scope->function && input.pending)) break;
        scope = scope->parent;
    }
    if (scope == edge.scope) { join(a, edge.state, input); return; }
    State normal = throwing ? state(a, 0) : copy(a, input);
    State thrown = throwing ? copy(a, input) : state(a, 0);
    run_defers(a, scope, &normal, &thrown);
    leave_edge(a, scope->parent, edge, normal, 0);
    leave_edge(a, scope->parent, throwing ? edge : scope->caught, thrown, 1);
    discard(&normal);
    discard(&thrown);
}

static int observes_exception(Edges edges) {
    if (edges.caught.state) return 1;
    for (const Scope *s = edges.scope; s; s = s->parent) if (s->registered || s->function) return 1;
    return 0;
}

static void may_throw(Analysis *a, Edges edges, State input) {
    if (a->freestanding) return;
    leave_edge(a, edges.scope, edges.caught, input, 1);
}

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
    discard(&work);
    a->interpolation = old_range;
    a->constructor_self = old_self;
    a->in_super_arguments = old_super_arguments;
    a->returning_self = old_returning_self;
    a->source = old;
    a->calls = frame.parent;
}

static void read_expr(Analysis *a, State s, Edges edges, const Expr *e) {
    if (!e || !s.live || a->failed) return;
    if (e->implicit_conversion == WIND_CONVERT_FRAC_TO_INT) may_throw(a, edges, s);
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
        case EX_UNARY: {
            read_expr(a, s, edges, e->as.unary.e);
            int64_t result;
            if (observes_exception(edges) && e->as.unary.op == TK_MINUS && e->resolved_type == WT_INT &&
                !wind_constant_integer(e, &result)) may_throw(a, edges, s);
            break;
        }
        case EX_BINARY: {
            read_expr(a, s, edges, e->as.binary.l);
            int left = truth(e->as.binary.l);
            if (!((e->as.binary.op == TK_AND && left == 0) || (e->as.binary.op == TK_OR && left == 1)))
                read_expr(a, s, edges, e->as.binary.r);
            TokenKind op = e->as.binary.op;
            int64_t result;
            if (observes_exception(edges) && e->resolved_type == WT_INT &&
                (op == TK_PLUS || op == TK_MINUS || op == TK_STAR || op == TK_SLASH || op == TK_MOD) &&
                !wind_constant_integer(e, &result)) may_throw(a, edges, s);
            break;
        }
        case EX_DOT: {
            const Expr *receiver = e->as.dot.obj;
            while (receiver->kind == EX_GROUP) receiver = receiver->as.group.inner;
            if (!e->field.reference || !a->constructor_self || receiver->symbol != a->constructor_self->symbol) {
                read_expr(a, s, edges, e->as.dot.obj);
                if (e->field.reference) may_throw(a, edges, s);
            }
            break;
        }
        case EX_INDEX: {
            read_expr(a, s, edges, e->as.index.coll);
            read_expr(a, s, edges, e->as.index.idx);
            int64_t index;
            if (observes_exception(edges) && e->array_bound && !wind_constant_integer(e->as.index.idx, &index))
                may_throw(a, edges, s);
            break;
        }
        case EX_CALL: {
            if (e->move) {
                const Expr *arg = e->as.call.args[0];
                read_expr(a, s, edges, arg);
                size_t index = index_of(a, arg->symbol);
                if (index < a->count) memset(s.set + index, 0, decl_width(a, a->decls[index]));
                break;
            }
            read_expr(a, s, edges, e->call_plan.receiver ? e->call_plan.receiver : e->as.call.callee);
            if (e->task_worker && !strcmp(e->call_plan.runtime, "wind_task_join")) {
                size_t index = index_of(a, e->call_plan.receiver->symbol);
                if (index < a->count) s.set[index] = 0;
            }
            int old = a->in_super_arguments;
            if (e->call_plan.form == WIND_CALL_SUPER && e->call_plan.target->as.func.constructor) a->in_super_arguments = 1;
            for (int i = 0; i < e->as.call.nargs; i++) read_expr(a, s, edges, e->as.call.args[i]);
            a->in_super_arguments = old;
            if (e->consumed_resource) {
                size_t index = index_of(a, e->consumed_resource);
                if (index < a->count) s.set[index] = 0;
            }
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
            may_throw(a, edges, s);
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
            discard(&next);
        }
        if (condition == 1) s->live = 0;
    }
    if (st->as.iff.has_else) block(a, s, edges, &st->as.iff.else_b);
    join(a, &out, *s);
    discard(s);
    *s = out;
}

static void loop(Analysis *a, State *s, Edges edges, const Block *body, const Expr *condition,
                 int enters, int can_skip, int can_finish_iteration, int repeats) {
    if (!enters) return;
    State work = copy(a, *s), exits = state(a, 0), next = state(a, 0);
    LoopExit iteration = {0};
    block(a, &work, (Edges){.caught = edges.caught, .broken = {&exits, edges.scope},
          .continued = {&next, edges.scope}, .scope = edges.scope, .iteration = &iteration}, body);
    join(a, &next, work);
    /* Один произвольный проход сохраняет факты своего захвата. Остальные
       проходы не снимают инициализацию уже созданных экземпляров. */
    if (repeats) for (State *p = &next; p && !a->failed; p = p->next) {
        State one = *p;
        one.next = NULL;
        for (size_t j = 0; j < a->count && one.live; j++) {
            if ((a->decls[j]->task_worker || a->decls[j]->as.decl.dtype.base.ownership == WIND_UNIQUE) &&
                s->set[j] && !one.set[j])
                check_read(a, one, j, a->decls[j]->line, a->decls[j]->col);
        }
        if (condition && (one.pending || a->program->threads)) read_expr(a, one, edges, condition);
        if (iteration.thrown && one.pending) may_throw(a, edges, one);
        if (iteration.returned && one.pending) leave_edge(a, edges.scope, (Edge){0}, one, 0);
    }
    if (can_skip) join(a, &exits, *s);
    if (can_finish_iteration || (repeats && iteration.broken)) {
        join(a, &exits, next);
    }
    discard(&work);
    discard(&next);
    discard(s);
    *s = exits;
}

static void statement(Analysis *a, State *s, Edges edges, Scope *scope, const Stmt *st) {
        const WindSource *old = a->source;
        if (st->source) a->source = st->source;
        switch (st->kind) {
            case ST_VAR_DECL:
                if (!st->as.decl.is_global) {
                    read_expr(a, *s, edges, st->as.decl.init);
                    size_t j = index_of(a, st->symbol);
                    if (j != a->count) memset(s->set + j, st->task_worker || (st->as.decl.init && st->as.decl.dtype.base.ownership == WIND_UNIQUE) || (st == a->constructor_self &&
                        !wind_nominal_by_id(a->program, st->as.decl.dtype.nominal)->nfields), decl_width(a, st));
                }
                break;
            case ST_ASSIGN: {
                const Expr *target = st->as.assign.target;
                Place p = place(a, target);
                if (!p.width || st->as.assign.op != TK_ASSIGN) read_expr(a, *s, edges, target);
                read_expr(a, *s, edges, st->as.assign.value);
                if (st->as.assign.op != TK_ASSIGN &&
                    (st->as.assign.plan.type == WT_INT || st->as.assign.plan.type == WT_BOOL))
                    may_throw(a, edges, *s);
                if (p.width) memset(s->set + p.start, 1, p.width);
                break;
            }
            case ST_IF: branch(a, s, edges, st); break;
            case ST_LOCK:
                read_expr(a, *s, edges, st->as.loopl.coll);
                may_throw(a, edges, *s);
                block(a, s, edges, &st->as.loopl.body);
                break;
            case ST_WHILE: {
                read_expr(a, *s, edges, st->as.whilel.cond);
                int cond = truth(st->as.whilel.cond);
                loop(a, s, edges, &st->as.whilel.body, st->as.whilel.cond, cond != 0, cond != 1, cond != 1, 1);
                break;
            }
            case ST_REPEAT: {
                read_expr(a, *s, edges, st->as.repeatl.count);
                int64_t n;
                int known = count_literal(st->as.repeatl.count, &n);
                loop(a, s, edges, &st->as.repeatl.body, NULL, !known || n > 0, !known, 1, !known || n > 1);
                break;
            }
            case ST_FOR: {
                read_expr(a, *s, edges, st->as.forr.from);
                read_expr(a, *s, edges, st->as.forr.to);
                int64_t from, to;
                int known = count_literal(st->as.forr.from, &from) && count_literal(st->as.forr.to, &to);
                if (!known || from < INT32_MIN || from > INT32_MAX || to < INT32_MIN || to > INT32_MAX)
                    may_throw(a, edges, *s);
                loop(a, s, edges, &st->as.forr.body, NULL, !known || from < to, !known, 1, !known || to - from > 1);
                break;
            }
            case ST_LOOP:
                read_expr(a, *s, edges, st->as.loopl.coll);
                loop(a, s, edges, &st->as.loopl.body, NULL, 1, 1, 1, 1);
                break;
            case ST_TRY: {
                State caught = state(a, 0);
                Edges attempt = edges;
                attempt.caught = (Edge){&caught, edges.scope};
                block(a, s, attempt, &st->as.tryc.body);
                block(a, &caught, edges, &st->as.tryc.catch_b);
                join(a, s, caught);
                discard(&caught);
                break;
            }
            case ST_BREAK:
                for (const Scope *p = scope; p && p != edges.broken.scope; p = p->parent)
                    if (p->iteration) { p->iteration->broken = 1; break; }
                leave_edge(a, scope, edges.broken, *s, 0);
                s->live = 0;
                break;
            case ST_CONTINUE: leave_edge(a, scope, edges.continued, *s, 0); s->live = 0; break;
            case ST_RETURN:
                a->returning_self = st->as.ret.constructor_result;
                read_expr(a, *s, edges, st->as.ret.value);
                a->returning_self = 0;
                leave_edge(a, scope, (Edge){0}, *s, 0);
                s->live = 0;
                break;
            case ST_THROW:
                read_expr(a, *s, edges, st->as.throwc.value);
                may_throw(a, edges, *s);
                s->live = 0;
                break;
            case ST_DEFER:
                if (st->as.defer.function_scope) register_defer(a, s, st);
                break;
            case ST_EXPR: read_expr(a, *s, edges, st->as.expr.expr); break;
            case ST_HTTP_SERVE:
                read_expr(a, *s, edges, st->as.serve.port);
                may_throw(a, edges, *s);
                for (int j = 0; j < st->as.serve.nroutes; j++) {
                    read_expr(a, *s, edges, st->as.serve.routes[j].path);
                    read_expr(a, *s, edges, st->as.serve.routes[j].handler);
                }
                break;
            default: break;
        }
        a->source = old;
}

static void block(Analysis *a, State *s, Edges edges, const Block *b) {
    Scope scope = {.parent = edges.scope, .body = b, .caught = edges.caught,
                   .function = !edges.scope && !edges.cleanup_body, .iteration = edges.iteration};
    edges.scope = &scope;
    edges.iteration = NULL;
    for (int i = 0; i < b->n && s->live && !a->failed; i++) {
        const Stmt *st = b->items[i];
        if (!s->next) statement(a, s, edges, &scope, st);
        else {
            State merged = state(a, 0);
            for (const State *p = s; p && !a->failed; p = p->next) {
                State one = copy(a, *p);
                statement(a, &one, edges, &scope, st);
                join(a, &merged, one);
                discard(&one);
            }
            discard(s);
            *s = merged;
        }
        if (st->task_worker || (st->kind == ST_DEFER && !st->as.defer.function_scope)) ++scope.registered;
        scope.reached = i + 1;
    }
    if (!s->live || a->failed || (!scope.registered && !scope.function)) return;
    State merged = state(a, 0);
    for (const State *p = s; p && !a->failed; p = p->next) {
        State normal = copy(a, *p), thrown = state(a, 0);
        run_defers(a, &scope, &normal, &thrown);
        leave_edge(a, scope.parent, scope.caught, thrown, 1);
        join(a, &merged, normal);
        discard(&normal);
        discard(&thrown);
    }
    discard(s);
    *s = merged;
}

int wind_check_definite(const Program *p, const WindSource *source, WindDiagnostics *diags, int freestanding) {
    Analysis a = {.source = source, .diags = diags, .program = p, .freestanding = freestanding};
    for (int i = 0; i < p->body.n; i++) {
        const Stmt *s = p->body.items[i];
        if (s->kind == ST_VAR_DECL && s->as.decl.is_global) track(&a, s);
    }
    size_t globals = a.count;
    for (int i = 0; i < p->body.n && !a.failed; i++) {
        const Stmt *f = p->body.items[i];
        if (f->kind != ST_FUNC || f->as.func.linkage == WIND_FUNC_EXTERN) continue;
        a.constructor_self = f->as.func.constructor && f->as.func.object_receiver ? f->as.func.body.items[0] : NULL;
        Stmt *owners = NULL;
        for (int j = 0; j < f->as.func.nparams; j++) {
            const Param *param = &f->as.func.params[j];
            if (param->type.ownership != WIND_UNIQUE) continue;
            if (!owners) {
                owners = calloc((size_t)f->as.func.nparams, sizeof *owners);
                if (!owners) { perror("allocate parameter state"); exit(1); }
            }
            owners[j].symbol = param->symbol;
            owners[j].line = f->line;
            owners[j].col = f->col;
            owners[j].as.decl.name = param->name;
            owners[j].as.decl.dtype.base = param->type;
            owners[j].as.decl.dtype.nominal = param->resolved;
            track(&a, &owners[j]);
        }
        size_t parameters = a.count;
        collect(&a, &f->as.func.body);
        if (a.count) {
            State entry = state(&a, 1);
            for (size_t j = globals; j < parameters; j++) entry.set[j] = 1;
            for (size_t j = 0; j < globals; j++) entry.set[j] = a.decls[j]->as.decl.init != NULL;
            a.source = f->source ? f->source : source;
            block(&a, &entry, (Edges){0}, &f->as.func.body);
            discard(&entry);
        }
        a.count = globals;
        free(owners);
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
            discard(&entry);
        }
    }
    free(a.decls);
    while (a.registrations) {
        Registration *r = a.registrations;
        a.registrations = r->allocated;
        free(r);
    }
    return !a.failed;
}
