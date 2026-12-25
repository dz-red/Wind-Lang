// SPDX-License-Identifier: GPL-3.0-only

#include "common/fixedint.h"
#include "sema/signature.h"
#include "sema/expression.h"
#include "sema/nominal.h"
#include "modules/modules.h"
#include <stdlib.h>
#include <string.h>

static int member_function(const Stmt *f) { return f->as.func.owner_type != WT_UNKNOWN; }

static int member_candidate(const Program *p, WindCallableName key, WindNameRange range, const Stmt *f) {
    if (f->kind != ST_FUNC || !member_function(f)) return 0;
    TypeId owner = f->as.func.owner_type;
    if (!key.name) return f->as.func.constructor && owner == key.owner;
    if (f->as.func.constructor || strcmp(f->as.func.name, key.name) ||
        !!(f->as.func.flags & WIND_STATIC) != key.static_member) return 0;
    for (const WindStruct *s = wind_nominal_by_id(p, key.owner); s; s = wind_nominal_by_id(p, s->base)) {
        if (s->id == owner) return 1;
        for (int i = range.begin; i < range.end; i++) {
            const Stmt *g = p->body.items[p->function_names.items[i].ordinal];
            if (g->kind == ST_FUNC && g->as.func.owner_type == s->id && !g->as.func.constructor &&
                !strcmp(g->as.func.name, key.name) && wind_same_parameters(f, g)) return 0;
        }
    }
    const WindStruct *s = wind_nominal_by_id(p, key.owner);
    return s && s->dispatch && f->as.func.virtual_slot && s->dispatch[f->as.func.virtual_slot] == f;
}

static int family(const Program *p, unsigned module, const Stmt *scope, WindCallableName key,
                  const Stmt **result, int capacity) {
    const char *name = key.name;
    if (key.owner != WT_UNKNOWN) {
        int count = 0;
        const WindStruct *owner = name ? NULL : wind_nominal_by_id(p, key.owner);
        if (!name && !owner) return 0;
        WindNameRange range = wind_name_range(&p->function_names, NULL, 0, name ? name : owner->name);
        for (int i = range.begin; i < range.end; i++) {
            const Stmt *f = p->body.items[p->function_names.items[i].ordinal];
            if (!member_candidate(p, key, range, f)) continue;
            if (count < capacity) result[count] = f;
            count++;
        }
        return count;
    }
    char path[1024];
    unsigned owner;
    int alias = wind_expand_alias(p, module, name, path, sizeof path, &owner);
    if (alias < 0) return 0;
    if (alias) name = path;
    if (!alias && scope && !member_function(scope) && !strchr(name, '.')) {
        const char *ns = scope->as.func.name;
        const char *end = strrchr(ns, '.');
        if (end) {
            int count = 0;
            size_t len = (size_t)(end - ns + 1);
            WindNameRange range = wind_name_range(&p->function_names, ns, len, name);
            for (int i = range.begin; i < range.end; i++) {
                const Stmt *f = p->body.items[p->function_names.items[i].ordinal];
                if (member_function(f) || f->as.func.hosted_module != module) continue;
                if (count < capacity) result[count] = f;
                count++;
            }
            if (count) return count;
        }
    }
    int count = 0;
    WindNameRange range = wind_name_range(&p->function_names, NULL, 0, name);
    for (int i = range.begin; i < range.end; i++) {
        const Stmt *f = p->body.items[p->function_names.items[i].ordinal];
        if (member_function(f)) continue;
        if (alias ? f->as.func.hosted_module != owner : !wind_visibility_has(f->as.func.hosted_visible, module)) continue;
        if (count < capacity) result[count] = f;
        count++;
    }
    return count;
}

int wind_function_family(const Program *p, unsigned module, const Stmt *scope, const char *name,
                         const Stmt **result, int capacity) {
    return family(p, module, scope, (WindCallableName){WT_UNKNOWN, name}, result, capacity);
}

int wind_check_function_names(const Program *p, WindDiagnostics *diags, int hosted) {
    for (int i = 0; i < p->nglobals; i++) {
        const Stmt *g = p->globals[i];
        if (!wind_function_family(p, g->module, NULL, g->as.decl.name, NULL, 0)) continue;
        wind_diag_emit(diags, &(WindDiagnostic){.code = hosted ? WD_CODEGEN : WD_TARGET_TYPE, .source = g->source,
            .primary = {.line = g->line, .col = g->col}, .message = "global variable name conflicts with a function"});
        return 0;
    }
    for (int i = 0; i < p->body.n; i++) {
        const Stmt *f = p->body.items[i];
        if (f->kind != ST_FUNC) continue;
        const char *name = f->as.func.name;
        const char *dot = f->as.func.constructor ? NULL : strchr(name, '.');
        WindNameRange range = dot ? wind_name_range(&p->function_names, name, (size_t)(dot - name + 1), NULL) :
            wind_name_range(&p->function_names, NULL, 0, f->as.func.constructor ? f->as.func.member_owner : name);
        int earliest = i;
        char message[256];
        for (int k = range.begin; k < range.end; k++) {
            int j = p->function_names.items[k].ordinal;
            if (j >= earliest) continue;
            const Stmt *g = p->body.items[j];
            if (g->kind != ST_FUNC || f->as.func.owner_type != g->as.func.owner_type) continue;
            int same_unit = f->as.func.hosted_module == g->as.func.hosted_module;
            int visible = wind_visibility_intersects(f->as.func.hosted_visible, g->as.func.hosted_visible);
            if (f->as.func.constructor != g->as.func.constructor) continue;
            if (f->as.func.constructor || !strcmp(name, g->as.func.name)) {
                if (same_unit ? !wind_same_parameters(f, g) : (!visible && !member_function(f))) continue;
                snprintf(message, sizeof message, same_unit ? "duplicate function name `%.140s` with the same parameter types" :
                         "name conflict: function `%.140s` is visible from multiple modules", name);
            } else {
                const char *end = strchr(name, '.'), *other = strchr(g->as.func.name, '.');
                if (same_unit || !visible || !end || !other || end - name != other - g->as.func.name ||
                    strncmp(name, g->as.func.name, (size_t)(end - name))) continue;
                snprintf(message, sizeof message, "name conflict: namespace `%.*s` is visible from multiple modules",
                         (int)(end - name) > 140 ? 140 : (int)(end - name), name);
            }
            earliest = j;
        }
        if (earliest != i) {
            wind_diag_emit(diags, &(WindDiagnostic){.code = hosted ? WD_CODEGEN : WD_TARGET_TYPE, .source = f->source,
                .primary = hosted ? (WindRange){.line = f->line, .col = f->col} : f->as.func.name_range, .message = message});
            return 0;
        }
    }
    return 1;
}

static void check_signature_type(const Stmt *f, WindDiagnostics *diags, WindDiagCode code,
                                 TypeSyntax syntax, TypeId type) {
    if (type != WT_UNKNOWN) return;
    char msg[192];
    snprintf(msg, sizeof msg, "unknown type `%.145s`", syntax.spelling ? syntax.spelling : "?");
    wind_diag_emit(diags, &(WindDiagnostic){.code = code, .source = f->source, .primary = syntax.range, .message = msg});
}

int wind_check_signature(const Stmt *f, WindDiagnostics *diags, WindDiagCode type_code, WindDiagCode return_code) {
    unsigned before = diags->count;
    TypeId result = f->as.func.result_type;
    check_signature_type(f, diags, type_code, f->as.func.ret, result);
    for (int i = 0; i < f->as.func.nparams; i++) {
        const Param *param = &f->as.func.params[i];
        check_signature_type(f, diags, type_code, param->type, param->resolved);
        for (int j = 0; j < i; j++) {
            if (strcmp(param->name, f->as.func.params[j].name)) continue;
            char msg[160];
            snprintf(msg, sizeof msg, "duplicate parameter name `%.120s`", param->name);
            wind_diag_emit(diags, &(WindDiagnostic){.code = type_code, .source = f->source, .primary = param->range, .message = msg});
            break;
        }
    }
    if (f->as.func.linkage != WIND_FUNC_EXTERN && !f->as.func.no_body && result != WT_VOID && result != WT_UNKNOWN &&
        !ast_block_returns(&f->as.func.body)) {
        char msg[180];
        snprintf(msg, sizeof msg, "not all paths return a value in function `%.120s`", f->as.func.name);
        wind_diag_emit(diags, &(WindDiagnostic){.code = return_code, .source = f->source,
            .primary = f->as.func.ret.range, .message = msg});
    }
    return before == diags->count;
}

typedef struct WindOverloadArg {
    TypeId actual;
    const Expr *digits;
    int negative, null_literal;
    const Expr *literal;
    struct WindOverloadArg *items;
    int count;
} WindOverloadArg;

static WindOverloadArg wind_overload_arg(const Expr *expr) {
    WindOverloadArg arg = {.actual = WT_UNKNOWN};
    if (wind_integer_literal(expr, &arg.digits, &arg.negative)) {
        int64_t number;
        if (wind_integer_value(WT_INT, arg.digits, arg.negative, &number)) arg.actual = WT_INT;
    } else arg.digits = NULL;
    return arg;
}

static int wind_prepare_overload_arg(WindOverloadArg *arg, const Expr *expr,
                              TypeId (*infer)(void *, const Expr *, int *), void *context) {
    while (expr->kind == EX_GROUP) expr = expr->as.group.inner;
    *arg = wind_overload_arg(expr);
    if (arg->digits) return 1;
    if (expr->kind == EX_STRUCT || expr->kind == EX_LIST || expr->kind == EX_DICT) {
        arg->literal = expr;
        arg->count = expr->kind == EX_STRUCT ? expr->as.structure.n : expr->kind == EX_LIST ? expr->as.list.n : expr->as.dict.n * 2;
        if (!arg->count) return 1;
        arg->items = calloc((size_t)arg->count, sizeof *arg->items);
        if (!arg->items) { perror("allocate literal overload arguments"); exit(1); }
        for (int i = 0; i < arg->count; i++) {
            const Expr *item = expr->kind == EX_STRUCT ? expr->as.structure.values[i] : expr->kind == EX_LIST ? expr->as.list.items[i] :
                               i % 2 ? expr->as.dict.vals[i / 2] : expr->as.dict.keys[i / 2];
            if (!wind_prepare_overload_arg(&arg->items[i], item, infer, context)) return 0;
        }
        return 1;
    }
    arg->actual = infer(context, expr, &arg->null_literal);
    return arg->actual != WT_ERROR;
}

static void wind_dispose_overload_arg(WindOverloadArg *arg) {
    for (int i = 0; i < arg->count; i++) wind_dispose_overload_arg(&arg->items[i]);
    free(arg->items);
}

static int rank(const Program *p, TypeId want, WindOverloadArg arg) {
    if (arg.actual != WT_UNKNOWN && arg.actual == want) return 0;
    if (arg.digits && wind_is_fixed_integer(want)) {
        int64_t number;
        return wind_integer_value(want, arg.digits, arg.negative, &number) ? 1 : -1;
    }
    int distance = wind_reference_distance(p, want, arg.null_literal ? WT_NULL : arg.actual);
    if (distance >= 0) return distance;
    if (arg.null_literal) return wind_type_pointee(want) != WT_UNKNOWN ? 1 : -1;
    return wind_value_compatible(p, want, arg.actual) ? 1 : -1;
}

static TypeId literal_member(const Program *p, const Expr *e, TypeId type, int i) {
    const WindTypeShape *shape = wind_type_shape(&p->type_table, type);
    if (!shape) return WT_ERROR;
    if (e->kind == EX_LIST && shape->kind == WIND_TYPE_LIST) return shape->element;
    if (e->kind == EX_DICT && shape->kind == WIND_TYPE_DICT) return i % 2 ? shape->element : shape->key;
    if (e->kind != EX_STRUCT || shape->kind != WIND_TYPE_STRUCT) return WT_ERROR;
    const WindStruct *s = shape->declaration;
    if (s->nfields != e->as.structure.n) return WT_ERROR;
    if (i < 0) return type;
    int slot = wind_struct_field(s, e->as.structure.names[i]);
    if (slot < 0) return WT_ERROR;
    for (int j = 0; j < i; j++) if (!strcmp(e->as.structure.names[i], e->as.structure.names[j])) return WT_ERROR;
    return s->fields[slot].resolved;
}

static int viable_arg(const Program *p, TypeId wanted, const WindOverloadArg *arg) {
    if (wanted == WT_ERROR) return 0;
    if (!arg->literal) return rank(p, wanted, *arg) >= 0;
    if (literal_member(p, arg->literal, wanted, -1) == WT_ERROR) return 0;
    for (int i = 0; i < arg->count; i++)
        if (!viable_arg(p, literal_member(p, arg->literal, wanted, i), &arg->items[i])) return 0;
    return 1;
}

static int compare_arg(const Program *p, TypeId a, TypeId b, const WindOverloadArg *arg, int *strict) {
    if (arg->literal) {
        for (int i = 0; i < arg->count; i++)
            if (!compare_arg(p, literal_member(p, arg->literal, a, i), literal_member(p, arg->literal, b, i),
                             &arg->items[i], strict)) return 0;
        return 1;
    }
    int x = rank(p, a, *arg), y = rank(p, b, *arg);
    *strict |= x < y;
    return x <= y;
}

static int viable(const Program *p, const Stmt *s, const WindOverloadArg *args, int n) {
    if (s->as.func.nparams != n) return 0;
    for (int i = 0; i < n; i++)
        if (!viable_arg(p, s->as.func.params[i].resolved, &args[i])) return 0;
    return 1;
}

static int better(const Program *p, const Stmt *a, const Stmt *b, const WindOverloadArg *args, int n) {
    int strict = 0;
    for (int i = 0; i < n; i++) {
        if (!compare_arg(p, a->as.func.params[i].resolved, b->as.func.params[i].resolved,
                         &args[i], &strict)) return 0;
    }
    return strict;
}

static const Stmt *wind_select_overload(const Stmt **family, int count,
                                 const WindOverloadArg *args, int nargs,
                                 const Program *program, int *ambiguous) {
    *ambiguous = 0;
    int nviable = 0;
    const Stmt *winner = NULL;
    int winner_index = -1;
    /* better() is strict Pareto dominance over the ranks of argument leaves.
       A unique undominated candidate must dominate every other viable one. */
    for (int i = 0; i < count; i++) {
        const Stmt *candidate = family[i];
        if (!viable(program, candidate, args, nargs)) continue;
        family[nviable] = candidate;
        if (!winner || better(program, candidate, winner, args, nargs)) {
            winner = candidate;
            winner_index = nviable;
        }
        nviable++;
    }
    if (!winner) return NULL;
    /* A first pass alone cannot distinguish incomparable overloads. */
    for (int i = 0; i < nviable; i++) {
        if (i == winner_index) continue;
        if (!better(program, winner, family[i], args, nargs)) {
            *ambiguous = 1;
            return NULL;
        }
    }
    return winner;
}

WindCallStatus wind_choose_call(const Program *p, unsigned module, const Stmt *scope, WindCallableName name, const Expr *call,
                               TypeId (*infer)(void *, const Expr *, int *), void *context,
                                const Stmt **result) {
    *result = NULL;
    int count = family(p, module, scope, name, result, 1);
    if (count < 2) return count ? WIND_CALL_SELECTED : WIND_CALL_UNKNOWN;
    const Stmt **candidates = malloc((size_t)count * sizeof *candidates);
    if (!candidates) { perror("allocate overload candidates"); exit(1); }
    family(p, module, scope, name, candidates, count);
    int n = call->as.call.nargs;
    WindOverloadArg *args = calloc(n ? (size_t)n : 1, sizeof *args);
    if (!args) { perror("allocate overload arguments"); exit(1); }
    int ok = 1, ambiguous = 0;
    for (int i = 0; i < n && ok; i++)
        ok = wind_prepare_overload_arg(&args[i], call->as.call.args[i], infer, context);
    *result = ok ? wind_select_overload(candidates, count, args, n, p, &ambiguous) : NULL;
    free(candidates);
    for (int i = 0; i < n; i++) wind_dispose_overload_arg(&args[i]);
    free(args);
    if (!ok) return WIND_CALL_BAD_ARGUMENT;
    if (*result) return WIND_CALL_SELECTED;
    return ambiguous ? WIND_CALL_AMBIGUOUS : WIND_CALL_NO_MATCH;
}
