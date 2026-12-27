// SPDX-License-Identifier: GPL-3.0-only

#include <string.h>
#include <stdlib.h>

#include "common/fixedint.h"
#include "sema/hostedanalysis.h"
#include "sema/nominal.h"
#include "modules/modules.h"
#include "sema/expression.h"
#include "sema/hostedstdlib.h"
#include "sema/cfg.h"
#include "sema/operands.h"

typedef struct Loan {
    SymbolId owner;
    struct Loan *next;
} Loan;

typedef struct IterationBorrow {
    const struct IterationBorrow *outer;
    const SymbolId *symbol;
    WindOwnership ownership;
} IterationBorrow;

typedef struct {
    const IterationBorrow *iteration;
    Loan *loans, *function_loans, **capture;
    const Expr *resource_init, *resource_move, *spawn;
    SymbolId *guard;
    WindOwnership guarded;
    const Program *program;
    HostedAnalysis *analysis;
    HostedNames *names;
    HostedTypes *types;
    WindDiagnostics *diags;
    const Stmt *function;
    int wgc, has_try, loop_depth, block_depth, defer_depth, function_capture, locked;
} HostedUnit;

static void release_loans(HostedUnit *u, Loan *until) {
    while (u->loans != until) {
        Loan *old = u->loans;
        u->loans = old->next;
        free(old);
    }
}

static void release_function_loans(HostedUnit *u) {
    while (u->function_loans) {
        Loan *old = u->function_loans;
        u->function_loans = old->next;
        free(old);
    }
}

static int borrowed(const HostedUnit *u, SymbolId id) {
    for (Loan *l = u->loans; l; l = l->next) if (l->owner == id) return 1;
    for (Loan *l = u->function_loans; l; l = l->next) if (l->owner == id) return 1;
    return 0;
}

static int expr(HostedUnit *u, const HostedTypeQuery *q, const Expr *e, WType expected);
static int hosted_has_value(const void *names, const char *name);
static int transferable_value(TypeId type);

static int ownership_matches(const HostedTypeQuery *q, WindOwnership want, const Expr *value);

static int graph_reference(const Program *p, TypeId type) {
    const WindTypeShape *shape = wind_type_shape(&p->type_table, type);
    return shape && (shape->kind == WIND_TYPE_LIST || shape->kind == WIND_TYPE_DICT ||
                     shape->declaration);
}

static int owned_type_visit(const Program *p, TypeId type) {
    if (transferable_value(type) || wind_is_shared(&p->type_table, type)) return 1;
    const WindTypeShape *shape = wind_type_shape(&p->type_table, type);
    if (!shape) return 0;
    if (shape->kind == WIND_TYPE_LIST || shape->kind == WIND_TYPE_DICT)
        return owned_type_visit(p, shape->element);
    const WindStruct *object = shape->declaration;
    if (!object) return 0;
    if (object->graph_visiting) return 1;
    ((WindStruct *)object)->graph_visiting = 1;
    int ok = 1;
    for (const WindStruct *base = object; base && ok; base = wind_nominal_by_id(p, base->base))
        for (int i = 0; i < base->nfields && ok; ++i) ok = owned_type_visit(p, base->fields[i].resolved);
    if (object->kind != WIND_NOMINAL_STRUCT)
        for (int i = 0; i < p->nstructures && ok; ++i) {
            const WindStruct *sub = &p->structures[i];
            if (sub->kind == WIND_NOMINAL_CLASS && !sub->abstract && sub != object &&
                wind_reference_distance(p, type, sub->id) >= 0)
                ok = owned_type_visit(p, sub->id);
        }
    return ok;
}

static int owned_type(const Program *p, TypeId type) {
    int ok = owned_type_visit(p, type);
    for (int i = 0; i < p->nstructures; ++i) p->structures[i].graph_visiting = 0;
    return ok;
}

static WindOwnership projection(WindOwnership parent) {
    return parent == WIND_UNIQUE ? WIND_BORROW_MUT : parent;
}

static int fresh_object(const Expr *value);
static const Expr *graph_root(const Expr *e);
static int graph_insert(const Program *p, const Expr *owner, const Expr *value);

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
    return hosted_check_dictionary_value(q, want, e, role) && expr(u, q, e, want) && ownership_matches(q, WIND_LOCAL, e) && wind_bind_value(u->program, e, want, 0);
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
           expr(u, q, e, want) && ownership_matches(q, WIND_LOCAL, e) && wind_bind_value(u->program, (Expr *)e, want, 0);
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
    if (binding->transferable && binding->result_resource && !binding->discard_result) {
        if (u->resource_init != call)
            return hosted_check_error(q, "transferable resource requires a local owner");
        ((Expr *)call)->ownership = WIND_UNIQUE;
        ((Program *)u->program)->threads = 1;
    }
    hosted_analysis_record(u->analysis, HA_BINDING, call, &resolved, sizeof resolved);
    for (int i = 0; i < resolved.function.nargs; i++) {
        if (plan->arg_index[i] < 0) continue;
        Expr *arg = call->as.call.args[plan->arg_index[i]];
        WType expected = plan->arg_types[i];
        if (plan->callback[i] < 0 && !expr(u, q, arg, wind_is_fixed_integer(expected) ? expected : WT_UNKNOWN))
            return 0;
        if (binding->arg_resources[i] && arg->ownership == WIND_UNIQUE) {
            if (arg->kind != EX_IDENT || u->defer_depth)
                return hosted_check_error(q, "native resource requires a named owner");
            if (binding->consumes_resource) ((Expr *)call)->consumed_resource = arg->symbol;
        } else if (!ownership_matches(q, WIND_LOCAL, arg)) return 0;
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
    const HostedSymbol *local = hosted_names_local(u->names, module);
    const WindTypeTable *table = &u->program->type_table;
    if (local && wind_is_shared(table, local->value.elem)) {
        TypeId shared = local->value.elem;
        const StdlibFunction *op = shared_method(wind_shared_kind(table, shared), name);
        if (!op || n != op->nargs) return hosted_check_error(q, "invalid synchronization operation or argument count");
        if (!u->locked && !strcmp(op->entry, "wind_cond_wait"))
            return hosted_check_error(q, "condition wait requires a lock");
        if (!expr(u, q, obj, WT_UNKNOWN)) return 0;
        int receives_into = shared == WT_CHANNEL_INT && !strcmp(name, "try_recv");
        if (receives_into)
            shared = wind_intern_type(&((Program *)u->program)->type_table, (WindTypeShape){
                .kind = WIND_TYPE_SHARED, .element = WT_INT, .key = WT_CHANNEL_INT});
        if (receives_into && shared == WT_ERROR) return hosted_check_error(q, "too many synchronization types");
        WindTypeShape shape = shared < 0 ? *wind_type_shape(table, shared) : (WindTypeShape){0};
        if (shared < 0) {
            if (shape.element >= WT_C_RESOURCE_BASE && !strcmp(name, "recv") && u->resource_init != call)
                return hosted_check_error(q, "resource received from a channel requires a local owner");
            ((Expr *)call)->sync_type = shared;
            if (op->result == WT_INT) ((Expr *)call)->ownership = (WindOwnership)shape.length;
        }
        for (int i = 0; i < n; i++) {
            Expr *arg = call->as.call.args[i];
            if (shared < 0 && !strcmp(name, "try_recv")) {
                if (!expr(u, q, arg, shape.element)) return 0;
                if (arg->kind != EX_IDENT || arg->binding_const || arg->global_slot || arg->resolved_type != shape.element ||
                    arg->ownership != (WindOwnership)shape.length || borrowed(u, arg->symbol))
                    return hosted_check_error(q, "try_recv requires a writable local destination");
            } else {
                const Expr *prior_move = u->resource_move, *prior_init = u->resource_init;
                if (shared < 0 && shape.element >= WT_C_RESOURCE_BASE)
                    u->resource_move = u->resource_init = arg;
                int ok = init_value(u, q, arg, shared < 0 ? shape.element : op->args[i]) &&
                         ownership_matches(q, (WindOwnership)shape.length, arg);
                u->resource_move = prior_move;
                u->resource_init = prior_init;
                if (!ok) return 0;
            }
        }
        ((Program *)u->program)->threads = 1;
        return runtime_call(call, obj, op->entry, n, WIND_CALL_DIRECT);
    }
    if (local && local->decl && local->decl->task_worker) {
        if (n || u->defer_depth) return hosted_check_error(q, "invalid thread handle use");
        const char *entry = !strcmp(name, "join") ? "wind_task_join" :
                            !strcmp(name, "request_stop") ? "wind_task_stop" :
                            !strcmp(name, "is_finished") ? "wind_task_finished" : NULL;
        if (!entry) return hosted_check_error(q, "unknown thread operation");
        if (!strcmp(name, "join") && local->decl->task_worker->as.func.result_type >= WT_C_RESOURCE_BASE &&
            u->resource_init != call)
            return hosted_check_error(q, "resource returned by join requires a local owner");
        ((Expr *)obj)->symbol = local->id;
        ((Expr *)obj)->place.kind = WIND_PLACE_SLOT;
        ((Expr *)obj)->resolved_type = WT_THREAD;
        ((Expr *)obj)->resolved_view = vt_scalar(WT_THREAD);
        ((Expr *)obj)->sem_checked = 1;
        ((Expr *)call)->task_worker = local->decl->task_worker;
        if (!strcmp(name, "join")) ((Expr *)call)->ownership = local->decl->task_worker->as.func.ret.ownership;
        return runtime_call(call, obj, entry, 0, WIND_CALL_DIRECT);
    }
    const StdlibFunction *standard = stdlib_function(module, name);
    if (standard && !hosted_has_value(u->names, module)) {
        if (!strncmp(standard->entry, "wind_thread_", 12) || wind_shared_type(standard->result))
            ((Program *)u->program)->threads = 1;
        if (call->sync_type < 0) {
            WindTypeShape shape = *wind_type_shape(table, call->sync_type);
            if (shape.key != standard->result || n != 1)
                return hosted_check_error(q, "invalid synchronization constructor");
            Expr *arg = call->as.call.args[0];
            int channel = shape.key == WT_CHANNEL_INT;
            if (!init_value(u, q, arg, channel ? WT_INT : shape.element) ||
                !ownership_matches(q, channel ? WIND_LOCAL : (WindOwnership)shape.length, arg)) return 0;
            return runtime_call(call, NULL, standard->entry, n, WIND_CALL_DIRECT);
        }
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
            Expr *arg = call->as.call.args[0];
            if (!expr(u, q, obj, WT_UNKNOWN)) return 0;
            if (obj->ownership == WIND_FROZEN || obj->ownership == WIND_BORROW)
                return hosted_check_error(q, "cannot modify a read-only list");
            if (obj->ownership) {
                if (borrowed(u, graph_root(obj)->symbol) || !init_value(u, q, arg, v.elem)) return hosted_check_error(q, "cannot insert into borrowed list");
                if (!graph_insert(u->program, obj, arg)) return hosted_check_error(q, "external reference would violate graph ownership");
            } else if (!list_element(u, q, arg, v.elem)) return 0;
            return runtime_call(call, obj, "_wl_push_", 1, WIND_CALL_LIST_ADD);
        }
        if (!strcmp(name, "pop")) {
            if (!expr(u, q, obj, WT_UNKNOWN)) return 0;
            if (obj->ownership == WIND_FROZEN || obj->ownership == WIND_BORROW ||
                (obj->ownership && borrowed(u, graph_root(obj)->symbol)))
                return hosted_check_error(q, "cannot modify a read-only or borrowed list");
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

enum { NO_ESCAPE = 1, READ_ONLY = 2 };

static int fresh_object(const Expr *value) {
    if (value->call_plan.form != WIND_CALL_OBJECT_NEW || !value->call_plan.target) return 0;
    ((Stmt *)value->call_plan.target)->as.func.receiver_required |= NO_ESCAPE;
    return 1;
}

static const Expr *graph_root(const Expr *e) {
    while (e && (e->kind == EX_DOT || e->kind == EX_GROUP || e->kind == EX_INDEX))
        e = e->kind == EX_DOT ? e->as.dot.obj : e->kind == EX_INDEX ? e->as.index.coll : e->as.group.inner;
    return e;
}

static int fresh_graph(const Program *p, const Expr *value) {
    while (value->kind == EX_GROUP) value = value->as.group.inner;
    if (fresh_object(value)) return 1;
    if (value->kind == EX_LIST) {
        for (int i = 0; i < value->as.list.n; ++i) {
            const Expr *item = value->as.list.items[i];
            if (graph_reference(p, item->resolved_type) && !item->null_literal && !fresh_graph(p, item)) return 0;
        }
        return 1;
    }
    if (value->kind == EX_STRUCT) {
        for (int i = 0; i < value->as.structure.n; ++i) {
            const Expr *field = value->as.structure.values[i];
            if (graph_reference(p, field->resolved_type) && !field->null_literal && !fresh_graph(p, field)) return 0;
        }
        return 1;
    }
    return value->kind == EX_DICT;
}

static int graph_insert(const Program *p, const Expr *owner, const Expr *value) {
    const Expr *root = graph_root(owner);
    return !graph_reference(p, value->resolved_type) || value->null_literal ||
           value->move || fresh_graph(p, value) ||
           (root->symbol && graph_root(value)->symbol == root->symbol && value->ownership != WIND_FROZEN);
}

static int ownership_matches(const HostedTypeQuery *q, WindOwnership want, const Expr *value) {
    if (!value) return !want || hosted_check_error(q, "ownership requires an initializer");
    if (want == WIND_UNIQUE) {
        while (value->kind == EX_GROUP) value = value->as.group.inner;
        if (fresh_graph(hosted_types_program(q->types), value) || value->move ||
            (value->kind == EX_CALL && value->ownership == WIND_UNIQUE)) return 1;
        return hosted_check_error(q, "unique ownership requires a fresh object or move");
    }
    if (want == WIND_BORROW || want == WIND_BORROW_MUT) {
        if (value->kind != EX_IDENT || !(value->ownership == WIND_UNIQUE ||
            value->ownership == WIND_BORROW_MUT || (want == WIND_BORROW && value->ownership == WIND_BORROW)))
            return hosted_check_error(q, "expected a compatible exclusive owner or borrow");
        return 1;
    }
    return want == value->ownership || hosted_check_error(q, "ownership mismatch or escaping reference");
}

typedef struct {
    SymbolId owner;
    int exclusive, conflict;
} ArgumentLoan;

static void borrowed_argument(const Expr *e, void *ctx) {
    ArgumentLoan *l = ctx;
    if (!e || l->conflict) return;
    if (e->move && e->as.call.args[0]->symbol == l->owner) l->conflict = 1;
    if (l->exclusive && e->symbol == l->owner) l->conflict = 1;
    if (e->kind == EX_CALL && e->call_plan.target) {
        for (int i = 0; i < e->as.call.nargs && i < e->call_plan.target->as.func.nparams; i++)
            if (e->call_plan.target->as.func.params[i].type.ownership == WIND_BORROW_MUT &&
                e->as.call.args[i]->symbol == l->owner) l->conflict = 1;
        if (e->call_plan.receiver && graph_root(e->call_plan.receiver)->symbol == l->owner)
            l->conflict = 1;
    }
    wind_visit_operands(e, borrowed_argument, l);
}

static int user_call(HostedUnit *u, const HostedTypeQuery *q, const Expr *call, const Stmt *function, const Expr *receiver) {
    if (!wind_check_hosted_call(q, function, call->as.call.nargs)) return 0;
    if (function->as.func.result_type >= WT_C_RESOURCE_BASE && call != u->spawn)
        return hosted_check_error(q, "native resource result requires a spawn boundary");
    for (int i = 0; i < call->as.call.nargs; i++) {
        Expr *arg = call->as.call.args[i];
        const Expr *prior_move = u->resource_move, *prior_init = u->resource_init;
        if (function->as.func.params[i].resolved >= WT_C_RESOURCE_BASE) {
            if (call != u->spawn) return hosted_check_error(q, "resource transfer requires a spawn boundary");
            u->resource_move = u->resource_init = arg;
        }
        if (!expr(u, q, arg, function->as.func.params[i].resolved) ||
            !wind_check_hosted_argument(q, function, i, arg) ||
            !ownership_matches(q, function->as.func.params[i].type.ownership, arg)) return 0;
        u->resource_move = prior_move;
        u->resource_init = prior_init;
        if (function->as.func.params[i].type.ownership == WIND_BORROW_MUT && borrowed(u, arg->symbol))
            return hosted_check_error(q, "owner borrowed by defer");
        for (int j = 0; j < i; j++) {
            WindOwnership prior = function->as.func.params[j].type.ownership;
            if (prior != WIND_BORROW && prior != WIND_BORROW_MUT) continue;
            ArgumentLoan loan = {call->as.call.args[j]->symbol, prior == WIND_BORROW_MUT, 0};
            borrowed_argument(arg, &loan);
            if (loan.conflict || (arg->symbol == loan.owner &&
                                  function->as.func.params[i].type.ownership == WIND_BORROW_MUT))
                return hosted_check_error(q, "overlapping borrow or move");
        }
        if (receiver && receiver->ownership && receiver->ownership != WIND_FROZEN) {
            ArgumentLoan loan = {graph_root(receiver)->symbol, 1, 0};
            if (loan.owner) borrowed_argument(arg, &loan);
            if (loan.conflict) return hosted_check_error(q, "receiver is already borrowed");
        }
    }
    ((Expr *)call)->ownership = function->as.func.ret.ownership;
    wind_bind_call((Expr *)call, function, receiver);
    return 1;
}

static int nonblocking(const Program *program, const Expr *call) {
    if (call->move || call->freeze) return 1;
    const WindCallPlan *plan = &call->call_plan;
    int cursor = 0, found = 0;
    const Stmt *target;
    while ((target = wind_next_call_target(program, plan, &cursor))) {
        if (target->as.func.no_body) return 0;
        if (!target->as.func.lock_reachable) ((Stmt *)target)->as.func.lock_reachable = 1;
        found = 1;
    }
    if (found) return 1;
    if (!plan->runtime || !plan->receiver) return 0;
    TypeId receiver = wind_shared_kind(&program->type_table, plan->receiver->resolved_type);
    return receiver == WT_ATOMIC_INT || receiver == WT_CONDVAR;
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
        if (binding.receiver && binding.receiver->ownership) {
            const Expr *root = graph_root(binding.receiver);
            unsigned required = NO_ESCAPE;
            if (borrowed(u, root->symbol)) required |= READ_ONLY;
            if (binding.receiver->ownership == WIND_FROZEN || binding.receiver->ownership == WIND_BORROW)
                required |= READ_ONLY;
            const Stmt *target;
            int cursor = 0, found = 0;
            while ((target = wind_next_call_target(u->program, &call->call_plan, &cursor))) {
                ((Stmt *)target)->as.func.receiver_required |= required;
                found = 1;
            }
            if (!found) return hosted_check_error(q, "unknown receiver effect");
        }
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
    if (n == 1 && (!strcmp(name, "move") || !strcmp(name, "freeze"))) {
        Expr *arg = call->as.call.args[0];
        if (!expr(u, q, arg, WT_UNKNOWN)) return 0;
        int transfer = arg->resolved_type >= WT_C_RESOURCE_BASE && !strcmp(name, "move") && u->resource_move == call;
        if (!transfer && !graph_reference(u->program, arg->resolved_type))
            return hosted_check_error(q, "expected a managed graph or transferable resource");
        Expr *result = (Expr *)call;
        if (!strcmp(name, "move")) {
            if (arg->kind != EX_IDENT || arg->ownership != WIND_UNIQUE || borrowed(u, arg->symbol) || u->defer_depth || arg->binding_const)
                return hosted_check_error(q, "move requires a unique local owner");
            result->move = 1;
            result->ownership = WIND_UNIQUE;
        } else {
            if (!owned_type(u->program, arg->resolved_type))
                return hosted_check_error(q, "cannot prove deep immutability for this type");
            ((Program *)u->program)->threads = 1;
            result->freeze = 1;
            result->ownership = WIND_FROZEN;
        }
        return 1;
    }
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
    return init_value(c->unit, c->query, value, type) && ownership_matches(c->query, WIND_LOCAL, value);
}

static int check_expression(HostedUnit *u, const HostedTypeQuery *q, const Expr *e, WType expected) {
    switch (e->kind) {
        case EX_FRAC: case EX_STR: return 1;
        case EX_IDENT: case EX_TYPED: {
            VType v = hosted_collection_type(q, e);
            const char *name = e->kind == EX_IDENT ? e->as.ident : e->as.typed.name;
            const HostedSymbol *symbol = hosted_names_symbol(u->names, name);
            if (symbol && symbol->value.elem == WT_THREAD)
                return hosted_check_error(q, "a thread handle cannot be copied or captured");
            if (!symbol && e->kind == EX_IDENT && !strcmp(name, "null")) {
                ((Expr *)e)->null_literal = 1;
                return 1;
            }
            if (symbol) {
                ((Expr *)e)->symbol = symbol->id;
                ((Expr *)e)->binding_const = symbol->is_const;
                if (symbol->decl && symbol->decl->kind == ST_VAR_DECL)
                    ((Expr *)e)->ownership = symbol->decl->as.decl.dtype.base.ownership;
                else if (u->function) {
                    for (int i = 0; i < u->function->as.func.nparams; i++) {
                        const Param *p = &u->function->as.func.params[i];
                        if (p->symbol == symbol->id) ((Expr *)e)->ownership = p->type.ownership;
                    }
                }
                if (u->guard && *u->guard == symbol->id) ((Expr *)e)->ownership = u->guarded;
                for (const IterationBorrow *iter = u->iteration; iter; iter = iter->outer) {
                    if (*iter->symbol != symbol->id) continue;
                    if (u->function_capture && iter->ownership == WIND_BORROW)
                        return hosted_check_error(q, "iterator borrow cannot escape through defer.func");
                    ((Expr *)e)->ownership = iter->ownership;
                }
                if (e->ownership == WIND_UNIQUE && u->capture) {
                    Loan *loan = malloc(sizeof *loan);
                    if (!loan) { perror("allocate defer loan"); exit(1); }
                    *loan = (Loan){symbol->id, *u->capture};
                    *u->capture = loan;
                }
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
        case EX_CALL:
            if (!check_call(u, q, e)) return 0;
            return !u->locked || nonblocking(u->program, e) ||
                   hosted_check_error(q, "potentially blocking call inside a critical section");
        case EX_INDEX: {
            const Expr *obj = e->as.index.coll, *idx = e->as.index.idx;
            VType v = hosted_collection_type(q, obj);
            if (v.elem == WT_ERROR) return 0;
            if (v.ck == CK_SCALAR && v.elem != WT_STR)
                return hosted_check_error(q, "indexing requires a string, array, list or dictionary");
            if (v.ck != CK_DICT && !hosted_check_index(q, idx, v.ck)) return 0;
            if (!expr(u, q, obj, WT_UNKNOWN)) return 0;
            if (v.ck == CK_LIST && graph_reference(u->program, v.elem))
                ((Expr *)e)->ownership = projection(obj->ownership);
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
                if (structure < 0 || !expr(u, q, e->as.dot.obj, WT_UNKNOWN)) return 0;
                WindOwnership parent = e->as.dot.obj->ownership;
                const WindStruct *object = wind_nominal_by_id(u->program, e->field.owner);
                WindOwnership declared = object->fields[e->field.slot].type.ownership;
                if (declared) ((Expr *)e)->ownership = declared;
                else if (parent && graph_reference(u->program, field))
                    ((Expr *)e)->ownership = projection(parent);
                return 1;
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
        e->ownership = e->as.group.inner->ownership;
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
    if (type.ck == CK_SCALAR && type.elem < 0 && wind_is_shared(&u->program->type_table, type.elem)) {
        WindTypeShape shape = *wind_type_shape(&u->program->type_table, type.elem);
        if (shape.length && shape.element < WT_C_RESOURCE_BASE && !owned_type(u->program, shape.element))
            return hosted_check_error(q, "unsafe shared payload type");
        if (init && init->kind == EX_CALL && init->as.call.callee->kind == EX_DOT) {
            const Expr *obj = init->as.call.callee->as.dot.obj;
            const char *name = init->as.call.callee->as.dot.field;
            if (obj->kind == EX_IDENT && !strcmp(obj->as.ident, "thread") &&
                !hosted_has_value(u->names, "thread") && !hosted_names_alias(u->names, "thread", 6) &&
                (!strcmp(name, "channel") || !strcmp(name, "mutex") || !strcmp(name, "atomic")))
                init->sync_type = type.elem;
        }
    }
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
    const Expr *base = target;
    while (base->kind == EX_DOT || base->kind == EX_GROUP || base->kind == EX_INDEX)
        base = base->kind == EX_DOT ? base->as.dot.obj :
               base->kind == EX_GROUP ? base->as.group.inner : base->as.index.coll;
    if (base->ownership == WIND_UNIQUE && borrowed(u, base->symbol))
        return hosted_check_error(q, "owner borrowed by defer");
    for (const Expr *place = target; place; ) {
        if (place != target && (place->ownership == WIND_FROZEN || place->ownership == WIND_BORROW))
            return hosted_check_error(q, "cannot modify a read-only reference");
        if (place->kind == EX_DOT) place = place->as.dot.obj;
        else if (place->kind == EX_GROUP) place = place->as.group.inner;
        else if (place->kind == EX_INDEX) place = place->as.index.coll;
        else break;
    }
    if (base == target && (base->ownership == WIND_FROZEN || base->ownership == WIND_BORROW))
        return hosted_check_error(q, "cannot modify a read-only reference");
    if (target->ownership == WIND_BORROW_MUT && target->kind != EX_DOT)
        if (target->kind != EX_INDEX) return hosted_check_error(q, "cannot rebind a borrowed parameter");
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
    if (want >= WT_C_RESOURCE_BASE && target->ownership == WIND_UNIQUE) {
        if (target->kind != EX_IDENT || op != TK_ASSIGN)
            return hosted_check_error(q, "resource assignment requires a local owner");
        u->resource_init = u->resource_move = value;
        int ok = init_value(u, q, value, want) && ownership_matches(q, WIND_UNIQUE, value);
        u->resource_init = u->resource_move = NULL;
        if (ok) s->as.assign.plan.type = want;
        return ok;
    }
    VType collection = target->place.kind == WIND_PLACE_ELEMENT ? target->as.index.coll->resolved_view : vt_scalar(WT_UNKNOWN);
    CKind kind = collection.ck;
    if (kind == CK_LIST || kind == CK_DICT) {
        if (op != TK_ASSIGN) return hosted_check_error(q, "%s: only '=' is supported for elements (not +=)", kind == CK_LIST ? "list" : "dict");
        if (kind == CK_LIST && target->as.index.coll->ownership) {
            if (!init_value(u, q, value, want)) return 0;
        } else if (!(kind == CK_LIST ? list_element(u, q, value, want) :
                     dictionary_value(u, q, value, want, "dictionary value"))) return 0;
    } else if (target->resolved_view.ck == CK_ARRAY || (target->resolved_view.ck != CK_SCALAR && op != TK_ASSIGN)) {
        return hosted_check_error(q, "collection assignment requires '=' and matching list or dictionary types");
    } else if (!expr(u, q, value, target->record_field ? WT_UNKNOWN : want)) return 0;
    TypeId have = value->resolved_type;
    if (target->ownership == WIND_BORROW_MUT && (target->kind == EX_DOT || target->kind == EX_INDEX)) {
        if (!graph_insert(u->program, target, value))
            return hosted_check_error(q, "external reference would violate graph ownership");
    } else if (!ownership_matches(q, target->ownership, value)) return 0;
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

static int task_decl(HostedUnit *u, const HostedTypeQuery *q, Stmt *s, Expr *call) {
    if (!call->as.call.nargs ||
        (call->as.call.args[0]->kind != EX_IDENT && call->as.call.args[0]->kind != EX_DOT))
        return hosted_check_error(q, "thread.spawn requires a worker function");
    Expr probe = *call;
    probe.as.call.callee = call->as.call.args[0];
    probe.as.call.args++;
    probe.as.call.nargs--;
    const Stmt *worker = NULL;
    const Expr *entry = probe.as.call.callee;
    int resolved = entry->kind == EX_DOT ? hosted_resolve_qualified_call(q, &probe, &worker) :
        !hosted_names_symbol(u->names, entry->as.ident) && hosted_resolve_call(q, &probe, entry->as.ident, &worker);
    if (!resolved || !worker || !worker->as.func.worker || worker->as.func.member_owner)
        return hosted_check_error(q, "thread.spawn requires a worker function");
    u->spawn = &probe;
    if (!user_call(u, q, &probe, worker, NULL)) return 0;
    u->spawn = NULL;
    VType type = vt_scalar(WT_THREAD);
    if (!add_local(u, q, s->as.decl.name, type, 1, s)) return 0;
    s->as.decl.view = type;
    s->as.decl.is_const = 1;
    s->symbol = hosted_names_current(u->names, s->as.decl.name)->id;
    s->task_worker = worker;
    call->resolved_type = WT_THREAD;
    call->resolved_view = type;
    call->sem_checked = 1;
    ((Program *)u->program)->threads = 1;
    return 1;
}

static int local_decl(HostedUnit *u, const HostedTypeQuery *q, const Stmt *s) {
    if (hosted_normalize_member_decl(q, u->names, (Stmt *)s))
        return s->kind == ST_ASSIGN ? assignment(u, q, (Stmt *)s) : expr(u, q, s->as.expr.expr, WT_UNKNOWN);
    VType type;
    if (!u->function && !u->block_depth && !s->as.decl.is_global &&
        !hosted_names_current(u->names, s->as.decl.name) && hosted_names_symbol(u->names, s->as.decl.name))
        return hosted_check_error(q, "variable '%s' is already declared in this scope", s->as.decl.name);
    Expr *init = s->as.decl.init;
    if (s->as.decl.dtype.kind == DT_INFER && init && init->kind == EX_CALL &&
        init->as.call.callee->kind == EX_DOT && !strcmp(init->as.call.callee->as.dot.field, "spawn")) {
        if (u->locked) return hosted_check_error(q, "cannot spawn while holding a lock");
        const Expr *obj = init->as.call.callee->as.dot.obj;
        if (obj->kind == EX_IDENT && !strcmp(obj->as.ident, "thread") &&
            !hosted_has_value(u->names, "thread") && !hosted_names_alias(u->names, "thread", 6))
            return task_decl(u, q, (Stmt *)s, init);
    }
    if (!hosted_local_decl_type(q, u->names, s, u->program->nnative != 0,
                                                 &type)) return 0;
    if (type.elem >= WT_C_RESOURCE_BASE && s->as.decl.dtype.kind == DT_INFER) u->resource_init = init;
    if (!initializer(u, q, s, type) || !add_local(u, q, s->as.decl.name, type, s->as.decl.is_const, s))
        return 0;
    u->resource_init = NULL;
    if (s->as.decl.dtype.kind == DT_INFER && init) {
        const Expr *origin = init;
        while (origin->kind == EX_GROUP) origin = origin->as.group.inner;
        if (origin->kind == EX_CALL || init->ownership == WIND_FROZEN)
            ((Stmt *)s)->as.decl.dtype.base.ownership = init->ownership;
    }
    WindOwnership ownership = s->as.decl.dtype.base.ownership;
    if (ownership == WIND_UNIQUE && type.ck == CK_SCALAR && wind_struct_by_id(u->program, type.elem))
        ((Stmt *)s)->as.decl.dtype.nominal = type.elem;
    if (ownership && type.elem < WT_C_RESOURCE_BASE && (!graph_reference(u->program, hosted_type_id(q->types, type)) || !owned_type(u->program, hosted_type_id(q->types, type))))
        return hosted_check_error(q, "cannot prove exclusive ownership of the mutable graph");
    if (ownership == WIND_BORROW || ownership == WIND_BORROW_MUT)
        return hosted_check_error(q, "borrows are scoped to function parameters");
    if ((init || ownership != WIND_UNIQUE) && !ownership_matches(q, ownership, init)) return 0;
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
    Loan *before = u->loans;
    u->block_depth++;
    int ok = !name || add_local(u, q, name, hosted_type_view(q->types, type), 0, NULL);
    if (ok && name) *symbol = hosted_names_current(u->names, name)->id;
    if (ok) ok = body(u, b, q->source);
    release_loans(u, before);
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

static TypeId native_transfer_type(HostedUnit *, const HostedTypeQuery *, unsigned, TypeSyntax);

static int stmt(HostedUnit *u, const HostedTypeQuery *q, const Stmt *s) {
    if (s->kind == ST_VAR_DECL && s->as.decl.dtype.base.shared == WT_CHANNEL_INT) {
        unsigned module = u->function ? u->function->as.func.hosted_module : s->module;
        TypeId shared = native_transfer_type(u, q, module, s->as.decl.dtype.base);
        if (shared == WT_ERROR) return hosted_check_error(q, "could not resolve resource channel payload");
        if (shared < 0) {
            ((Stmt *)s)->as.decl.dtype.base.resolved = shared;
            ((Stmt *)s)->as.decl.dtype.nominal = shared;
        }
    }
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
        case ST_LOCK: {
            if (u->locked || u->defer_depth) return hosted_check_error(q, "nested or deferred lock");
            Expr *mutex = s->as.loopl.coll;
            if (!expr(u, q, mutex, WT_MUTEX_INT)) return 0;
            if (wind_shared_kind(&u->program->type_table, mutex->resolved_type) != WT_MUTEX_INT || mutex->kind != EX_IDENT)
                return hosted_check_error(q, "lock requires a named mutex");
            ((Program *)u->program)->threads = 1;
            u->locked = 1;
            const WindTypeShape *shape = wind_type_shape(&u->program->type_table, mutex->resolved_type);
            ((Stmt *)s)->scalar_type = shape ? shape->element : WT_INT;
            u->guard = &((Stmt *)s)->symbol;
            u->guarded = shape && shape->length == WIND_UNIQUE ? WIND_BORROW_MUT :
                         shape && shape->length == WIND_FROZEN ? WIND_FROZEN : WIND_LOCAL;
            int ok = block(u, q, &s->as.loopl.body, s->as.loopl.var, shape ? shape->element : WT_INT, u->guard);
            u->guard = NULL;
            u->locked = 0;
            return ok;
        }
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
            const Expr *collection = s->as.loopl.coll;
            if (!expr(u, q, collection, WT_UNKNOWN)) return 0;
            TypeId type = v.ck == CK_LIST ? v.elem : v.key;
            SymbolId *id = &((Stmt *)s)->symbol;
            if (!collection->ownership)
                return loop_body(u, q, &s->as.loopl.body, s->as.loopl.var, type, id);
            Loan *before = u->loans;
            const Expr *root = graph_root(collection);
            if (root->symbol) {
                Loan *loan = malloc(sizeof *loan);
                if (!loan) { perror("allocate iterator borrow"); exit(1); }
                *loan = (Loan){root->symbol, before};
                u->loans = loan;
            }
            IterationBorrow iteration = {u->iteration, id, !graph_reference(u->program, type) ? WIND_LOCAL :
                collection->ownership == WIND_FROZEN ? WIND_FROZEN : WIND_BORROW};
            u->iteration = &iteration;
            int ok = loop_body(u, q, &s->as.loopl.body, s->as.loopl.var, type, id);
            u->iteration = iteration.outer;
            release_loans(u, before);
            return ok;
        }
        case ST_RETURN: {
            if (u->defer_depth) return hosted_check_error(q, "return cannot leave a defer block");
            if (u->function) {
                if (u->function->as.func.result_type >= WT_C_RESOURCE_BASE)
                    u->resource_move = u->resource_init = s->as.ret.value;
                if (s->as.ret.value && !expr(u, q, s->as.ret.value, u->function->as.func.result_type)) return 0;
                u->resource_move = u->resource_init = NULL;
                return wind_check_hosted_return(q, u->function, s) &&
                       ownership_matches(q, u->function->as.func.ret.ownership, s->as.ret.value);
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
            if (u->locked && s->as.defer.function_scope) return hosted_check_error(q, "guard cannot escape lock");
            if (s->as.defer.function_scope) {
                if (u->defer_depth) return hosted_check_error(q, "defer.func is not allowed inside a defer block");
                if (!u->function) return hosted_check_error(q, "defer.func requires an enclosing function");
            }
            int loops = u->loop_depth;
            u->loop_depth = 0;
            ++u->defer_depth;
            Loan *captures = NULL;
            Loan **outer = u->capture;
            int function_capture = u->function_capture;
            u->function_capture |= s->as.defer.function_scope;
            u->capture = &captures;
            int ok = block(u, q, &s->as.defer.body, NULL, WT_UNKNOWN, NULL);
            u->capture = outer;
            u->function_capture = function_capture;
            Loan **lifetime = s->as.defer.function_scope ? &u->function_loans : &u->loans;
            while (captures) {
                Loan *l = captures;
                captures = l->next;
                l->next = *lifetime;
                *lifetime = l;
            }
            --u->defer_depth;
            u->loop_depth = loops;
            return ok;
        }
        case ST_BREAK: case ST_CONTINUE:
            return u->loop_depth || hosted_check_error(q, "%s is only allowed inside a loop",
                                                        s->kind == ST_BREAK ? "break" : "continue");
        case ST_EXPR: return expr(u, q, s->as.expr.expr, WT_UNKNOWN);
        case ST_HTTP_SERVE:
            if (u->locked) return hosted_check_error(q, "cannot serve HTTP while holding a mutex");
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
        WindOwnership result = f->as.func.ret.ownership;
        if (f->as.func.result_type >= WT_C_RESOURCE_BASE &&
            (!f->as.func.worker || result != WIND_UNIQUE))
            return hosted_check_error(&q, "native result requires a unique worker result");
        if (result && f->as.func.result_type < WT_C_RESOURCE_BASE && (result == WIND_BORROW || result == WIND_BORROW_MUT ||
                       !graph_reference(u->program, f->as.func.result_type) || !owned_type(u->program, f->as.func.result_type) || f->as.func.member_owner))
            return hosted_check_error(&q, "invalid ownership for function result");
        HostedScope scope = hosted_names_enter(u->names);
        if (f->as.func.owner_type < 0 && !f->as.func.constructor && !(f->as.func.flags & WIND_STATIC) &&
            !add_local(u, &q, "self", vt_scalar(f->as.func.owner_type), 0, NULL)) return 0;
        if (f->as.func.owner_type < 0 && !f->as.func.constructor && !(f->as.func.flags & WIND_STATIC))
            ((Stmt *)f)->as.func.self_symbol = hosted_names_current(u->names, "self")->id;
        for (int j = 0; j < f->as.func.nparams; j++) {
            const Param *p = &f->as.func.params[j];
            if (p->type.ownership && p->resolved < WT_C_RESOURCE_BASE && (!graph_reference(u->program, p->resolved) || !owned_type(u->program, p->resolved) || f->as.func.member_owner))
                return hosted_check_error(&q, "invalid ownership for function parameter");
            if (!add_local(u, &q, p->name, hosted_type_view(q.types, p->resolved), 0, NULL)) return 0;
            ((Param *)p)->symbol = hosted_names_current(u->names, p->name)->id;
        }
        if (!body(u, &f->as.func.body, q.source)) return 0;
        release_loans(u, NULL);
        release_function_loans(u);
        hosted_names_leave(u->names, scope);
    }
    u->function = NULL;
    hosted_names_set_module(u->names, 0);
    hosted_names_set_function(u->names, NULL);
    u->has_try = hosted_block_has_try(b);
    if (u->has_try) hosted_analysis_record(u->analysis, HA_TRY, b, &u->has_try, sizeof u->has_try);
    for (int i = 0; i < u->program->nglobals; i++) {
        const Stmt *s = u->program->globals[i];
        HostedTypeQuery q = stmt_query(u, s);
        if (s->as.decl.dtype.base.ownership) return hosted_check_error(&q, "global cannot own a thread-local graph");
        if (s->as.decl.dtype.kind == DT_ARRAY) continue;
        hosted_names_set_module(u->names, s->module);
        if (!initializer(u, &q, s, hosted_names_global(u->names, s)->value)) return 0;
        if (!ownership_matches(&q, WIND_LOCAL, s->as.decl.init)) return 0;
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

typedef struct {
    HostedUnit *unit;
    const char *problem;
    int changed;
} WorkerCheck;

static void check_worker_expr(const Expr *e, void *context) {
    WorkerCheck *check = context;
    if (!e || check->problem) return;
    if (e->global_slot) {
        check->problem = "worker cannot access thread-bound global state";
        return;
    }
    if (e->kind == EX_CALL) {
        const HostedBindingCall *native = hosted_analysis_binding(check->unit->analysis, e);
        if (native && !native->function.worker_safe) {
            check->problem = "native call has no worker-safe contract";
            return;
        }
        if (native) {
            for (int i = 0; i < native->function.nargs; ++i) {
                if (native->plan.callback[i] < 0) continue;
                const Stmt *callback = e->as.call.args[native->plan.arg_index[i]]->call_plan.target;
                if (!callback->as.func.worker_reachable) {
                    ((Stmt *)callback)->as.func.worker_reachable = 1;
                    check->changed = 1;
                }
            }
        }
        int cursor = 0, found = 0;
        const Stmt *target;
        while ((target = wind_next_call_target(check->unit->program, &e->call_plan, &cursor))) {
            found = 1;
            if (!target->as.func.worker_reachable) {
                ((Stmt *)target)->as.func.worker_reachable = 1;
                check->changed = 1;
            }
        }
        if (!found && e->call_plan.form == WIND_CALL_DISPATCH)
            check->problem = "cannot prove thread safety of virtual call";
    }
    wind_visit_operands(e, check_worker_expr, check);
}

static int transferable_value(TypeId type) {
    return wind_shared_type(type) || type == WT_INT || type == WT_FRAC || type == WT_BOOL || type == WT_STR ||
           wind_is_fixed_integer(type);
}

static int sendable(const Program *p, TypeId type) {
    if (transferable_value(type) || wind_is_shared(&p->type_table, type)) return 1;
    const WindStruct *s = wind_struct_by_id(p, type);
    if (!s) return 0;
    for (int i = 0; i < s->nfields; ++i)
        if (!sendable(p, s->fields[i].resolved)) return 0;
    return 1;
}

static void check_locked_call(const Expr *e, void *ctx) {
    WorkerCheck *check = ctx;
    if (!e || check->problem) return;
    if (e->kind == EX_CALL && !nonblocking(check->unit->program, e)) {
        check->problem = "call may block under a mutex";
        return;
    }
    wind_visit_operands(e, check_locked_call, ctx);
}

typedef struct {
    const Program *program;
    unsigned required;
    SymbolId self;
    int escaped;
} Receiver;

static void receiver_use(const Expr *e, void *ctx);

static void receiver_indices(const Expr *place, Receiver *r) {
    while (place) {
        if (place->kind == EX_INDEX) {
            receiver_use(place->as.index.idx, r);
            place = place->as.index.coll;
        } else if (place->kind == EX_DOT) place = place->as.dot.obj;
        else if (place->kind == EX_GROUP) place = place->as.group.inner;
        else break;
    }
}

static void receiver_use(const Expr *e, void *ctx) {
    Receiver *r = ctx;
    if (!e || r->escaped) return;
    if (e->kind == EX_CALL && e->call_plan.form == WIND_CALL_SUPER && e->call_plan.target) {
        ((Stmt *)e->call_plan.target)->as.func.receiver_required |= r->required;
        for (int i = 0; i < e->as.call.nargs; ++i) receiver_use(e->as.call.args[i], ctx);
        return;
    }
    if (e->kind == EX_CALL && e->call_plan.receiver &&
        graph_root(e->call_plan.receiver)->symbol == r->self) {
        receiver_indices(e->call_plan.receiver, r);
        const char *entry = e->call_plan.runtime;
        if (entry && (!strcmp(entry, "_wl_len") || !strcmp(entry, "_wd_len") || !strcmp(entry, "_wd_has"))) {
            for (int i = 0; i < e->as.call.nargs; ++i) receiver_use(e->as.call.args[i], ctx);
            return;
        }
        if (entry && (!strcmp(entry, "_wl_pop") || !strcmp(entry, "_wl_push_"))) {
            if ((r->required & READ_ONLY) || (e->as.call.nargs &&
                !graph_insert(r->program, e->call_plan.receiver, e->as.call.args[0]))) r->escaped = 1;
            return;
        }
        const Stmt *target;
        int cursor = 0, found = 0;
        while ((target = wind_next_call_target(r->program, &e->call_plan, &cursor))) {
            ((Stmt *)target)->as.func.receiver_required |= r->required;
            found = 1;
        }
        if (!found) r->escaped = 1;
        for (int i = 0; i < e->as.call.nargs; ++i) receiver_use(e->as.call.args[i], ctx);
        return;
    }
    if (graph_root(e)->symbol == r->self) {
        receiver_indices(e, r);
        if (!transferable_value(e->resolved_type) && !wind_is_shared(&r->program->type_table, e->resolved_type) &&
            e->ownership != WIND_FROZEN) r->escaped = 1;
        return;
    }
    wind_visit_operands(e, receiver_use, ctx);
}

static int receiver_safe(const Program *p, const Stmt *f, const WindCfg *cfg) {
    Receiver r = {.program = p, .required = f->as.func.receiver_required, .self = f->as.func.self_symbol};
    if (!r.self || f->as.func.no_body) return 0;
    for (size_t j = 0; j < cfg->node_count; j++) {
        const WindCfgNode *node = &cfg->nodes[j];
        const Stmt *s = node->statement;
        if (!s || !node->expression) continue;
        if (s->kind == ST_RETURN && s->as.ret.constructor_result) continue;
        if (node->kind == WIND_CFG_PLACE && graph_root(node->expression)->symbol == r.self) {
            if (f->as.func.receiver_required & READ_ONLY) return 0;
            receiver_indices(node->expression, &r);
            if (r.escaped) return 0;
            const Expr *rhs = s->as.assign.value;
            TypeId type = node->expression->resolved_type;
            if (!transferable_value(type) && !wind_is_shared(&p->type_table, type) &&
                node->expression->ownership != WIND_FROZEN && !graph_insert(p, node->expression, rhs)) return 0;
            continue;
        }
        receiver_use(node->expression, &r);
        if (r.escaped) return 0;
    }
    return 1;
}

static int check_workers(HostedUnit *u) {
    const Block *body = &u->program->body;
    WorkerCheck check = {.unit = u};
    for (int i = 0; i < body->n; i++) {
        Stmt *f = body->items[i];
        if (f->kind != ST_FUNC) continue;
        f->as.func.worker_reachable = f->as.func.worker;
        if (!f->as.func.worker || f->as.func.member_owner) continue;
        HostedTypeQuery q = stmt_query(u, f);
        if (f->as.func.result_type != WT_VOID && !sendable(u->program, f->as.func.result_type) && !f->as.func.ret.ownership)
            return hosted_check_error(&q, "worker result is not transferable");
        for (int j = 0; j < f->as.func.nparams; ++j)
            if (!sendable(u->program, f->as.func.params[j].resolved) &&
                f->as.func.params[j].type.ownership != WIND_UNIQUE &&
                f->as.func.params[j].type.ownership != WIND_FROZEN)
                return hosted_check_error(&q, "worker argument is not transferable");
    }
    for (int i = 0; i < body->n; i++) {
        const Stmt *f = body->items[i];
        if (f->kind != ST_FUNC || !f->as.func.worker || !f->as.func.member_owner) continue;
        unsigned slot = f->as.func.virtual_slot ? f->as.func.virtual_slot : f->symbol;
        for (int j = 0; j < u->program->nstructures; j++) {
            const WindStruct *s = &u->program->structures[j];
            if (s->dispatch && slot <= (unsigned)body->n && s->dispatch[slot])
                ((Stmt *)s->dispatch[slot])->as.func.worker_reachable = 1;
        }
    }
    do {
        check.changed = 0;
        for (int i = 0; i < body->n; i++) {
            Stmt *f = body->items[i];
            if (f->kind != ST_FUNC) continue;
            if (f->as.func.receiver_required != f->as.func.receiver_checked) {
                WindCfg receiver_cfg;
                wind_cfg_build(&receiver_cfg, &f->as.func.body, 1);
                int safe = receiver_safe(u->program, f, &receiver_cfg);
                wind_cfg_destroy(&receiver_cfg);
                if (!safe) {
                    HostedTypeQuery q = stmt_query(u, f);
                    return hosted_check_error(&q, "receiver may escape, mutate read-only state or retain an external alias");
                }
                f->as.func.receiver_checked = f->as.func.receiver_required;
                check.changed = 1;
            }
            if (f->as.func.lock_reachable == 1) {
                f->as.func.lock_reachable = 2;
                WindCfg locked;
                wind_cfg_build(&locked, &f->as.func.body, 1);
                for (size_t j = 0; j < locked.node_count && !check.problem; ++j) {
                    const Stmt *s = locked.nodes[j].statement;
                    if (s && (s->task_worker || s->kind == ST_LOCK || s->kind == ST_HTTP_SERVE))
                        check.problem = "cannot wait for a thread or lock inside a critical section";
                    check_locked_call(locked.nodes[j].expression, &check);
                }
                wind_cfg_destroy(&locked);
                if (check.problem) {
                    HostedTypeQuery q = stmt_query(u, f);
                    return hosted_check_error(&q, "%s in '%s'", check.problem, f->as.func.name);
                }
                check.changed = 1;
            }
            if (f->as.func.worker_reachable != 1) continue;
            f->as.func.worker_reachable = 2;
            WindCfg cfg;
            wind_cfg_build(&cfg, &f->as.func.body, 1);
            for (size_t j = 0; j < cfg.node_count && !check.problem; j++)
                check_worker_expr(cfg.nodes[j].expression, &check);
            wind_cfg_destroy(&cfg);
            if (check.problem) {
                HostedTypeQuery q = stmt_query(u, f);
                return hosted_check_error(&q, "%s in '%s'", check.problem, f->as.func.name);
            }
        }
    } while (check.changed);
    return 1;
}

static TypeId native_transfer_type(HostedUnit *u, const HostedTypeQuery *q, unsigned module, TypeSyntax type) {
    if (type.list_depth || type.dictionary) return WT_UNKNOWN;
    int channel = type.shared == WT_CHANNEL_INT && type.payload_ownership == WIND_UNIQUE;
    if (!channel && type.ownership != WIND_UNIQUE) return WT_UNKNOWN;
    const char *name = type.spelling;
    const char *dot = name ? strchr(name, '.') : NULL;
    if (!dot) return WT_UNKNOWN;
    const Program *p = u->program;
    const ModuleAlias *alias = wind_module_alias(p, module, name, dot - name);
    for (int k = 0; k < p->nnative; ++k) {
        const NativeImport *im = &p->native_imports[k];
        int visible = wind_visibility_has(im->hosted_visible, module) &&
            strlen(im->name) == (size_t)(dot - name) && !strncmp(name, im->name, dot - name);
        if (!im->api || (!visible && (!alias || !alias->target || alias->member || alias->target != im->package_module))) continue;
        for (const WindCFunction *fn = im->api->functions; fn->name; ++fn) {
            if (!fn->transferable || !fn->result_resource || fn->discard_result || fn->private_member) continue;
            const char *suffix = strrchr(wind_c_resource_name(fn->result_resource), '.');
            if (!suffix || strcmp(suffix, dot)) continue;
            TypeId payload = hosted_c_result_type(q, fn);
            if (payload < WT_C_RESOURCE_BASE) return WT_ERROR;
            ((Program *)p)->threads = 1;
            return channel ? wind_intern_type(&((Program *)p)->type_table, (WindTypeShape){
                .kind=WIND_TYPE_SHARED, .element=payload, .key=WT_CHANNEL_INT, .length=WIND_UNIQUE}) : payload;
        }
    }
    return WT_UNKNOWN;
}

static void resource_parameters(HostedUnit *u) {
    const Program *p = u->program;
    if (!p->nnative) return;
    for (int i = 0; i < p->body.n; ++i) {
        Stmt *f = p->body.items[i];
        if (f->kind != ST_FUNC || f->as.func.member_owner) continue;
        HostedTypeQuery q = stmt_query(u, f);
        for (int j = -1; j < f->as.func.nparams; ++j) {
            TypeId *resolved = j < 0 ? &f->as.func.result_type : &f->as.func.params[j].resolved;
            TypeSyntax type = j < 0 ? f->as.func.ret : f->as.func.params[j].type;
            if (*resolved != WT_UNKNOWN || (!type.shared && !f->as.func.worker)) continue;
            *resolved = native_transfer_type(u, &q, f->as.func.hosted_module, type);
        }
    }
}

HostedAnalysis *wind_analyze_hosted(const Program *program, WindDiagnostics *diags, int wgc) {
    HostedAnalysis *analysis = hosted_analysis_create(program);
    HostedNames *names = hosted_analysis_names(analysis);
    HostedTypes *types = hosted_analysis_types(analysis);
    HostedUnit u = {.program = program, .analysis = analysis, .names = names, .types = types,
                    .diags = diags, .wgc = wgc};
    unsigned before = diags->count;
    resource_parameters(&u);
    int ok = hosted_names_register_functions(names, program, diags) &&
             hosted_register_globals(types, names, program, diags) && unit(&u) && check_workers(&u) && diags->count == before;
    release_loans(&u, NULL);
    release_function_loans(&u);
    if (ok) return analysis;
    hosted_analysis_destroy(analysis);
    return NULL;
}
