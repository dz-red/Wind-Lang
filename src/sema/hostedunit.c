// SPDX-License-Identifier: GPL-3.0-only

#include <string.h>

#include "common/fixedint.h"
#include "sema/hostedanalysis.h"
#include "sema/nominal.h"
#include "sema/expression.h"
#include "sema/hostedstdlib.h"

typedef struct {
    const Program *program;
    HostedAnalysis *analysis;
    HostedNames *names;
    HostedTypes *types;
    WindDiagnostics *diags;
    const Stmt *function;
    int wgc, has_try, loop_depth, block_depth, defer_depth;
} HostedUnit;

static int expr(HostedUnit *u, const HostedTypeQuery *q, const Expr *e, WType expected);
static int hosted_has_value(const void *names, const char *name);

static int init_value(HostedUnit *u, const HostedTypeQuery *q, Expr *e, TypeId want) {
    const Expr *inner = e;
    while (inner->kind == EX_GROUP) inner = inner->as.group.inner;
    CKind shape = hosted_type_view(q->types, want).ck;
    if (shape == CK_SCALAR && inner->kind == EX_LIST)
        return hosted_check_error(q, "expected a scalar value, found a list literal");
    if (!expr(u, q, e, want)) return 0;
    if (shape == CK_SCALAR && e->resolved_view.ck != CK_SCALAR)
        return hosted_check_error(q, "expected a scalar value, found a collection");
    if (!wind_bind_value(u->program, e, want, 1))
        return hosted_check_error(q, "expected `%s`, found `%s`", hosted_type_name(q->types, want),
                                  hosted_type_name(q->types, e->resolved_type));
    return hosted_check_store_conversion(q, e);
}

static int dictionary_value(HostedUnit *u, const HostedTypeQuery *q, Expr *e, TypeId want, const char *role) {
    return hosted_check_dictionary_value(q, want, e, role) && expr(u, q, e, want) && wind_bind_value(u->program, e, want, 0);
}

static int list_element(HostedUnit *u, const HostedTypeQuery *q, const Expr *e, TypeId want) {
    if (hosted_type_view(q->types, want).ck == CK_LIST) {
        const Expr *value = e;
        while (value->kind == EX_GROUP) value = value->as.group.inner;
        if (value->kind != EX_LIST) {
            VType have = hosted_collection_type(q, e);
            if (have.elem == WT_ERROR) return 0;
            if (have.ck != CK_LIST || hosted_type_id(q->types, have) != want)
                return hosted_check_error(q, "list element: expected a list of the exact element type");
        }
        return expr(u, q, e, want);
    }
    WType have = hosted_expr_type(q, e, hosted_structure(q->types, want) ? want : WT_UNKNOWN);
    return have != WT_ERROR && hosted_check_collection_value(q, want, have, "list element") &&
           expr(u, q, e, want) && wind_bind_value(u->program, (Expr *)e, want, 0);
}

static int plain(const HostedTypeQuery *q, const Expr *e, const char *context, const char *fixed_context) {
    if (!e) return 1;
    WType type = hosted_expr_type(q, e, WT_UNKNOWN);
    if (type == WT_ERROR || !hosted_check_plain_value(q, type, context)) return 0;
    if (wind_is_reference(hosted_types_program(q->types), type) || type == WT_NULL)
        return hosted_check_error(q, "object references cannot be used %s", context);
    return !fixed_context || !hosted_is_fixed(type) ||
           hosted_check_error(q, "fixed-width integers require an explicit conversion %s", fixed_context);
}

static int flow_operand(HostedUnit *u, const HostedTypeQuery *q, const Expr *e, int condition) {
    HostedTypeQuery site = *q;
    site.site = (WindRange){.line = e->line, .col = e->col};
    q = &site;
    if (!expr(u, q, e, WT_UNKNOWN)) return 0;
    const char *problem = wind_check_flow(e->resolved_type, condition);
    return !problem || hosted_check_error(q, "%s", problem);
}

static int argc_is(const HostedTypeQuery *q, const Expr *call, int argc, const char *message) {
    return call->as.call.nargs == argc || hosted_check_error(q, "%s", message);
}

static int args(HostedUnit *u, const HostedTypeQuery *q, const Expr *call) {
    for (int i = 0; i < call->as.call.nargs; i++)
        if (!expr(u, q, call->as.call.args[i], WT_UNKNOWN)) return 0;
    return 1;
}

static int runtime_call(const Expr *call, const Expr *receiver, const char *name, int nargs, int form) {
    ((Expr *)call)->call_plan = (WindCallPlan){.receiver = receiver, .runtime = name, .nargs = nargs, .form = form};
    return 1;
}

static int conversion(HostedUnit *u, const HostedTypeQuery *q, const Expr *call, WType target) {
    HostedConversion plan;
    if (!hosted_check_conversion(q, call, target, &plan)) return 0;
    const Expr *callee = call->as.call.callee;
    const Expr *operand = callee->kind == EX_DOT ? callee->as.dot.obj : call->as.call.args[0];
    if (!expr(u, q, operand, plan.expected)) return 0;
    if (wind_is_fixed_integer(target)) return wind_plan_fixed_cast((Expr *)call, operand->resolved_type);
    hosted_analysis_record(u->analysis, HA_CONVERSION, call, &plan, sizeof plan);
    return 1;
}

static int binding_call(HostedUnit *u, const HostedTypeQuery *q, const Expr *call, const WindCFunction *binding) {
    /* Разрешение вложенного вызова может расширить таблицу привязки. */
    HostedBindingCall resolved = {.function = *binding};
    HostedBindingPlan *plan = &resolved.plan;
    if (!hosted_check_binding_call(q, u->names, call, &resolved.function, u->has_try, plan)) return 0;
    hosted_analysis_record(u->analysis, HA_BINDING, call, &resolved, sizeof resolved);
    for (int i = 0; i < resolved.function.nargs; i++) {
        if (plan->arg_index[i] < 0) continue;
        Expr *arg = call->as.call.args[plan->arg_index[i]];
        WType expected = plan->arg_types[i];
        if (plan->callback[i] < 0 && !expr(u, q, arg, wind_is_fixed_integer(expected) ? expected : WT_UNKNOWN))
            return 0;
    }
    return 1;
}

static int method(HostedUnit *u, const HostedTypeQuery *q, const Expr *call) {
    const Expr *callee = call->as.call.callee;
    const Expr *obj = callee->as.dot.obj;
    const char *name = callee->as.dot.field;
    const WindCFunction *binding;
    if (!hosted_binding_function(q, callee, &binding)) return 0;
    if (binding) return binding_call(u, q, call, binding);
    const char *module = obj->kind == EX_IDENT ? obj->as.ident : "";
    int n = call->as.call.nargs;
    const StdlibFunction *standard = stdlib_function(module, name);
    if (standard && !hosted_has_value(u->names, module)) {
        if (n != standard->nargs)
            return hosted_check_error(q, "%s.%s expects %d argument(s)", module, name, standard->nargs);
        for (int i = 0; i < n; i++)
            if (!plain(q, call->as.call.args[i], "as arguments to non-binding functions", "as arguments to methods") ||
                !init_value(u, q, call->as.call.args[i], standard->args[i])) return 0;
        return runtime_call(call, NULL, standard->entry, n, WIND_CALL_DIRECT);
    }
    if (!strcmp(module, "console")) {
        if (!strcmp(name, "clear") || !strcmp(name, "flush")) {
            if (n) return hosted_check_error(q, "console.%s expects no arguments", name);
            return runtime_call(call, NULL, !strcmp(name, "clear") ? "_wc_clear" : "_wc_flush", 0, WIND_CALL_DIRECT);
        }
        if (!strcmp(name, "input")) {
            if (n > 1) return hosted_check_error(q, "console.input expects zero or one argument");
            if (n && !args(u, q, call)) return 0;
            if (n && hosted_expr_type(q, call->as.call.args[0], WT_UNKNOWN) != WT_STR)
                return hosted_check_error(q, "console.input expects a str prompt");
            return runtime_call(call, NULL, n ? "_wc_input" : "_wc_read", n, WIND_CALL_DIRECT);
        }
        int print = !strcmp(name, "print");
        if (!print && strcmp(name, "write") && strcmp(name, "error"))
            return hosted_check_error(q, "console has no method .%s", name);
        if (n > 1 || (!print && !n))
            return hosted_check_error(q, "console.%s expects %s", name, print ? "zero or one argument" : "one argument");
        if (n && !args(u, q, call)) return 0;
        if (n && !hosted_printable(hosted_expr_type(q, call->as.call.args[0], WT_UNKNOWN)))
            return hosted_check_error(q, "console.%s expects a printable scalar", name);
        return runtime_call(call, NULL, name, n, WIND_CALL_CONSOLE);
    }
    if (strcmp(name, "add") || hosted_collection_type(q, obj).ck != CK_LIST)
        for (int i = 0; i < call->as.call.nargs; i++)
            if (!plain(q, call->as.call.args[i], "as arguments to non-binding functions", "as arguments to methods"))
                return 0;
    if (!strcmp(module, "time")) {
        if (!strcmp(name, "now") || !strcmp(name, "clock"))
            return argc_is(q, call, 0, "time.now and time.clock expect no arguments") &&
                   runtime_call(call, NULL, !strcmp(name, "now") ? "_wtime_now" : "_wtime_clock", 0, WIND_CALL_DIRECT);
        if (!strcmp(name, "sleep"))
            return argc_is(q, call, 1, "time.sleep expects 1 argument") && args(u, q, call) &&
                   runtime_call(call, NULL, "_wtime_sleep", 1, WIND_CALL_DIRECT);
        return hosted_check_error(q, "module time has no method .%s", name);
    }
    if (!strcmp(module, "file")) {
        int writes = !strcmp(name, "write") || !strcmp(name, "append");
        int expected = writes ? 2 : 1;
        if (n != expected) return hosted_check_error(q, "file.%s expects %d argument(s)", name, expected);
        const char *entry = !strcmp(name, "write") ? "_wf_write" : !strcmp(name, "append") ? "_wf_append" :
                            !strcmp(name, "read") ? "_wf_read" : !strcmp(name, "exists") ? "_wf_exists" : NULL;
        if (entry) return args(u, q, call) && runtime_call(call, NULL, entry, n, WIND_CALL_DIRECT);
        return hosted_check_error(q, "module file has no method .%s", name);
    }
    if (!strcmp(module, "json")) {
        if (n == 1 && (!strcmp(name, "parse") || !strcmp(name, "decode")))
            return args(u, q, call) && runtime_call(call, NULL, "_wj_parse", n, WIND_CALL_DIRECT);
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
                if (hosted_type_view(q->types, v.elem).ck == CK_LIST || wind_is_nominal(u->program, v.elem))
                    return hosted_check_error(q, "json.encode does not support nested lists yet");
            }
            return args(u, q, call) && runtime_call(call, NULL, "_wj_encode", n, WIND_CALL_JSON_ENCODE);
        }
        return hosted_check_error(q, "module json has no method .%s", name);
    }
    if (!strcmp(module, "http")) {
        if ((n == 1 && !strcmp(name, "get")) || (n == 2 && !strcmp(name, "post")))
            return args(u, q, call) && runtime_call(call, NULL, n == 1 ? "_wh_get" : "_wh_post", n, WIND_CALL_DIRECT);
        return hosted_check_error(q, "module http: bad call .%s (use http.get(url) / http.post(url,body); http.serve is a block)", name);
    }
    WType type = hosted_expr_type(q, obj, WT_UNKNOWN);
    if (type == WT_ERROR) return 0;
    if (type == WT_JSON) {
        static const struct { const char *name, *entry; int nargs; } ops[] = {
            {"str", "_wj_str", 0}, {"int", "_wj_int", 0}, {"frac", "_wj_frac", 0}, {"bool", "_wj_bool", 0},
            {"len", "_wj_len", 0}, {"type", "_wj_type", 0},
            {"get", "_wj_get", 1}, {"at", "_wj_at", 1}, {"has", "_wj_has", 1}
        };
        for (size_t i = 0; i < sizeof ops / sizeof *ops; i++) {
            if (strcmp(ops[i].name, name)) continue;
            if (ops[i].nargs && n != 1) return hosted_check_error(q, "json .%s expects exactly 1 argument", name);
            return expr(u, q, obj, WT_UNKNOWN) && (!ops[i].nargs || args(u, q, call)) &&
                   runtime_call(call, obj, ops[i].entry, ops[i].nargs, WIND_CALL_DIRECT);
        }
        if (n != 1) return hosted_check_error(q, "json .%s expects exactly 1 argument", name);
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
            return expr(u, q, obj, WT_UNKNOWN) && list_element(u, q, arg, v.elem) &&
                   runtime_call(call, obj, "_wl_push_", 1, WIND_CALL_LIST_ADD);
        }
        if (!strcmp(name, "pop")) return argc_is(q, call, 0, ".pop expects no arguments") && expr(u, q, obj, WT_UNKNOWN) &&
                                             runtime_call(call, obj, "_wl_pop", 0, WIND_CALL_DIRECT);
        if (!strcmp(name, "len")) return argc_is(q, call, 0, ".len expects no arguments") && expr(u, q, obj, WT_UNKNOWN) &&
                                             runtime_call(call, obj, "_wl_len", 0, WIND_CALL_DIRECT);
        return hosted_check_error(q, "unknown list method .%s", name);
    }
    if (v.ck == CK_DICT) {
        if (!strcmp(name, "has"))
            return argc_is(q, call, 1, ".has expects exactly 1 argument") && expr(u, q, obj, WT_UNKNOWN) &&
                   dictionary_value(u, q, call->as.call.args[0], v.key, "dictionary key") &&
                   runtime_call(call, obj, "_wd_has", 1, WIND_CALL_DICT_HAS);
        if (!strcmp(name, "len")) return argc_is(q, call, 0, ".len expects no arguments") && expr(u, q, obj, WT_UNKNOWN) &&
                                             runtime_call(call, obj, "_wd_len", 0, WIND_CALL_DIRECT);
        return hosted_check_error(q, "unknown dict method .%s", name);
    }
    if (v.elem == WT_UNKNOWN && obj->kind == EX_IDENT)
        return hosted_check_error(q, "unknown receiver '%s' for method .%s", obj->as.ident, name);
    return hosted_check_error(q, "method .%s is only supported on lists/dicts", name);
}

static int user_call(HostedUnit *u, const HostedTypeQuery *q, const Expr *call, const Stmt *function, const Expr *receiver) {
    if (!wind_check_hosted_call(q, function, call->as.call.nargs)) return 0;
    for (int i = 0; i < call->as.call.nargs; i++) {
        Expr *arg = call->as.call.args[i];
        if (!expr(u, q, arg, function->as.func.params[i].resolved) ||
            !wind_check_hosted_argument(q, function, i, arg)) return 0;
    }
    wind_bind_call((Expr *)call, function, receiver);
    return 1;
}

static int check_call(HostedUnit *u, const HostedTypeQuery *q, const Expr *call) {
    const Expr *callee = call->as.call.callee;
    const Stmt *member;
    WindMemberCall binding;
    if (!hosted_resolve_member_call(q, call, &member, &binding)) return 0;
    if (member) {
        if (binding.receiver && !expr(u, q, binding.receiver, WT_UNKNOWN)) return 0;
        const char *problem = wind_check_member_call(u->program, u->function, call, &binding, member);
        if (problem) return hosted_check_error(q, "%s", problem);
        if (!user_call(u, q, call, member, binding.receiver)) return 0;
        wind_bind_member_call((Expr *)call, &binding, member);
        return 1;
    }
    if (callee->kind == EX_DOT) {
        const Stmt *function;
        if (!hosted_resolve_qualified_call(q, call, &function)) return 0;
        if (!function) return method(u, q, call);
        return user_call(u, q, call, function, NULL);
    }
    if (callee->kind != EX_IDENT) return hosted_check_error(q, "call supported only by function name or list method");
    const char *name = callee->as.ident;
    if (hosted_names_symbol(u->names, name)) return hosted_check_error(q, "a variable cannot be called as a function");
    int n = call->as.call.nargs;
    if (!strcmp(name, "len") && n == 1) {
        const Expr *arg = call->as.call.args[0];
        if (!plain(q, arg, "as arguments to non-binding functions", "as a length argument")) return 0;
        VType v = hosted_collection_type(q, arg);
        if (v.elem == WT_ERROR) return 0;
        if (v.ck != CK_LIST && v.ck != CK_DICT && hosted_expr_type(q, arg, WT_UNKNOWN) != WT_STR)
            return hosted_check_error(q, "len() expects a string, list or dictionary");
        return args(u, q, call) && runtime_call(call, NULL, v.ck == CK_LIST ? "_wl_len" : v.ck == CK_DICT ? "_wd_len" : "(int)strlen", 1, WIND_CALL_DIRECT);
    }
    WType cast = hosted_scalar_conversion(name);
    if (cast == WT_UNKNOWN && n == 1 && !strcmp(name, "to_str")) cast = WT_STR;
    if (cast != WT_UNKNOWN) return conversion(u, q, call, cast);
    const Stmt *function;
    if (!hosted_resolve_call(q, call, name, &function)) return 0;
    if (function) return user_call(u, q, call, function, NULL);
    const WindCFunction *foreign;
    if (!hosted_binding_function(q, callee, &foreign)) return 0;
    if (foreign) return binding_call(u, q, call, foreign);
    cast = hosted_base_type(wind_fixed_integer_type(name));
    if (hosted_is_fixed(cast)) return conversion(u, q, call, cast);
    if (hosted_native_return_type(name) == WT_UNKNOWN)
        return hosted_check_error(q, "unknown function '%s'", name);
    for (int i = 0; i < n; i++) {
        const Expr *arg = call->as.call.args[i];
        if (!expr(u, q, arg, WT_UNKNOWN) ||
            !plain(q, arg, "as arguments to native functions", NULL) ||
            !hosted_check_fixed_match(q, WT_UNKNOWN, arg->resolved_type)) return 0;
    }
    return runtime_call(call, NULL, name, n, WIND_CALL_DIRECT);
}

typedef struct { HostedUnit *unit; const HostedTypeQuery *query; } HostedFieldContext;

static int hosted_field_value(void *context, Expr *value, TypeId type) {
    HostedFieldContext *c = context;
    return init_value(c->unit, c->query, value, type);
}

static int check_expression(HostedUnit *u, const HostedTypeQuery *q, const Expr *e, WType expected) {
    switch (e->kind) {
        case EX_FRAC: case EX_STR: return 1;
        case EX_IDENT: case EX_TYPED: {
            VType v = hosted_collection_type(q, e);
            const char *name = e->kind == EX_IDENT ? e->as.ident : e->as.typed.name;
            const HostedSymbol *symbol = hosted_names_symbol(u->names, name);
            if (!symbol && e->kind == EX_IDENT && !strcmp(name, "null")) {
                ((Expr *)e)->null_literal = 1;
                return 1;
            }
            if (symbol) {
                ((Expr *)e)->symbol = symbol->id;
                ((Expr *)e)->binding_const = symbol->is_const;
            }
            ((Expr *)e)->global_slot = hosted_global_reference(q, e);
            return v.elem != WT_ERROR && (v.elem != WT_UNKNOWN ||
                hosted_check_error(q, "variable '%s' is not declared", name));
        }
        case EX_GROUP: return expr(u, q, e->as.group.inner, expected);
        case EX_LIST: {
            VType list = hosted_type_view(q->types, expected);
            if (list.ck != CK_LIST) return hosted_check_error(q, "list literal requires an expected list type");
            for (int i = 0; i < e->as.list.n; i++)
                if (!list_element(u, q, e->as.list.items[i], list.elem)) return 0;
            return 1;
        }
        case EX_DICT: {
            VType dict = hosted_type_view(q->types, expected);
            if (dict.ck != CK_DICT) return hosted_check_error(q, "dictionary literal requires an expected dictionary type");
            for (int i = 0; i < e->as.dict.n; i++) {
                if (!dictionary_value(u, q, e->as.dict.keys[i], dict.key, "dictionary key") ||
                    !dictionary_value(u, q, e->as.dict.vals[i], dict.elem, "dictionary value")) return 0;
            }
            return 1;
        }
        case EX_UNARY: {
            const Expr *arg = e->as.unary.e;
            WType type = hosted_expr_type(q, arg, expected);
            if (type == WT_ERROR || !hosted_check_unary(q, arg, type)) return 0;
            return expr(u, q, arg, hosted_is_fixed(type) ? type : WT_UNKNOWN);
        }
        case EX_BINARY: {
            HostedBinaryType type = hosted_binary_type(q, e, expected);
            if (type.type == WT_ERROR || !hosted_check_binary(q, u->program, e, type)) return 0;
            return expr(u, q, e->as.binary.l, type.left) && expr(u, q, e->as.binary.r, type.right);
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
            if (v.ck == CK_DICT) return dictionary_value(u, q, e->as.index.idx, v.key, "dictionary key");
            if (!expr(u, q, idx, WT_UNKNOWN)) return 0;
            if (v.ck == CK_ARRAY) {
                while (obj->kind == EX_GROUP) obj = obj->as.group.inner;
                const Stmt *decl = obj->global_slot;
                if (!decl) {
                    const char *name = obj->kind == EX_IDENT ? obj->as.ident :
                        obj->kind == EX_TYPED ? obj->as.typed.name :
                        obj->kind == EX_DOT ? obj->as.dot.field : NULL;
                    const HostedSymbol *symbol = name ? hosted_names_local(u->names, name) : NULL;
                    if (symbol && symbol->id == obj->symbol) decl = symbol->decl;
                }
                if (!decl || !decl->scalar_count) return hosted_check_error(q, "missing array bound");
                int64_t value;
                if (wind_constant_integer(idx, &value) && (value < 0 || (uint64_t)value >= decl->scalar_count)) {
                    HostedTypeQuery site = *q;
                    site.site = (WindRange){.line = idx->line, .col = idx->col};
                    return hosted_check_error(&site, "constant array index is out of bounds");
                }
                ((Expr *)e)->array_bound = decl->scalar_count;
            }
            return 1;
        }
        case EX_DOT: {
            int static_field = wind_resolve_static(u->program, q->source, u->function, (Expr *)e, hosted_has_value, u->names);
            if (static_field) return static_field > 0 || hosted_check_error(q, static_field == -1 ? "static field is not accessible" : "ambiguous static member qualifier");
            const Stmt *global = hosted_global_reference(q, e);
            if (hosted_is_fixed(hosted_names_fixed_prefix(u->names, e))) {
                const HostedSymbol *symbol = hosted_names_symbol(u->names, e->as.dot.field);
                if (symbol) {
                    ((Expr *)e)->symbol = symbol->id;
                    ((Expr *)e)->binding_const = symbol->is_const;
                }
                ((Expr *)e)->global_slot = global;
                return hosted_collection_type(q, e).elem != WT_ERROR;
            }
            if (global) {
                const Expr *root = e;
                while (root->kind == EX_DOT) root = root->as.dot.obj;
                HostedReceiver prefix = hosted_resolve_receiver(u->names, u->program, root->as.ident);
                if (prefix.value || prefix.binding) return hosted_check_error(q, "ambiguous global qualifier '%s'", root->as.ident);
                ((Expr *)e)->global_slot = global;
                ((Expr *)e)->symbol = global->symbol;
                ((Expr *)e)->binding_const = global->as.decl.is_const;
                return 1;
            }
            WType field, owner;
            int slot;
            int structure = hosted_structure_field(q, e, &field, &slot, &owner);
            if (structure) {
                if (structure < 0) return 0;
                return expr(u, q, e->as.dot.obj, WT_UNKNOWN);
            }
            int record = hosted_record_field(q, e, &field);
            if (record != 0) {
                ((Expr *)e)->record_field = record > 0;
                return record > 0 && expr(u, q, e->as.dot.obj, WT_UNKNOWN);
            }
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

static int hosted_expression_form(void *context, Expr *e, TypeId expected, TypeId *type, VType *view) {
    HostedFieldContext *c = context;
    HostedUnit *u = c->unit;
    const HostedTypeQuery *q = c->query;
    if (!check_expression(u, q, e, expected)) return 0;
    if (e->kind == EX_LIST || e->kind == EX_DICT) {
        *type = expected;
        *view = hosted_type_view(q->types, expected);
    } else if (e->kind == EX_GROUP && e->as.group.inner->sem_checked) {
        *type = e->as.group.inner->resolved_type;
        *view = e->as.group.inner->resolved_view;
    } else {
        *view = hosted_collection_type(q, e);
        *type = view->ck == CK_SCALAR ? hosted_expr_type(q, e, expected) : hosted_type_id(q->types, *view);
        if (*type == WT_UNKNOWN) return hosted_check_error(q, "cannot determine expression type");
        if (view->ck == CK_SCALAR && view->elem == WT_UNKNOWN) *view = hosted_type_view(q->types, *type);
    }
    return 1;
}

static int expr(HostedUnit *u, const HostedTypeQuery *q, const Expr *e, WType expected) {
    HostedFieldContext field = {u, q};
    WindExpressionContext context = {u->program, q->source, q->diags, hosted_type_range(q), WD_CODEGEN,
        &field, hosted_field_value, hosted_expression_form};
    return wind_check_expression(&context, (Expr *)e, expected);
}

static int add_local(HostedUnit *u, const HostedTypeQuery *q, const char *name, VType type, int is_const, const Stmt *decl) {
    if (u->function && u->function->as.func.owner_type < 0 && !strcmp(name, "self") &&
        hosted_names_local(u->names, name)) return hosted_check_error(q, "cannot shadow self");
    if (hosted_names_current(u->names, name))
        return hosted_check_error(q, "variable '%s' is already declared in this scope", name);
    return hosted_names_add_local(u->names, name, type, is_const, decl) || hosted_check_error(q, "too many variables");
}

static int initializer(HostedUnit *u, const HostedTypeQuery *q, const Stmt *s, VType type) {
    ((Stmt *)s)->as.decl.view = type;
    Expr *init = s->as.decl.init;
    int64_t size;
    switch (type.ck) {
        case CK_ARRAY:
            if (!hosted_array_size(q, s->as.decl.dtype.array_size, &size)) return 0;
            ((Stmt *)s)->as.decl.dtype.canonical = wind_intern_type(&((Program *)u->program)->type_table,
                (WindTypeShape){.kind = WIND_TYPE_ARRAY, .element = type.elem, .length = (uint64_t)size});
            ((Stmt *)s)->scalar_count = (uint64_t)size;
            return 1;
        case CK_LIST: {
            VType leaf = type;
            while (leaf.ck == CK_LIST) leaf = hosted_type_view(q->types, leaf.elem);
            if (hosted_is_fixed(leaf.elem)) return hosted_check_error(q, "fixed-width list elements are not supported");
            if (!init) return 1;
            TypeId expected = hosted_type_id(q->types, type);
            return init_value(u, q, init, expected);
        }
        case CK_DICT:
            if (hosted_is_fixed(type.key) || hosted_is_fixed(type.elem))
                return hosted_check_error(q, "fixed-width dictionary keys and values are not supported");
            if (!init) return 1;
            return init_value(u, q, init, hosted_type_id(q->types, type));
        default:
            return !init || init_value(u, q, init, type.elem);
    }
}

static int stmt(HostedUnit *u, const HostedTypeQuery *q, const Stmt *s);

static int assignment(HostedUnit *u, const HostedTypeQuery *q, Stmt *s) {
    Expr *target = s->as.assign.target, *value = s->as.assign.value;
    if (!expr(u, q, target, WT_UNKNOWN)) return 0;
    const char *problem = wind_check_store_place(target, u->function);
    while (target->kind == EX_GROUP) target = target->as.group.inner;
    TypeId want = target->resolved_type;
    if (problem) {
        if (target->place.kind == WIND_PLACE_NONE) {
            if (target->kind == EX_INDEX) problem = "indexed assignment requires an array, list or dictionary";
            else if (wind_is_fixed_integer(want)) problem = "assignment requires an addressable integer";
            else problem = "assignment supported to a variable or element a[i]";
        }
        return hosted_check_error(q, "%s", problem);
    }
    TokenKind op = s->as.assign.op;
    VType collection = target->place.kind == WIND_PLACE_ELEMENT ? target->as.index.coll->resolved_view : vt_scalar(WT_UNKNOWN);
    CKind kind = collection.ck;
    if (kind == CK_LIST || kind == CK_DICT) {
        if (op != TK_ASSIGN) return hosted_check_error(q, "%s: only '=' is supported for elements (not +=)", kind == CK_LIST ? "list" : "dict");
        if (!(kind == CK_LIST ? list_element(u, q, value, want) : dictionary_value(u, q, value, want, "dictionary value"))) return 0;
    } else if (target->resolved_view.ck == CK_ARRAY || (target->resolved_view.ck != CK_SCALAR && op != TK_ASSIGN)) {
        return hosted_check_error(q, "collection assignment requires '=' and matching list or dictionary types");
    } else if (!expr(u, q, value, target->record_field ? WT_UNKNOWN : want)) return 0;
    TypeId have = value->resolved_type;
    if (target->record_field && (target->as.dot.obj->kind != EX_IDENT || op != TK_ASSIGN || want != have))
        return hosted_check_error(q, "C record field assignment requires a named variable, '=' and a value of type `%s`", hosted_type_name(q->types, want));
    if (op != TK_ASSIGN && !wind_is_numeric(want))
        return hosted_check_error(q, "compound assignment requires a numeric %s", kind == CK_ARRAY ? "array element" : target->place.kind == WIND_PLACE_FIELD ? "field" : "variable");
    if (op != TK_ASSIGN && !wind_is_numeric(have))
        return hosted_check_error(q, "expected `%s`, found `%s`", hosted_type_name(q->types, want), hosted_type_name(q->types, have));
    problem = wind_check_compound(want, have, op);
    if (problem) return hosted_check_error(q, "%s", problem);
    if (target->resolved_view.ck == CK_SCALAR && value->resolved_view.ck != CK_SCALAR)
        return hosted_check_error(q, "expected a scalar value, found a collection");
    if (!wind_bind_store(u->program, s, kind == CK_SCALAR && target->resolved_view.ck == CK_SCALAR)) {
        if (target->resolved_view.ck != CK_SCALAR)
            return hosted_check_error(q, "collection assignment requires '=' and matching list or dictionary types");
        if (kind == CK_ARRAY) return hosted_check_collection_value(q, want, have, "array element");
        return hosted_check_error(q, "expected `%s`, found `%s`", hosted_type_name(q->types, want), hosted_type_name(q->types, have));
    }
    return hosted_check_store_conversion(q, value);
}

static int local_decl(HostedUnit *u, const HostedTypeQuery *q, const Stmt *s) {
    if (hosted_normalize_member_decl(q, u->names, (Stmt *)s))
        return s->kind == ST_ASSIGN ? assignment(u, q, (Stmt *)s) : expr(u, q, s->as.expr.expr, WT_UNKNOWN);
    VType type;
    if (!u->function && !u->block_depth && !s->as.decl.is_global &&
        !hosted_names_current(u->names, s->as.decl.name) && hosted_names_symbol(u->names, s->as.decl.name))
        return hosted_check_error(q, "variable '%s' is already declared in this scope", s->as.decl.name);
    if (!hosted_local_decl_type(q, u->names, s, u->program->nnative != 0,
                                                 &type)) return 0;
    if (!initializer(u, q, s, type) || !add_local(u, q, s->as.decl.name, type, s->as.decl.is_const, s))
        return 0;
    ((Stmt *)s)->symbol = hosted_names_current(u->names, s->as.decl.name)->id;
    if (u->function && u->function->as.func.object_receiver && u->function->as.func.constructor &&
        s == u->function->as.func.body.items[0]) ((Stmt *)u->function)->as.func.self_symbol = s->symbol;
    return 1;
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

static int block(HostedUnit *u, const HostedTypeQuery *q, const Block *b, const char *name, WType type, SymbolId *symbol) {
    HostedScope scope = hosted_names_enter(u->names);
    u->block_depth++;
    int ok = !name || add_local(u, q, name, hosted_type_view(q->types, type), 0, NULL);
    if (ok && name) *symbol = hosted_names_current(u->names, name)->id;
    if (ok) ok = body(u, b, q->source);
    u->block_depth--;
    hosted_names_leave(u->names, scope);
    return ok;
}

static int loop_body(HostedUnit *u, const HostedTypeQuery *q, const Block *b, const char *name, WType type, SymbolId *symbol) {
    u->loop_depth++;
    int ok = block(u, q, b, name, type, symbol);
    u->loop_depth--;
    return ok;
}

static int hosted_has_value(const void *names, const char *name) {
    return hosted_names_symbol(names, name) != NULL;
}

static int stmt(HostedUnit *u, const HostedTypeQuery *q, const Stmt *s) {
    if (!wind_resolve_struct_decl(u->program, (Stmt *)s, u->function, hosted_has_value, u->names, q->source, q->diags)) return 0;
    switch (s->kind) {
        case ST_VAR_DECL: return local_decl(u, q, s);
        case ST_ASSIGN: return assignment(u, q, (Stmt *)s);
        case ST_IF:
            for (int i = 0; i < s->as.iff.nclauses; i++) {
                const IfClause *clause = &s->as.iff.clauses[i];
                if (!flow_operand(u, q, clause->cond, 1) ||
                    !block(u, q, &clause->body, NULL, WT_UNKNOWN, NULL)) return 0;
            }
            return !s->as.iff.has_else || block(u, q, &s->as.iff.else_b, NULL, WT_UNKNOWN, NULL);
        case ST_WHILE:
            return flow_operand(u, q, s->as.whilel.cond, 1) &&
                   loop_body(u, q, &s->as.whilel.body, NULL, WT_UNKNOWN, NULL);
        case ST_REPEAT:
            return flow_operand(u, q, s->as.repeatl.count, 0) &&
                   loop_body(u, q, &s->as.repeatl.body, NULL, WT_UNKNOWN, NULL);
        case ST_FOR: {
            return flow_operand(u, q, s->as.forr.from, 0) && flow_operand(u, q, s->as.forr.to, 0) &&
                   loop_body(u, q, &s->as.forr.body, s->as.forr.var, WT_INT, &((Stmt *)s)->symbol);
        }
        case ST_LOOP: {
            VType v = hosted_collection_type(q, s->as.loopl.coll);
            if (v.elem == WT_ERROR) return 0;
            if (v.ck != CK_LIST && v.ck != CK_DICT)
                return hosted_check_error(q, "loop..in is supported over lists and dicts");
            return expr(u, q, s->as.loopl.coll, WT_UNKNOWN) &&
                   loop_body(u, q, &s->as.loopl.body, s->as.loopl.var, v.ck == CK_LIST ? v.elem : v.key, &((Stmt *)s)->symbol);
        }
        case ST_RETURN: {
            if (u->defer_depth) return hosted_check_error(q, "return cannot leave a defer block");
            if (u->function) {
                if (s->as.ret.value && !expr(u, q, s->as.ret.value, u->function->as.func.result_type)) return 0;
                return wind_check_hosted_return(q, u->function, s);
            } else if (!plain(q, s->as.ret.value, "as a program exit status", "as a program exit status")) return 0;
            return !s->as.ret.value || expr(u, q, s->as.ret.value, WT_UNKNOWN);
        }
        case ST_TRY:
            return block(u, q, &s->as.tryc.body, NULL, WT_UNKNOWN, NULL) &&
                   block(u, q, &s->as.tryc.catch_b, s->as.tryc.catch_var, WT_STR, &((Stmt *)s)->symbol);
        case ST_THROW:
            return plain(q, s->as.throwc.value, "as exceptions", "as an exception") &&
                   expr(u, q, s->as.throwc.value, WT_UNKNOWN);
        case ST_DEFER: {
            if (s->as.defer.function_scope) {
                if (u->defer_depth) return hosted_check_error(q, "defer.func is not allowed inside a defer block");
                if (!u->function) return hosted_check_error(q, "defer.func requires an enclosing function");
            }
            int loops = u->loop_depth;
            u->loop_depth = 0;
            ++u->defer_depth;
            int ok = block(u, q, &s->as.defer.body, NULL, WT_UNKNOWN, NULL);
            --u->defer_depth;
            u->loop_depth = loops;
            return ok;
        }
        case ST_BREAK: case ST_CONTINUE:
            return u->loop_depth || hosted_check_error(q, "%s is only allowed inside a loop",
                                                        s->kind == ST_BREAK ? "break" : "continue");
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
        hosted_names_set_module(u->names, s->module);
        if (!initializer(u, &q, s, hosted_names_global(u->names, s)->value)) return 0;
    }
    for (int i = 0; i < b->n; i++) {
        const Stmt *f = b->items[i];
        if (f->kind != ST_FUNC) continue;
        hosted_names_set_module(u->names, f->as.func.hosted_module);
        hosted_names_set_function(u->names, f);
        u->function = f;
        u->has_try = hosted_block_has_try(&f->as.func.body);
        if (u->has_try) hosted_analysis_record(u->analysis, HA_TRY, &f->as.func.body, &u->has_try, sizeof u->has_try);
        HostedTypeQuery q = stmt_query(u, f);
        HostedScope scope = hosted_names_enter(u->names);
        if (f->as.func.owner_type < 0 && !f->as.func.constructor && !(f->as.func.flags & WIND_STATIC) &&
            !add_local(u, &q, "self", vt_scalar(f->as.func.owner_type), 0, NULL)) return 0;
        if (f->as.func.owner_type < 0 && !f->as.func.constructor && !(f->as.func.flags & WIND_STATIC))
            ((Stmt *)f)->as.func.self_symbol = hosted_names_current(u->names, "self")->id;
        for (int j = 0; j < f->as.func.nparams; j++) {
            const Param *p = &f->as.func.params[j];
            if (!add_local(u, &q, p->name, hosted_type_view(q.types, p->resolved), 0, NULL)) return 0;
            ((Param *)p)->symbol = hosted_names_current(u->names, p->name)->id;
        }
        if (!body(u, &f->as.func.body, q.source)) return 0;
        hosted_names_leave(u->names, scope);
    }
    u->function = NULL;
    hosted_names_set_module(u->names, 0);
    hosted_names_set_function(u->names, NULL);
    u->has_try = hosted_block_has_try(b);
    if (u->has_try) hosted_analysis_record(u->analysis, HA_TRY, b, &u->has_try, sizeof u->has_try);
    for (int i = 0; i < u->program->nglobals; i++) {
        const Stmt *s = u->program->globals[i];
        if (s->as.decl.dtype.kind == DT_ARRAY) continue;
        HostedTypeQuery q = stmt_query(u, s);
        hosted_names_set_module(u->names, s->module);
        if (!initializer(u, &q, s, hosted_names_global(u->names, s)->value)) return 0;
    }
    hosted_names_set_module(u->names, 0);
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
    int ok = hosted_names_register_functions(names, program, diags) &&
             hosted_register_globals(types, names, program, diags) && unit(&u) && diags->count == before;
    if (ok) return analysis;
    hosted_analysis_destroy(analysis);
    return NULL;
}
