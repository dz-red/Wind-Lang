// SPDX-License-Identifier: GPL-3.0-only

#include <string.h>

#include "common/fixedint.h"
#include "sema/hostedanalysis.h"

typedef struct {
    const Program *program;
    HostedAnalysis *analysis;
    HostedNames *names;
    HostedTypes *types;
    WindDiagnostics *diags;
    const Stmt *function;
    int wgc, has_try, loop_depth;
} HostedUnit;

static int expr(HostedUnit *u, const HostedTypeQuery *q, const Expr *e, WType expected);

static int plain(const HostedTypeQuery *q, const Expr *e, const char *context, const char *fixed_context) {
    if (!e) return 1;
    WType type = hosted_expr_type(q, e, WT_UNKNOWN);
    if (type == WT_ERROR || !hosted_check_plain_value(q, type, context)) return 0;
    return !fixed_context || !hosted_is_fixed(type) ||
           hosted_check_error(q, "fixed-width integers require an explicit conversion %s", fixed_context);
}

static int range_bound(HostedUnit *u, const HostedTypeQuery *q, const Expr *e) {
    if (!plain(q, e, "as loop bounds", "as a range bound")) return 0;
    WType type = hosted_expr_type(q, e, WT_UNKNOWN);
    return (hosted_is_legacy_int(type) || type == WT_FRAC ||
            hosted_check_error(q, "range bound must be numeric")) && expr(u, q, e, WT_UNKNOWN);
}

static int argc_is(const HostedTypeQuery *q, const Expr *call, int argc, const char *message) {
    return call->as.call.nargs == argc || hosted_check_error(q, "%s", message);
}

static int args(HostedUnit *u, const HostedTypeQuery *q, const Expr *call) {
    for (int i = 0; i < call->as.call.nargs; i++)
        if (!expr(u, q, call->as.call.args[i], WT_UNKNOWN)) return 0;
    return 1;
}

static int conversion(HostedUnit *u, const HostedTypeQuery *q, const Expr *call, WType target) {
    HostedConversion plan;
    if (!hosted_check_conversion(q, call, target, &plan)) return 0;
    hosted_analysis_record(u->analysis, HA_CONVERSION, call, &plan, sizeof plan);
    const Expr *callee = call->as.call.callee;
    return expr(u, q, callee->kind == EX_DOT ? callee->as.dot.obj : call->as.call.args[0], plan.expected);
}

static int method(HostedUnit *u, const HostedTypeQuery *q, const Expr *call) {
    const Expr *callee = call->as.call.callee;
    const Expr *obj = callee->as.dot.obj;
    const char *name = callee->as.dot.field;
    const WindCFunction *binding;
    if (!hosted_binding_function(q, callee, &binding)) return 0;
    if (binding) {
        /* Разрешение вложенного вызова может расширить таблицу привязки. */
        HostedBindingCall resolved = {.function = *binding};
        HostedBindingPlan *plan = &resolved.plan;
        if (!hosted_check_binding_call(q, u->names, call, &resolved.function, u->has_try, plan)) return 0;
        hosted_analysis_record(u->analysis, HA_BINDING, call, &resolved, sizeof resolved);
        for (int i = 0; i < resolved.function.nargs; i++)
            if (plan->arg_index[i] >= 0 && plan->callback[i] < 0 &&
                !expr(u, q, call->as.call.args[plan->arg_index[i]], WT_UNKNOWN)) return 0;
        return 1;
    }
    for (int i = 0; i < call->as.call.nargs; i++)
        if (!plain(q, call->as.call.args[i], "as arguments to non-binding functions", "as arguments to methods"))
            return 0;
    const char *module = obj->kind == EX_IDENT ? obj->as.ident : "";
    int n = call->as.call.nargs;
    if (!strcmp(module, "time")) {
        if (!strcmp(name, "now") || !strcmp(name, "clock")) return 1;
        if (!strcmp(name, "sleep"))
            return argc_is(q, call, 1, "time.sleep expects 1 argument") && args(u, q, call);
        return hosted_check_error(q, "module time has no method .%s", name);
    }
    if (!strcmp(module, "file")) {
        int writes = !strcmp(name, "write") || !strcmp(name, "append");
        int expected = writes ? 2 : 1;
        if (n != expected) return hosted_check_error(q, "file.%s expects %d argument(s)", name, expected);
        if (writes || !strcmp(name, "read") || !strcmp(name, "exists")) return args(u, q, call);
        return hosted_check_error(q, "module file has no method .%s", name);
    }
    if (!strcmp(module, "json")) {
        if (n == 1 && (!strcmp(name, "parse") || !strcmp(name, "decode"))) return args(u, q, call);
        if (n == 1 && !strcmp(name, "encode")) {
            const Expr *arg = call->as.call.args[0];
            WType type = hosted_expr_type(q, arg, WT_UNKNOWN);
            if (type == WT_ERROR) return 0;
            if (type != WT_JSON) {
                VType v = hosted_collection_type(q, arg);
                if (v.elem == WT_ERROR) return 0;
                if (v.ck == CK_DICT && v.key != WT_STR)
                    return hosted_check_error(q, "json.encode: dict keys must be str");
                if (v.ck != CK_DICT && v.ck != CK_LIST)
                    return hosted_check_error(q, "json.encode expects a json value, dict[str,_] or list");
            }
            return args(u, q, call);
        }
        return hosted_check_error(q, "module json has no method .%s", name);
    }
    if (!strcmp(module, "http")) {
        if ((n == 1 && !strcmp(name, "get")) || (n == 2 && !strcmp(name, "post"))) return args(u, q, call);
        return hosted_check_error(q, "module http: bad call .%s (use http.get(url) / http.post(url,body); http.serve is a block)", name);
    }
    WType type = hosted_expr_type(q, obj, WT_UNKNOWN);
    if (type == WT_ERROR) return 0;
    if (type == WT_JSON) {
        if (hosted_scalar_conversion(name) != WT_UNKNOWN || !strcmp(name, "len") || !strcmp(name, "type"))
            return expr(u, q, obj, WT_UNKNOWN);
        if (n != 1) return hosted_check_error(q, "json .%s expects exactly 1 argument", name);
        if (!strcmp(name, "get") || !strcmp(name, "at") || !strcmp(name, "has"))
            return expr(u, q, obj, WT_UNKNOWN) && args(u, q, call);
        return hosted_check_error(q, "json value has no method .%s", name);
    }
    WType cast = hosted_scalar_conversion(name);
    if (cast != WT_UNKNOWN && hosted_printable(type)) return conversion(u, q, call, cast);
    VType v = hosted_collection_type(q, obj);
    if (v.elem == WT_ERROR) return 0;
    if (v.ck == CK_LIST) {
        if (!strcmp(name, "add")) {
            if (!argc_is(q, call, 1, ".add expects exactly 1 argument")) return 0;
            const Expr *arg = call->as.call.args[0];
            WType actual = hosted_expr_type(q, arg, WT_UNKNOWN);
            return actual != WT_ERROR && hosted_check_collection_value(q, v.elem, actual, "list element") &&
                   expr(u, q, obj, WT_UNKNOWN) && expr(u, q, arg, v.elem);
        }
        if (!strcmp(name, "pop")) return argc_is(q, call, 0, ".pop expects no arguments") && expr(u, q, obj, WT_UNKNOWN);
        if (!strcmp(name, "len")) return argc_is(q, call, 0, ".len expects no arguments") && expr(u, q, obj, WT_UNKNOWN);
        return hosted_check_error(q, "unknown list method .%s", name);
    }
    if (v.ck == CK_DICT) {
        if (!strcmp(name, "has"))
            return argc_is(q, call, 1, ".has expects exactly 1 argument") && expr(u, q, obj, WT_UNKNOWN) &&
                   hosted_check_dictionary_value(q, v.key, call->as.call.args[0], "dictionary key") &&
                   expr(u, q, call->as.call.args[0], v.key);
        if (!strcmp(name, "len")) return argc_is(q, call, 0, ".len expects no arguments") && expr(u, q, obj, WT_UNKNOWN);
        return hosted_check_error(q, "unknown dict method .%s", name);
    }
    if (v.elem == WT_UNKNOWN && obj->kind == EX_IDENT)
        return hosted_check_error(q, "unknown receiver '%s' for method .%s", obj->as.ident, name);
    return hosted_check_error(q, "method .%s is only supported on lists/dicts", name);
}

static int check_call(HostedUnit *u, const HostedTypeQuery *q, const Expr *call) {
    const Expr *callee = call->as.call.callee;
    if (callee->kind == EX_DOT) return method(u, q, call);
    if (callee->kind != EX_IDENT) return hosted_check_error(q, "call supported only by function name or list method");
    const char *name = callee->as.ident;
    int n = call->as.call.nargs;
    if (!strcmp(name, "len") && n == 1) {
        const Expr *arg = call->as.call.args[0];
        if (!plain(q, arg, "as arguments to non-binding functions", "as a length argument")) return 0;
        VType v = hosted_collection_type(q, arg);
        if (v.elem == WT_ERROR) return 0;
        if (v.ck != CK_LIST && v.ck != CK_DICT && hosted_expr_type(q, arg, WT_UNKNOWN) != WT_STR)
            return hosted_check_error(q, "len() expects a string, list or dictionary");
        return args(u, q, call);
    }
    WType cast = hosted_scalar_conversion(name);
    if (cast == WT_UNKNOWN && n == 1 && !strcmp(name, "to_str")) cast = WT_STR;
    if (cast != WT_UNKNOWN) return conversion(u, q, call, cast);
    const Stmt *function = hosted_names_function(u->names, name);
    if (function) {
        if (!wind_check_hosted_call(q, function, n)) return 0;
        hosted_analysis_record(u->analysis, HA_FUNCTION, call, &function, sizeof function);
    } else {
        cast = hosted_base_type(wind_fixed_integer_type(name));
        if (hosted_is_fixed(cast) && hosted_names_value(u->names, name).elem == WT_UNKNOWN)
            return conversion(u, q, call, cast);
        if (hosted_native_return_type(name) == WT_UNKNOWN)
            return hosted_check_error(q, "unknown function '%s'", name);
    }
    for (int i = 0; i < n; i++) {
        const Expr *arg = call->as.call.args[i];
        HostedValuePlan plan = {WT_UNKNOWN, 0};
        if (function) {
            if (!wind_check_hosted_argument(q, function, i, arg, &plan)) return 0;
        } else {
            WType type = hosted_expr_type(q, arg, WT_UNKNOWN);
            if (type == WT_ERROR || !hosted_check_plain_value(q, type, "as arguments to non-binding functions") ||
                !hosted_check_fixed_match(q, WT_UNKNOWN, type)) return 0;
        }
        if (!expr(u, q, arg, plan.type)) return 0;
    }
    return 1;
}

static int expr(HostedUnit *u, const HostedTypeQuery *q, const Expr *e, WType expected) {
    HostedLiteral literal = hosted_integer_literal(q, e, expected);
    if (literal.kind != HOSTED_LITERAL_NONE) return literal.kind != HOSTED_LITERAL_ERROR;
    switch (e->kind) {
        case EX_FRAC: case EX_STR: return 1;
        case EX_IDENT: case EX_TYPED: {
            VType v = hosted_collection_type(q, e);
            const char *name = e->kind == EX_IDENT ? e->as.ident : e->as.typed.name;
            return v.elem != WT_ERROR && (v.elem != WT_UNKNOWN ||
                hosted_check_error(q, "variable '%s' is not declared", name));
        }
        case EX_GROUP: return expr(u, q, e->as.group.inner, expected);
        case EX_LIST: return hosted_check_error(q, "list literal is only supported as a list initializer");
        case EX_UNARY: {
            const Expr *arg = e->as.unary.e;
            WType type = hosted_expr_type(q, arg, expected);
            if (type == WT_ERROR || !hosted_check_unary(q, arg, type)) return 0;
            hosted_analysis_record(u->analysis, HA_UNARY, e, &type, sizeof type);
            return expr(u, q, arg, hosted_is_fixed(type) ? type : WT_UNKNOWN);
        }
        case EX_BINARY: {
            HostedBinaryType type = hosted_binary_type(q, e, expected);
            int fixed = (hosted_is_fixed(type.left) || hosted_is_fixed(type.right)) &&
                        e->as.binary.op != TK_AND && e->as.binary.op != TK_OR;
            if (type.type == WT_ERROR || !hosted_check_binary(q, e, type)) return 0;
            hosted_analysis_record(u->analysis, HA_BINARY, e, &type, sizeof type);
            return expr(u, q, e->as.binary.l, fixed ? type.left : WT_UNKNOWN) &&
                   expr(u, q, e->as.binary.r, fixed ? type.right : WT_UNKNOWN);
        }
        case EX_INTERP: {
            HostedTypeQuery part = *q;
            for (int i = 0; i < e->as.interp.n; i++) {
                if (!q->interpolation.line) part.interpolation = e->as.interp.ranges[i];
                const Expr *arg = e->as.interp.exprs[i];
                if (!hosted_check_interpolation(&part, u->names, arg, hosted_expr_type(&part, arg, WT_UNKNOWN)))
                    return 0;
            }
            for (int i = 0; i < e->as.interp.n; i++) {
                if (!q->interpolation.line) part.interpolation = e->as.interp.ranges[i];
                if (!expr(u, &part, e->as.interp.exprs[i], WT_UNKNOWN)) return 0;
            }
            return 1;
        }
        case EX_CALL: return check_call(u, q, e);
        case EX_INDEX: {
            const Expr *obj = e->as.index.coll, *idx = e->as.index.idx;
            VType v = hosted_collection_type(q, obj);
            if (v.elem == WT_ERROR) return 0;
            if (v.ck == CK_SCALAR && v.elem != WT_STR)
                return hosted_check_error(q, "indexing requires a string, array, list or dictionary");
            if (v.ck != CK_DICT && !hosted_check_index(q, idx, v.ck)) return 0;
            if (!expr(u, q, obj, WT_UNKNOWN)) return 0;
            return v.ck == CK_DICT ?
                hosted_check_dictionary_value(q, v.key, idx, "dictionary key") && expr(u, q, idx, v.key) :
                expr(u, q, idx, WT_UNKNOWN);
        }
        case EX_DOT: {
            if (hosted_is_fixed(hosted_names_fixed_prefix(u->names, e)))
                return hosted_collection_type(q, e).elem != WT_ERROR;
            WType field;
            int record = hosted_record_field(q, e, &field);
            if (record != 0) return record > 0 && expr(u, q, e->as.dot.obj, WT_UNKNOWN);
            VType v = hosted_collection_type(q, e->as.dot.obj);
            if (v.elem == WT_ERROR) return 0;
            if (!strcmp(e->as.dot.field, "len") && (v.ck == CK_LIST || v.ck == CK_DICT ||
                                                  (v.ck == CK_SCALAR && v.elem == WT_STR)))
                return expr(u, q, e->as.dot.obj, WT_UNKNOWN);
            return hosted_check_error(q, "access .%s is not supported", e->as.dot.field);
        }
        default: return hosted_check_error(q, "this expression (dict literal) is not supported yet");
    }
}

static int add_local(HostedUnit *u, const HostedTypeQuery *q, const char *name, VType type) {
    return hosted_names_add_local(u->names, name, type) || hosted_check_error(q, "too many variables");
}

static int initializer(HostedUnit *u, const HostedTypeQuery *q, const Stmt *s, VType type) {
    const Expr *init = s->as.decl.init;
    int64_t size;
    switch (type.ck) {
        case CK_ARRAY:
            if (!hosted_array_size(q, s->as.decl.dtype.array_size, &size)) return 0;
            hosted_analysis_record(u->analysis, HA_ARRAY_SIZE, s->as.decl.dtype.array_size, &size, sizeof size);
            return 1;
        case CK_LIST:
            if (hosted_is_fixed(type.elem)) return hosted_check_error(q, "fixed-width list elements are not supported");
            if (!init) return 1;
            while (init->kind == EX_GROUP) init = init->as.group.inner;
            if (init->kind != EX_LIST)
                return hosted_check_error(q, "list '%s' initializer expects a [..] literal", s->as.decl.name);
            for (int i = 0; i < init->as.list.n; i++) {
                const Expr *item = init->as.list.items[i];
                WType have = hosted_expr_type(q, item, WT_UNKNOWN);
                if (have == WT_ERROR || !hosted_check_collection_value(q, type.elem, have, "list element") ||
                    !expr(u, q, item, type.elem)) return 0;
            }
            return 1;
        case CK_DICT:
            if (hosted_is_fixed(type.key) || hosted_is_fixed(type.elem))
                return hosted_check_error(q, "fixed-width dictionary keys and values are not supported");
            if (!init) return 1;
            if (init->kind != EX_DICT)
                return hosted_check_error(q, "dict '%s' initializer expects a [key: value, ...] literal", s->as.decl.name);
            for (int i = 0; i < init->as.dict.n; i++) {
                const Expr *key = init->as.dict.keys[i], *value = init->as.dict.vals[i];
                if (!hosted_check_dictionary_value(q, type.key, key, "dictionary key") ||
                    !expr(u, q, key, type.key) ||
                    !hosted_check_dictionary_value(q, type.elem, value, "dictionary value") ||
                    !expr(u, q, value, type.elem)) return 0;
            }
            return 1;
        default:
            return !init || (hosted_check_initializer(q, init, type.elem) && expr(u, q, init, type.elem));
    }
}

static int stmt(HostedUnit *u, const HostedTypeQuery *q, const Stmt *s);

static int assignment(HostedUnit *u, const HostedTypeQuery *q, const Stmt *s, const Stmt *site) {
    HostedAssignment plan;
    if (!hosted_check_assignment(q, s, &plan) || !expr(u, q, s->as.assign.target, WT_UNKNOWN)) return 0;
    hosted_analysis_record(u->analysis, HA_ASSIGNMENT, site, &plan, sizeof plan);
    WType expected = plan.kind == HOSTED_STORE_INTEGER || plan.kind == HOSTED_STORE_INDEX ? plan.type : WT_UNKNOWN;
    return expr(u, q, s->as.assign.value, expected);
}

static int local_decl(HostedUnit *u, const HostedTypeQuery *q, const Stmt *s) {
    Expr owner, member;
    Stmt replacement;
    HostedDeclaration plan = {.member = hosted_member_decl(q, u->names, s, &owner, &member, &replacement)};
    if (!plan.member && !hosted_local_decl_type(q, u->names, s, u->program->nc_imports != 0,
                                               &plan.type, &plan.redeclared)) return 0;
    hosted_analysis_record(u->analysis, HA_DECLARATION, s, &plan, sizeof plan);
    if (plan.member)
        return replacement.kind == ST_ASSIGN ? assignment(u, q, &replacement, s) : stmt(u, q, &replacement);
    return initializer(u, q, s, plan.type) && (plan.redeclared || add_local(u, q, s->as.decl.name, plan.type));
}

static HostedTypeQuery stmt_query(const HostedUnit *u, const Stmt *s) {
    return (HostedTypeQuery){u->types, u->diags, s->source, {.line = s->line, .col = s->col}, {0}};
}

static int body(HostedUnit *u, const Block *b, const WindSource *source) {
    for (int i = 0; i < b->n; i++) {
        HostedTypeQuery q = stmt_query(u, b->items[i]);
        if (!q.source) q.source = source;
        if (!stmt(u, &q, b->items[i])) return 0;
    }
    return 1;
}

static int block(HostedUnit *u, const HostedTypeQuery *q, const Block *b, const char *name, WType type) {
    HostedScope scope = hosted_names_enter(u->names);
    int ok = (!name || add_local(u, q, name, vt_scalar(type))) && body(u, b, q->source);
    hosted_names_leave(u->names, scope);
    return ok;
}

static int loop_body(HostedUnit *u, const HostedTypeQuery *q, const Block *b, const char *name, WType type) {
    u->loop_depth++;
    int ok = block(u, q, b, name, type);
    u->loop_depth--;
    return ok;
}

static int stmt(HostedUnit *u, const HostedTypeQuery *q, const Stmt *s) {
    switch (s->kind) {
        case ST_VAR_DECL: return local_decl(u, q, s);
        case ST_ASSIGN: return assignment(u, q, s, s);
        case ST_IF:
            for (int i = 0; i < s->as.iff.nclauses; i++) {
                const IfClause *clause = &s->as.iff.clauses[i];
                if (!plain(q, clause->cond, "as conditions", NULL) || !expr(u, q, clause->cond, WT_UNKNOWN) ||
                    !block(u, q, &clause->body, NULL, WT_UNKNOWN)) return 0;
            }
            return !s->as.iff.has_else || block(u, q, &s->as.iff.else_b, NULL, WT_UNKNOWN);
        case ST_WHILE:
            return plain(q, s->as.whilel.cond, "as conditions", NULL) && expr(u, q, s->as.whilel.cond, WT_UNKNOWN) &&
                   loop_body(u, q, &s->as.whilel.body, NULL, WT_UNKNOWN);
        case ST_REPEAT:
            return plain(q, s->as.repeatl.count, "as loop bounds", "as a repeat count") &&
                   expr(u, q, s->as.repeatl.count, WT_UNKNOWN) && loop_body(u, q, &s->as.repeatl.body, NULL, WT_UNKNOWN);
        case ST_FOR: {
            return range_bound(u, q, s->as.forr.from) && range_bound(u, q, s->as.forr.to) &&
                   loop_body(u, q, &s->as.forr.body, s->as.forr.var, WT_INT);
        }
        case ST_LOOP: {
            VType v = hosted_collection_type(q, s->as.loopl.coll);
            if (v.elem == WT_ERROR) return 0;
            if (v.ck != CK_LIST && v.ck != CK_DICT)
                return hosted_check_error(q, "loop..in is supported over lists and dicts");
            return expr(u, q, s->as.loopl.coll, WT_UNKNOWN) &&
                   loop_body(u, q, &s->as.loopl.body, s->as.loopl.var, v.ck == CK_LIST ? v.elem : v.key);
        }
        case ST_RETURN: {
            HostedValuePlan plan = {WT_UNKNOWN, 0};
            if (u->function) {
                if (!wind_check_hosted_return(q, u->function, s, &plan)) return 0;
            } else if (!plain(q, s->as.ret.value, "as a program exit status", "as a program exit status")) return 0;
            return !s->as.ret.value || expr(u, q, s->as.ret.value, plan.type);
        }
        case ST_TRY:
            return block(u, q, &s->as.tryc.body, NULL, WT_UNKNOWN) &&
                   block(u, q, &s->as.tryc.catch_b, s->as.tryc.catch_var, WT_STR);
        case ST_THROW:
            return plain(q, s->as.throwc.value, "as exceptions", "as an exception") &&
                   expr(u, q, s->as.throwc.value, WT_UNKNOWN);
        case ST_BREAK: case ST_CONTINUE:
            return u->loop_depth || hosted_check_error(q, "%s is only allowed inside a loop",
                                                        s->kind == ST_BREAK ? "break" : "continue");
        case ST_OUTPUT: {
            const Expr *t = s->as.output.target, *value = s->as.output.value;
            if (t->kind != EX_DOT || t->as.dot.obj->kind != EX_IDENT ||
                strcmp(t->as.dot.obj->as.ident, "terminal") || strcmp(t->as.dot.field, "paste"))
                return hosted_check_error(q, "only terminal.paste is supported for output");
            if (!expr(u, q, value, WT_UNKNOWN)) return 0;
            WType type = hosted_expr_type(q, value, WT_UNKNOWN);
            return type != WT_ERROR && (hosted_printable(type) ||
                hosted_check_error(q, "terminal.paste: cannot determine value type"));
        }
        case ST_EXPR: return expr(u, q, s->as.expr.expr, WT_UNKNOWN);
        case ST_HTTP_SERVE:
            if (!expr(u, q, s->as.serve.port, WT_UNKNOWN)) return 0;
            for (int i = 0; i < s->as.serve.nroutes; i++) {
                const Route *r = &s->as.serve.routes[i];
                WType type = hosted_expr_type(q, r->handler, WT_UNKNOWN);
                if (type == WT_ERROR) return 0;
                if (type != WT_STR) return hosted_check_error(q, "http.serve: route handler must produce a str");
                if (!expr(u, q, r->path, WT_UNKNOWN) || !expr(u, q, r->handler, WT_UNKNOWN)) return 0;
            }
            return 1;
        default: return hosted_check_error(q, "this statement is not supported yet");
    }
}

static int unit(HostedUnit *u) {
    const Block *b = &u->program->body;
    for (int i = 0; i < b->n; i++) {
        const Stmt *s = b->items[i];
        if (s->kind != ST_VAR_DECL || !s->as.decl.is_global || s->as.decl.dtype.kind != DT_ARRAY) continue;
        HostedTypeQuery q = stmt_query(u, s);
        if (!initializer(u, &q, s, hosted_names_value(u->names, s->as.decl.name))) return 0;
    }
    for (int i = 0; i < b->n; i++) {
        const Stmt *f = b->items[i];
        if (f->kind != ST_FUNC) continue;
        hosted_names_set_module(u->names, f->as.func.hosted_module);
        u->function = f;
        u->has_try = hosted_block_has_try(&f->as.func.body);
        if (u->has_try) hosted_analysis_record(u->analysis, HA_TRY, &f->as.func.body, &u->has_try, sizeof u->has_try);
        HostedTypeQuery q = stmt_query(u, f);
        HostedScope scope = hosted_names_enter(u->names);
        for (int j = 0; j < f->as.func.nparams; j++) {
            const Param *p = &f->as.func.params[j];
            if (!add_local(u, &q, p->name, vt_scalar(hosted_base_type(p->type)))) return 0;
        }
        if (!body(u, &f->as.func.body, q.source)) return 0;
        hosted_names_leave(u->names, scope);
    }
    u->function = NULL;
    hosted_names_set_module(u->names, 0);
    u->has_try = hosted_block_has_try(b);
    if (u->has_try) hosted_analysis_record(u->analysis, HA_TRY, b, &u->has_try, sizeof u->has_try);
    for (int i = 0; i < b->n; i++) {
        const Stmt *s = b->items[i];
        if (s->kind != ST_VAR_DECL || !s->as.decl.is_global || s->as.decl.dtype.kind == DT_ARRAY) continue;
        HostedTypeQuery q = stmt_query(u, s);
        if (!initializer(u, &q, s, hosted_names_value(u->names, s->as.decl.name))) return 0;
    }
    for (int i = 0; i < b->n; i++) {
        const Stmt *s = b->items[i];
        if (s->kind == ST_FUNC || (s->kind == ST_VAR_DECL && s->as.decl.is_global)) continue;
        HostedTypeQuery q = stmt_query(u, s);
        if (!stmt(u, &q, s)) return 0;
    }
    return 1;
}

int wind_check_hosted_imported_unit(const Program *program, WindDiagnostics *diags) {
    for (int i = 0; i < program->body.n; i++) {
        const Stmt *s = program->body.items[i];
        if (s->kind == ST_FUNC || (s->kind == ST_VAR_DECL && s->as.decl.is_global)) continue;
        wind_diag_emit(diags, &(WindDiagnostic){
            .code = WD_MODULE, .source = s->source, .primary = {.line = s->line, .col = s->col},
            .message = "executable top-level statement in an imported Hosted module"
        });
        return 0;
    }
    return 1;
}

HostedAnalysis *wind_analyze_hosted(const Program *program, WindDiagnostics *diags, int wgc) {
    HostedAnalysis *analysis = hosted_analysis_create(program);
    HostedNames *names = hosted_analysis_names(analysis);
    HostedTypes *types = hosted_analysis_types(analysis);
    HostedUnit u = {.program = program, .analysis = analysis, .names = names, .types = types,
                    .diags = diags, .wgc = wgc};
    unsigned before = diags->count;
    int ok = hosted_names_register_functions(names, program, diags, wind_check_hosted_signature) &&
             hosted_register_globals(types, names, program, diags) && unit(&u) && diags->count == before;
    if (ok) return analysis;
    hosted_analysis_destroy(analysis);
    return NULL;
}
