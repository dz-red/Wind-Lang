// SPDX-License-Identifier: GPL-3.0-only

#include <setjmp.h>
#include <inttypes.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "codegen/astcodegen.h"
#include "codegen/defer.h"
#include "codegen/layout.h"
#include "sema/nominal.h"
#include "codegen/hostedffi.h"
#include "codegen/hostedflow.h"
#include "codegen/hostedprogram.h"
#include "codegen/hostedexpr.h"
#include "common/fixedint.h"
#include "sema/hostedcheck.h"
#include "sema/liveness.h"
#include "sema/escape.h"

static jmp_buf  cg_jb;
static WindDiagnostics *cg_diags;
static const Stmt *cg_stmt, *cg_func;
static const WindSource *cg_source;
static const Program *cg_program;
static const HostedAnalysis *cg_analysis;
static HostedTypes *cg_types;
static WindRange cg_interp_range;
static int cg_has_callbacks;
static int cg_has_retained;

static int      g_rep_id;
static int      g_gc_strings, g_in_main, g_gc_id, g_volatile;
static WindDeferEmitter cg_defer;
static WindLiveness cg_live;
static WindEscape cg_escape;
static WindMemcheckOptions cg_memcheck;
static unsigned mc_site_id;

static HostedTypeQuery cg_type_query(void) {
    return (HostedTypeQuery){
        .types = cg_types, .diags = cg_diags, .source = cg_source,
        .site = cg_stmt ? (WindRange){.line = cg_stmt->line, .col = cg_stmt->col} : (WindRange){0},
        .interpolation = cg_interp_range
    };
}

static _Noreturn void cg_fail(const char *fmt, ...) {
    char message[256];
    va_list ap; va_start(ap, fmt);
    vsnprintf(message, sizeof message, fmt, ap);
    va_end(ap);
    HostedTypeQuery q = cg_type_query();
    wind_diag_emit(cg_diags, &(WindDiagnostic){
        .code = WD_CODEGEN, .source = cg_source, .message = message,
        .primary = hosted_type_range(&q)
    });
    longjmp(cg_jb, 1);
}

static void cg_at(const Stmt *s) {
    cg_stmt = s;
    if (s->source) cg_source = s->source;
}

static int fixed(WType type) {
    return hosted_is_fixed(type);
}

static const WindCRecord *record_of(WType type) {
    return hosted_record_type(cg_types, type);
}

static VType coll_vtype(const Expr *coll) {
    if (!coll->sem_checked) cg_fail("missing analyzed expression shape");
    return coll->resolved_view;
}

static int reference(TypeId t) { return wind_is_reference(cg_program, t); }

static const char *ctype(WType t) {
    if (t == WT_NULL || reference(t) || wind_is_shared(&cg_program->type_table, t)) return "void *";
    const WindStruct *s = hosted_structure(cg_types, t);
    if (s) return s->c_name;
    if (hosted_type_view(cg_types, t).ck == CK_LIST) return "_wl*";
    if (hosted_type_view(cg_types, t).ck == CK_DICT) return "_wd*";
    if (t >= WT_C_RESOURCE_BASE) return "WindFfiHandle";
    const WindCRecord *record = record_of(t);
    if (record) return record->c_type;
    switch (t) {
        case WT_I32: return "int32_t";
        case WT_U32: return "uint32_t";
        case WT_U8: return "uint8_t";
        case WT_INT: case WT_BOOL: return "int";
        case WT_FRAC: return "double";
        case WT_STR:  return "char*";
        case WT_JSON: return "_wj*";
        case WT_THREAD: return "WindTask *";
        case WT_VOID: return "void";
        default: cg_fail("unknown type in codegen"); return "?";
    }
}
static const char *list_suffix(WType t) {
    if (reference(t)) return "ref";
    if (hosted_structure(cg_types, t)) {
        static char suffix[32];
        snprintf(suffix, sizeof suffix, "s%d", -1 - (int)t);
        return suffix;
    }
    if (hosted_type_view(cg_types, t).ck == CK_LIST) return "list";
    switch (t) {
        case WT_INT: case WT_BOOL: return "int";
        case WT_FRAC: return "frac";
        case WT_STR:  return "str";
        default: cg_fail("list: unsupported element type"); return "?";
    }
}

static const char *list_storage(WType t) {
    if (reference(t)) return "WL_REFERENCES";
    if (t == WT_STR) return "WL_STRINGS";
    return hosted_type_view(cg_types, t).ck == CK_LIST ? "WL_LISTS" : "WL_VALUES";
}

static void emit_new_list(FILE *o, WType t) {
    if (hosted_structure(cg_types, t)) fprintf(o, "wind$list_new%d()", -1 - (int)t);
    else fprintf(o, "_wl_new(sizeof(%s), %s)", ctype(t), list_storage(t));
}

static WType infer(const Expr *e);

static WType infer(const Expr *e) {
    if (!e->sem_checked) cg_fail("missing analyzed expression type");
    return e->resolved_type;
}

static void emit_expr(FILE *o, const Expr *e);
static void emit_var_ref(FILE *o, const Expr *e, int read);
static void emit_array_subscript(FILE *o, const Expr *e) {
    if (!e->array_bound) cg_fail("missing analyzed array bound");
    fputs("[_wind_array_index((int64_t)(", o);
    emit_expr(o, e->as.index.idx);
    fprintf(o, "), UINT64_C(%" PRIu64 "))]", e->array_bound);
}
static void emit_object_field(FILE *o, const Expr *e) {
    const WindStruct *s = wind_nominal_by_id(cg_program, e->field.owner);
    fprintf(o, "((%s *)wind$nonnull(", s->c_name);
    emit_expr(o, e->as.dot.obj);
    fprintf(o, "))->wind$field%d", e->field.slot);
}
static const Expr *list_place(const Expr *e) {
    return e->place.list_slot;
}

static void capture_list_place(FILE *o, const Expr *e) {
    fputs("_wl *wind$place_list = ", o);
    if (g_gc_strings) fputs("WIND_STR_KEEP(", o);
    emit_expr(o, e->as.index.coll);
    if (g_gc_strings) fputc(')', o);
    fputs("; int wind$place_index = ", o);
    emit_expr(o, e->as.index.idx);
    fputs("; (void)_wl_at(wind$place_list, wind$place_index); "
          "_wind_iteration wind$place_guard __attribute__((cleanup(_wind_iter_leave))); "
          "_wind_iter_enter(&wind$place_guard, &wind$place_list->iterators); ", o);
}

static void emit_place(FILE *o, const Expr *e) {
    if (e->global_slot || (e->kind == EX_DOT && e->symbol)) emit_var_ref(o, e, 0);
    else if (e->kind == EX_DOT && e->field.owner < 0) {
        if (e->field.reference) { emit_object_field(o, e); return; }
        fputc('(', o);
        emit_place(o, e->as.dot.obj);
        fprintf(o, ").wind$field%d", e->field.slot);
    } else if (e->kind == EX_DOT && e->record_field) {
        fputc('(', o);
        emit_place(o, e->as.dot.obj);
        fprintf(o, ").%s", e->as.dot.field);
    } else if (e->kind == EX_GROUP) {
        fputc('(', o);
        emit_place(o, e->as.group.inner);
        fputc(')', o);
    } else if (e->kind == EX_INDEX && list_place(e)) {
        fprintf(o, "(*(%s *)_wl_at(wind$place_list, wind$place_index))", ctype(coll_vtype(e->as.index.coll).elem));
    } else if (e->kind == EX_INDEX) {
        emit_place(o, e->as.index.coll);
        emit_array_subscript(o, e);
    } else if (e->kind == EX_IDENT || e->kind == EX_TYPED) emit_var_ref(o, e, 0);
    else emit_expr(o, e);
}

static void emit_c_chars(FILE *o, const char *s, int dbl_pct) {
    for (const char *p = s ? s : ""; *p; p++) {
        switch (*p) {
            case '"':  fputs("\\\"", o); break;
            case '\\': fputs("\\\\", o); break;
            case '\n': fputs("\\n", o);  break;
            case '\t': fputs("\\t", o);  break;
            case '\r': fputs("\\r", o);  break;
            case '%':  fputs(dbl_pct ? "%%" : "%", o); break;
            default:   fputc(*p, o);
        }
    }
}
static void emit_c_string(FILE *o, const char *s) {
    fputc('"', o); emit_c_chars(o, s, 0); fputc('"', o);
}

static void emit_mc_string(FILE *o, const char *s) {
    if (!s) { fputs("NULL", o); return; }
    fputc('"', o);
    for (const unsigned char *p = (const unsigned char *)s; *p; ++p)
        fprintf(o, "\\%03o", (unsigned)*p);
    fputc('"', o);
}

static void indent(FILE *o, int n);

static unsigned emit_mc_site(FILE *o, const Stmt *s, int ind) {
    unsigned id = ++mc_site_id;
    indent(o, ind);
    fprintf(o, "static const WindMcSite wind$site%u = {%u, ", id, id);
    const WindSource *source = s->source ? s->source : cg_source;
    emit_mc_string(o, source ? source->path : NULL);
    fputs(", ", o);
    emit_mc_string(o, cg_func ? cg_func->as.func.name : g_in_main ? "<main>" : NULL);
    fprintf(o, ", %d, %d}; WIND_MC_SITE(wind$site_guard%u, &wind$site%u);\n", s->line, s->col, id, id);
    return id;
}

static void emit_dict_pack(FILE *o, WType t, const Expr *e, int dup_str) {
    if (t == WT_STR) {
        fputs(dup_str ? "(uint64_t)(uintptr_t)wstr_dup(" : "(uint64_t)(uintptr_t)(", o);
    } else if (t == WT_FRAC) {
        fputs("_wd_packf(", o);
    } else {
        fputs("(uint64_t)(", o);
    }
    emit_expr(o, e);
    fputc(')', o);
}

static void emit_unpack_open(FILE *o, WType t) {
    if (t == WT_STR)       fputs("(char*)(uintptr_t)(", o);
    else if (t == WT_FRAC) fputs("_wd_unpackf(", o);
    else                   fputs("(int)(", o);
}

static void emit_var_ref(FILE *o, const Expr *e, int read) {
    char storage[32];
    if (e->global_slot) {
        snprintf(storage, sizeof storage, "wind$global%u", e->global_slot->symbol);
    } else snprintf(storage, sizeof storage, "wind$local%u", e->symbol);
    VType t = coll_vtype(e);
    int self = cg_func && e->symbol && e->symbol == cg_func->as.func.self_symbol;
    const char *name = self ? (cg_func->as.func.object_receiver ? "wind$self" : "(*wind$self)") : storage;
    if (!e->symbol) cg_fail("missing analyzed variable binding");
    if (g_gc_strings && read && hosted_structure(cg_types, t.elem) && t.ck == CK_SCALAR)
        fprintf(o, "wind$keep%d(%s)", -1 - (int)t.elem, name);
    else if (g_gc_strings && read && (t.ck == CK_LIST || t.ck == CK_DICT ||
                                (t.ck == CK_SCALAR && (t.elem == WT_STR || t.elem == WT_JSON || reference(t.elem)))))
        fprintf(o, "WIND_STR_KEEP(%s)", name);
    else fputs(name, o);
}

static HostedFfiEmitter ffi_emitter(void) {
    return (HostedFfiEmitter){cg_program, emit_expr, ctype};
}

static const HostedOperandEmitter operands = {emit_expr, ctype};

static void emit_shared_call(FILE *o, const Expr *e) {
    const WindTypeShape *shape = wind_type_shape(&cg_program->type_table, e->sync_type);
    const char *name = e->as.call.callee->as.dot.field;
    TypeId type = shape->element;
    const WindTypeShape *payload = wind_type_shape(&cg_program->type_table, type);
    int ref = type == WT_STR || reference(type) ||
              (payload && (payload->kind == WIND_TYPE_LIST || payload->kind == WIND_TYPE_DICT));
    const char *member = type == WT_STR ? "s" : ref ? "p" : type == WT_FRAC ? "d" :
                         type == WT_U32 ? "u" : type == WT_U8 ? "byte" : "i";
    int constructor = !e->call_plan.receiver;
    if (type >= WT_C_RESOURCE_BASE) {
        fputs("({ ", o);
        if (constructor) {
            fputs("int capacity = ", o);
            emit_expr(o, e->as.call.args[0]);
            fprintf(o, "; wind_resource_channel(capacity, wind$drop_id%d); })", (int)type);
            return;
        }
        fputs("void *channel = ", o);
        emit_expr(o, e->call_plan.receiver);
        fputs("; ", o);
        if (g_gc_strings) fputs("WIND_ROOT(&channel, resource_channel, 1, wind_ref_trace_slots); ", o);
        if (!strcmp(name, "send") || !strcmp(name, "try_send")) {
            int attempt = !strcmp(name, "try_send");
            fputs("WindFfiHandle value = ", o);
            emit_expr(o, e->as.call.args[0]);
            fprintf(o, "; WIND_CLEANUP(drop, wind$drop%d, &value); wind_ffi_escrow(value, %d); ", (int)type, (int)type);
            if (attempt)
                fputs("int sent = wind_value_try_send(channel, (WindValue){.bits=value.id}); if (sent) value.id=0; sent;", o);
            else fputs("wind_value_send(channel, (WindValue){.bits=value.id}); value.id=0; (void)0;", o);
        } else if (!strcmp(name, "recv")) {
            fprintf(o, "WindFfiHandle value={wind_value_recv(channel).bits}; wind_ffi_accept(value, %d); value;", (int)type);
        } else if (!strcmp(name, "try_recv")) {
            fputs("__auto_type dest = &(", o);
            emit_place(o, e->as.call.args[0]);
            fprintf(o, "); WindFfiHandle value={0}; int received=wind_value_try_recv(channel, &value.id, sizeof value.id); "
                       "if (received) { wind_ffi_accept(value, %d); wind$drop%d((void *)dest); *dest=value; } received;",
                    (int)type, (int)type);
        } else fputs("wind_channel_close(channel);", o);
        fputs(" })", o);
        return;
    }
    int unpack = !constructor && (!strcmp(name, "load") || !strcmp(name, "exchange") || !strcmp(name, "recv"));
    int destination = !strcmp(name, "try_recv");
    int capacity = constructor && shape->key == WT_CHANNEL_INT;
    if (g_gc_strings && ref && unpack) fputs("WIND_STR_KEEP(", o);
    fputs("({ ", o);
    if (!constructor) {
        fputs("void *wind$shared = ", o);
        emit_expr(o, e->call_plan.receiver);
        fputs("; ", o);
        if (g_gc_strings) fputs("WIND_ROOT(&wind$shared, shared, 1, wind_ref_trace_slots); ", o);
    }
    for (int i = 0; i < e->as.call.nargs; ++i) {
        if (destination) {
            fputs("__auto_type wind$dest = &(", o);
            emit_place(o, e->as.call.args[i]);
            fputs("); ", o);
        } else {
            if (capacity) fputs("int wind$arg0 = ", o);
            else fprintf(o, "WindValue wind$arg%d = {.bits=0}; wind$arg%d.%s = ", i, i, member);
            emit_expr(o, e->as.call.args[i]);
            fputs("; ", o);
            if (g_gc_strings && ref && !capacity)
                fprintf(o, "WIND_ROOT(&wind$arg%d.p, payload%d, 1, wind_ref_trace_slots); ", i, i);
        }
    }
    if (!strcmp(name, "close")) fputs("wind_channel_close(", o);
    else fprintf(o, "wind_value_%s(", name);
    if (!constructor) fputs("wind$shared", o);
    if (destination) fputs(", wind$dest, sizeof *wind$dest", o);
    else for (int i = 0; i < e->as.call.nargs; i++)
        fprintf(o, "%swind$arg%d", !constructor || i ? ", " : "", i);
    if (constructor && shape->key != WT_ATOMIC_INT) fprintf(o, ", %d", ref);
    fputc(')', o);
    if (unpack) fprintf(o, ".%s", member);
    fputs("; })", o);
    if (g_gc_strings && ref && unpack) fputc(')', o);
}

static void emit_raw_expr(FILE *o, const Expr *e) {
    if (e->null_literal) { fputs("((void *)0)", o); return; }
    if (e->scalar.constant) {
        fprintf(o, "((%s)(%" PRId64 "LL))", ctype(e->resolved_type), e->scalar.value);
        return;
    }
    switch (e->kind) {
        case EX_STRUCT: {
            const WindStruct *s = hosted_structure(cg_types, e->resolved_type);
            if (!s) cg_fail("missing analyzed structure literal");
            fprintf(o, "({ %s wind$value = {0}; ", s->c_name);
            for (int i = 0; i < e->as.structure.n; i++) {
                int slot = e->as.structure.slots[i];
                fprintf(o, "wind$value.wind$field%d = ", slot);
                emit_expr(o, e->as.structure.values[i]);
                fputs("; ", o);
            }
            fputs("wind$value; })", o);
            break;
        }
        case EX_LIST: {
            VType list = e->resolved_view;
            if (list.ck != CK_LIST) cg_fail("missing list literal type");
            fputs("({ _wl *_wind$list = ", o);
            emit_new_list(o, list.elem);
            fputs("; ", o);
            for (int i = 0; i < e->as.list.n; i++) {
                fprintf(o, "_wl_push_%s(_wind$list, ", list_suffix(list.elem));
                emit_expr(o, e->as.list.items[i]);
                fputs("); ", o);
            }
            fputs("_wind$list; })", o);
            break;
        }
        case EX_DICT: {
            VType d = e->resolved_view;
            if (d.ck != CK_DICT) cg_fail("missing dictionary literal type");
            fprintf(o, "({ _wd *wind$dict = _wd_new(%d, %d); ", d.key == WT_STR, d.elem == WT_STR);
            for (int i = 0; i < e->as.dict.n; i++) {
                fputs("{ uint64_t wind$key = ", o);
                emit_dict_pack(o, d.key, e->as.dict.keys[i], 1);
                fputs("; uint64_t wind$value = ", o);
                emit_dict_pack(o, d.elem, e->as.dict.vals[i], 1);
                fputs("; _wd_set(wind$dict, wind$key, wind$value); } ", o);
            }
            fputs("wind$dict; })", o);
            break;
        }
        case EX_FRAC:  fprintf(o, "%a", e->as.fval); break;
        case EX_STR:   emit_c_string(o, e->as.sval); break;
        case EX_INTERP: {
            int n = e->as.interp.n;
            WindRange outer = cg_interp_range;
            fputs("({ ", o);
            for (int i = 0; i < n; i++) {
                fprintf(o, "__auto_type wind$part%d = ", i);
                emit_expr(o, e->as.interp.exprs[i]);
                fputs("; ", o);
            }
            fputs("wstr_build(\"", o);
            for (int i = 0; i < n; i++) {
                emit_c_chars(o, e->as.interp.lits[i], 1);
                cg_interp_range = outer.line ? outer : e->as.interp.ranges[i];
                const Expr *expr = e->as.interp.exprs[i];
                WType type = infer(expr);
                const char *spec = wind_c_interp_spec(type);
                if (!spec) longjmp(cg_jb, 1);
                fputs(spec, o);
            }
            emit_c_chars(o, e->as.interp.lits[n], 1);
            fputc('"', o);
            for (int i = 0; i < n; i++) {
                cg_interp_range = outer.line ? outer : e->as.interp.ranges[i];
                fputs(", ", o);
                WType pt = infer(e->as.interp.exprs[i]);
                if (pt == WT_BOOL) {
                    fprintf(o, "_wind_bool_text(wind$part%d)", i);
                } else if (pt == WT_INT) {
                    fprintf(o, "(int)wind$part%d", i);
                } else if (fixed(pt)) {
                    fprintf(o, "(%s long long)wind$part%d", pt == WT_I32 ? "signed" : "unsigned", i);
                } else {
                    fprintf(o, "wind$part%d", i);
                }
            }
            fputs("); })", o);
            cg_interp_range = outer;
            break;
        }
        case EX_IDENT:
        case EX_TYPED:
            emit_var_ref(o, e, 1);
            break;
        case EX_GROUP: fputc('(', o); emit_expr(o, e->as.group.inner); fputc(')', o); break;
        case EX_UNARY: {
            wind_emit_hosted_unary(o, &operands, e->as.unary.e, infer(e->as.unary.e));
            break;
        }
        case EX_BINARY: {
            HostedBinaryType t = {infer(e), infer(e->as.binary.l), infer(e->as.binary.r)};
            const WindStruct *s = hosted_structure(cg_types, t.left);
            if (s) {
                fprintf(o, "({ %s wind$a = ", s->c_name);
                emit_expr(o, e->as.binary.l);
                fprintf(o, "; %s wind$b = ", s->c_name);
                emit_expr(o, e->as.binary.r);
                fprintf(o, "; %swind$equal%d(wind$a, wind$b); })", e->as.binary.op == TK_NEQ ? "!" : "",
                        -1 - (int)t.left);
            } else wind_emit_hosted_binary(o, &operands, e, t);
            break;
        }
        case EX_CALL: {
            if (e->sync_type < 0) { emit_shared_call(o, e); break; }
            if (e->move || e->freeze) {
                const Expr *arg = e->as.call.args[0];
                if (e->move && arg->resolved_type >= WT_C_RESOURCE_BASE) {
                    fprintf(o, "({ WindFfiHandle h = wind$local%u; wind$local%u.id = 0; h; })", arg->symbol, arg->symbol);
                } else if (e->move && hosted_structure(cg_types, arg->resolved_type)) {
                    if (g_gc_strings) fprintf(o, "wind$keep%d(", -1-(int)arg->resolved_type);
                    const char *type = ctype(arg->resolved_type);
                    fprintf(o, "({ %s moved=wind$local%u; wind$local%u=(%s){0}; moved; })",
                            type, arg->symbol, arg->symbol, type);
                    if (g_gc_strings) fputc(')', o);
                } else if (e->move) {
                    if (g_gc_strings) fputs("WIND_STR_KEEP(", o);
                    fprintf(o, "({ void *wind$moved = wind$local%u; wind$local%u = NULL; wind$moved; })",
                            arg->symbol, arg->symbol);
                    if (g_gc_strings) fputc(')', o);
                } else if (arg->move || arg->ownership == WIND_FROZEN) {
                    emit_expr(o, arg);
                } else {
                    const WindTypeShape *shape = wind_type_shape(&cg_program->type_table, arg->resolved_type);
                    if (hosted_structure(cg_types, arg->resolved_type)) {
                        fputs("({ __auto_type copy = ", o);
                        emit_expr(o, arg);
                        fprintf(o, "; wind_snapshot_inline(&copy, wind$edges%d); copy; })", -1-(int)arg->resolved_type);
                        break;
                    }
                    if (shape && shape->kind == WIND_TYPE_LIST) fputs("wind_snapshot(", o);
                    else if (shape && shape->kind == WIND_TYPE_DICT) fputs("wind_snapshot(", o);
                    else fputs("wind$snapshot(", o);
                    emit_expr(o, arg);
                    if (shape && shape->kind == WIND_TYPE_LIST)
                        fprintf(o, ", wind_clone_list, wind$list_edges%d", -1 - (int)arg->resolved_type);
                    if (shape && shape->kind == WIND_TYPE_DICT) fputs(", wind_clone_dict, NULL", o);
                    fputc(')', o);
                }
                break;
            }
            if (e->task_worker) {
                unsigned id = e->call_plan.receiver->symbol;
                if (strcmp(e->call_plan.runtime, "wind_task_join"))
                    fprintf(o, "%s(wind$local%u)", e->call_plan.runtime, id);
                else if (e->resolved_type >= WT_C_RESOURCE_BASE) {
                    unsigned symbol = e->task_worker->symbol;
                    fprintf(o, "({ wind$packet%u *p = wind_task_join(wind$local%u); WindFfiHandle result = p->result; "
                               "wind_ffi_accept(result, %d); p->result.id = 0; result; })", symbol, id, (int)e->resolved_type);
                } else if (e->resolved_type == WT_VOID)
                    fprintf(o, "(void)wind_task_join(wind$local%u)", id);
                else
                    fprintf(o, "((wind$packet%u *)wind_task_join(wind$local%u))->result", e->task_worker->symbol, id);
                break;
            }
            if (e->call_plan.form == WIND_CALL_OBJECT_NEW || e->call_plan.form == WIND_CALL_OBJECT ||
                e->call_plan.form == WIND_CALL_SUPER || e->call_plan.form == WIND_CALL_DISPATCH) {
                TypeId t = e->resolved_type;
                int keep = g_gc_strings && (reference(t) || t == WT_STR || t == WT_JSON || e->resolved_view.ck != CK_SCALAR);
                int keep_struct = g_gc_strings && hosted_structure(cg_types, t);
                if (keep) fputs("WIND_STR_KEEP(", o);
                if (keep_struct) fprintf(o, "wind$keep%d(", -1 - (int)t);
                 wind_emit_object_call(o, e, emit_expr, ctype, "_wind$function", NULL, NULL);
                if (keep || keep_struct) fputc(')', o);
                break;
            }
            if (e->call_plan.form == WIND_CALL_FIXED_CAST) {
                wind_emit_narrow_start(o, &operands, e->resolved_type);
                emit_expr(o, e->as.call.args[0]);
                fputs("))", o);
                break;
            }
            const HostedConversion *conversion = hosted_analysis_conversion(cg_analysis, e);
            if (conversion) {
                if (!wind_emit_hosted_conversion(o, &operands, e, conversion)) cg_fail("invalid analyzed conversion");
                break;
            }
            const Stmt *func = e->call_plan.target;
            if (!func) {
                const HostedBindingCall *binding = hosted_analysis_binding(cg_analysis, e);
                if (binding) {
                    HostedFfiEmitter ffi = ffi_emitter();
                    if (!wind_emit_hosted_c_call(o, &ffi, e, binding)) cg_fail("missing analyzed C subscription");
                    break;
                }
                 WindCallPlan plan = e->call_plan;
                 if (!plan.runtime) cg_fail("missing analyzed call");
                 if (plan.form == WIND_CALL_CONSOLE) {
                     const Expr *value = plan.nargs ? e->as.call.args[0] : NULL;
                     WType type = value ? infer(value) : WT_VOID;
                     const char *format = value ? wind_c_interp_spec(type) : "";
                     if (!format) cg_fail("missing console format");
                     fprintf(o, "_wc_output(%d, \"%s%s\"", !strcmp(plan.runtime, "error"), format,
                             !strcmp(plan.runtime, "write") ? "" : "\\n");
                     if (value) {
                         fputs(", ", o);
                         if (type == WT_BOOL) fputs("_wind_bool_text(", o);
                         else if (type == WT_INT) fputs("(int)(", o);
                         else if (fixed(type)) fprintf(o, "(%s long long)(", type == WT_I32 ? "signed" : "unsigned");
                         else fputc('(', o);
                         emit_expr(o, value);
                         fputc(')', o);
                     }
                     fputc(')', o);
                     break;
                 }
                 if (plan.form == WIND_CALL_LIST_ADD) {
                     VType collection = coll_vtype(plan.receiver);
                     fputs("({ _wl *_wind$owner = ", o);
                     emit_expr(o, plan.receiver);
                     fprintf(o, "; %s _wind$item = ", ctype(collection.elem));
                     emit_expr(o, e->as.call.args[0]);
                     fprintf(o, "; %s%s(_wind$owner, _wind$item); })", plan.runtime, list_suffix(collection.elem));
                     break;
                 }
                 VType arg = plan.form == WIND_CALL_JSON_ENCODE ? coll_vtype(e->as.call.args[0]) : vt_scalar(WT_UNKNOWN);
                 fputs("({ ", o);
                 if (plan.receiver) {
                     fputs("__auto_type wind$object = ", o);
                     emit_expr(o, plan.receiver);
                     fputs("; ", o);
                 }
                 for (int i = 0; i < plan.nargs; i++) {
                     fprintf(o, "__auto_type wind$arg%d = ", i);
                     if (plan.form == WIND_CALL_DICT_HAS)
                         emit_dict_pack(o, coll_vtype(plan.receiver).key, e->as.call.args[i], 0);
                     else emit_expr(o, e->as.call.args[i]);
                     fputs("; ", o);
                 }
                 if (arg.ck == CK_LIST || arg.ck == CK_DICT)
                     fprintf(o, "_wj_enc_%s_%s(", arg.ck == CK_LIST ? "list" : "dict", list_suffix(arg.elem));
                 else fprintf(o, "%s(", plan.runtime);
                 if (plan.receiver) fputs("wind$object", o);
                 for (int i = 0; i < plan.nargs; i++) {
                     if (i || plan.receiver) fputs(", ", o);
                     fprintf(o, "wind$arg%d", i);
                 }
                 fputs("); })", o);
                 break;
             }
             WType user_ret = func->as.func.result_type;
              int keep = g_gc_strings && (user_ret == WT_STR || user_ret == WT_JSON || reference(user_ret) || wind_is_shared(&cg_program->type_table, user_ret) || e->resolved_view.ck != CK_SCALAR);
             int keep_struct = g_gc_strings && hosted_structure(cg_types, user_ret);
             if (keep) fputs("WIND_STR_KEEP(", o);
             if (keep_struct) fprintf(o, "wind$keep%d(", -1 - (int)user_ret);
             if (func) {
                 fputs("({ ", o);
                 const Expr *receiver = e->call_plan.receiver;
                 int method = receiver != NULL;
                 const Expr *slot = method ? list_place(receiver) : NULL;
                 if (slot) capture_list_place(o, slot);
                 else if (method) {
                     fputs("__auto_type wind$receiver = &(", o);
                     emit_place(o, receiver);
                     fputs("); ", o);
                 }
                 for (int i = 0; i < e->as.call.nargs; i++) {
                     WType want = func->as.func.params[i].resolved;
                     fprintf(o, "%s _wind$arg%d = ", ctype(want), i);
                     emit_expr(o, e->as.call.args[i]);
                     fputs("; ", o);
                 }
                 if (slot) {
                     fputs("__auto_type wind$receiver = &(", o);
                     emit_place(o, receiver);
                     fputs("); ", o);
                 }
                 if (slot && !g_gc_strings && user_ret != WT_VOID)
                     fprintf(o, "%s wind$result = ", ctype(user_ret));
                 fprintf(o, "_wind$function%u(", func->symbol);
                 if (method) fputs("wind$receiver", o);
                 for (int i = 0; i < e->as.call.nargs; i++) fprintf(o, "%s_wind$arg%d", i || method ? ", " : "", i);
                 fputs("); ", o);
                 if (slot && !g_gc_strings) {
                     fputs("GC_reachable_here(wind$place_list); ", o);
                     if (user_ret != WT_VOID) fputs("wind$result; ", o);
                 }
                 fputs("})", o);
                 if (keep || keep_struct) fputc(')', o);
                 break;
             }
            break;
        }
        case EX_INDEX: {
            VType cv = coll_vtype(e->as.index.coll);
            if (cv.ck == CK_SCALAR && cv.elem != WT_STR)
                cg_fail("indexing requires a string, array, list or dictionary");
              int keep = g_gc_strings && (cv.elem == WT_STR || reference(cv.elem) || hosted_type_view(cg_types, cv.elem).ck == CK_LIST);
            if (keep) fputs("WIND_STR_KEEP(", o);
            if (cv.ck == CK_SCALAR) {
                fputs("({ char *wind$text = ", o);
                emit_expr(o, e->as.index.coll); fputs("; int wind$idx = ", o);
                emit_expr(o, e->as.index.idx);
                fprintf(o, "; %s(wind$text, wind$idx); })", g_gc_strings ? "wind_str_at" : "wstr_at");
            } else if (cv.ck == CK_LIST) {
                 fputs("({ _wl *_wind$owner = ", o);
                 emit_expr(o, e->as.index.coll); fputs("; int _wind$slot = ", o);
                 emit_expr(o, e->as.index.idx);
                 fprintf(o, "; _wl_get_%s(_wind$owner, _wind$slot); })", list_suffix(cv.elem));
                } else if (cv.ck == CK_DICT) {
                                fputs("({ _wd *wind$dict = ", o);
                                emit_expr(o, e->as.index.coll); fputs("; uint64_t wind$key = ", o);
                                emit_dict_pack(o, cv.key, e->as.index.idx, 0);
                                fputs("; ", o);
                                emit_unpack_open(o, cv.elem);
                                fputs("_wd_get(wind$dict, wind$key)); })", o);
                            } else {
                emit_expr(o, e->as.index.coll);
                 emit_array_subscript(o, e);
            }
            if (keep) fputc(')', o);
            break;
        }
        case EX_DOT: {
            if (e->global_slot || e->symbol) {
                emit_var_ref(o, e, 1);
                break;
            }
            if (e->field.owner < 0) {
                int keep = g_gc_strings && (reference(e->resolved_type) || e->resolved_type == WT_STR ||
                           e->resolved_view.ck == CK_LIST || e->resolved_view.ck == CK_DICT);
                int keep_value = g_gc_strings && hosted_structure(cg_types, e->resolved_type);
                if (keep) fputs("WIND_STR_KEEP(", o);
                if (keep_value) fprintf(o, "wind$keep%d(", -1 - (int)e->resolved_type);
                if (e->field.reference) {
                    emit_object_field(o, e);
                    if (keep || keep_value) fputc(')', o);
                    break;
                }
                fputc('(', o);
                emit_expr(o, e->as.dot.obj);
                fprintf(o, ").wind$field%d", e->field.slot);
                if (keep || keep_value) fputc(')', o);
                break;
            }
            if (e->record_field) {
                fputc('(', o);
                emit_expr(o, e->as.dot.obj);
                fprintf(o, ").%s", e->as.dot.field);
                break;
            }
            VType ov = coll_vtype(e->as.dot.obj);
            if (ov.ck == CK_LIST && !strcmp(e->as.dot.field, "len")) {
                fputs("_wl_len(", o); emit_expr(o, e->as.dot.obj); fputc(')', o);
                break;
            }
            if (ov.ck == CK_DICT && !strcmp(e->as.dot.field, "len")) {
                fputs("_wd_len(", o); emit_expr(o, e->as.dot.obj); fputc(')', o);
                break;
            }
            if (ov.ck == CK_SCALAR && ov.elem == WT_STR && !strcmp(e->as.dot.field, "len")) {
                fputs("(int)strlen(", o); emit_expr(o, e->as.dot.obj); fputc(')', o);
                break;
            }
            cg_fail("access .%s is not supported", e->as.dot.field);
            break;
        }
        default:
            cg_fail("this expression (dict literal) is not supported yet");
    }
}

static void emit_expr(FILE *o, const Expr *e) {
    if (e->implicit_conversion == WIND_CONVERT_BOOL) fputs("((", o);
    else if (e->implicit_conversion == WIND_CONVERT_FRAC_TO_INT) fputs("wfrac_to_int(", o);
    emit_raw_expr(o, e);
    if (e->implicit_conversion == WIND_CONVERT_BOOL) fputs(") != 0)", o);
    else if (e->implicit_conversion == WIND_CONVERT_FRAC_TO_INT) fputc(')', o);
}

static void emit_block(FILE *o, const Block *b, int ind);
static void emit_block_body(FILE *o, const Block *b, int ind);
static void emit_stmt(FILE *o, const Stmt *s, int ind);
static void emit_extended_local(FILE *out, SymbolId id, int ind);
static void emit_flow_body(FILE *o, const Block *b, int ind, SymbolId var) {
    if (var) emit_extended_local(o, var, ind);
    emit_block_body(o, b, ind);
}
static void indent(FILE *o, int n) { for (int i = 0; i < n; i++) fputs("    ", o); }

static int expression_needs_temps(const Expr *e, int checkpoint) {
    if (e->scalar.constant || e->null_literal) return 0;
    if (e->global_slot || (e->kind == EX_DOT && e->symbol)) {
        VType v = coll_vtype(e);
        return v.ck == CK_LIST || v.ck == CK_DICT || v.elem == WT_STR || v.elem == WT_JSON || reference(v.elem) || hosted_structure(cg_types, v.elem);
    }
    switch (e->kind) {
        case EX_CALL: {
            /* Keep the old checkpoint policy. Only omit scopes for proven
               scalar casts whose emitted C does not touch managed memory. */
            if (checkpoint) return 1;
            if (e->call_plan.form == WIND_CALL_FIXED_CAST)
                return expression_needs_temps(e->as.call.args[0], 0);
            if (e->call_plan.form != WIND_CALL_DIRECT || e->call_plan.target) return 1;
            const HostedConversion *c = hosted_analysis_conversion(cg_analysis, e);
            if (!c || !(c->operand == WT_INT || c->operand == WT_BOOL ||
                        c->operand == WT_FRAC || fixed(c->operand))) return 1;
            if (c->target != WT_BOOL && c->target != WT_FRAC &&
                !(c->target == WT_INT && c->operand != WT_FRAC)) return 1;
            const Expr *arg = e->as.call.callee->kind == EX_DOT ?
                e->as.call.callee->as.dot.obj : e->as.call.args[0];
            return expression_needs_temps(arg, 0);
        }
        case EX_INTERP: case EX_LIST: case EX_DICT: case EX_STRUCT: return 1;
        case EX_IDENT: case EX_TYPED: {
            VType type = coll_vtype(e);
            return type.ck == CK_LIST || type.ck == CK_DICT ||
                   (type.ck == CK_SCALAR && (type.elem == WT_STR || type.elem == WT_JSON || reference(type.elem) || hosted_structure(cg_types, type.elem)));
        }
        case EX_INDEX:
            return coll_vtype(e->as.index.coll).elem == WT_STR ||
                   expression_needs_temps(e->as.index.coll, checkpoint) || expression_needs_temps(e->as.index.idx, checkpoint);
        case EX_DOT: return expression_needs_temps(e->as.dot.obj, checkpoint);
        case EX_GROUP: return expression_needs_temps(e->as.group.inner, checkpoint);
        case EX_UNARY: return expression_needs_temps(e->as.unary.e, checkpoint);
        case EX_BINARY:
            return (e->as.binary.op == TK_PLUS && infer(e) == WT_STR) ||
                   expression_needs_temps(e->as.binary.l, checkpoint) || expression_needs_temps(e->as.binary.r, checkpoint);
        default: return 0;
    }
}

static int needs_temps(const Expr *e) { return expression_needs_temps(e, 1); }

static void emit_full_expr(FILE *o, const Expr *e) {
    int protect = g_gc_strings && expression_needs_temps(e, 0);
    if (protect) fputs("WIND_STR_EXPR(", o);
    emit_expr(o, e);
    if (protect) fputc(')', o);
}

static void emit_gc_root(FILE *o, const char *name, int ind) {
    indent(o, ind);
    fprintf(o, "WIND_STR_ROOT(%s, %d);\n", name, g_gc_id++);
}

static void emit_gc_slot(FILE *o, const char *name, const char *trace, int ind) {
    indent(o, ind);
    fprintf(o, "WIND_ROOT(&%s, %d, 1, %s);\n", name, g_gc_id++, trace);
}

static void emit_gc_json_root(FILE *o, const char *name, int ind) {
    emit_gc_slot(o, name, "_wj_trace_slots", ind);
}

static void emit_gc_collection_root(FILE *o, const char *name, VType type, int ind) {
    if (!g_gc_strings) return;
    if (type.ck == CK_SCALAR && (reference(type.elem) || wind_is_shared(&cg_program->type_table, type.elem))) {
        emit_gc_slot(o, name, "wind_ref_trace_slots", ind);
        return;
    }
    if (type.ck == CK_SCALAR && hosted_structure(cg_types, type.elem)) {
        indent(o, ind);
        fprintf(o, "WIND_ROOT(&%s, %d, 1, wind$trace%d);\n", name, g_gc_id++, -1 - (int)type.elem);
    } else if (type.ck == CK_LIST || type.ck == CK_DICT) {
        indent(o, ind);
        fprintf(o, "WIND_ROOT(&%s, %d, 1, %s);\n", name, g_gc_id++,
                type.ck == CK_LIST ? "_wl_trace_slots" : "_wd_trace_slots");
    } else if (type.ck == CK_ARRAY && type.elem == WT_STR) {
        indent(o, ind);
        fprintf(o, "WIND_ROOT(%s, %d, sizeof %s / sizeof *%s, wind_str_trace_slots);\n",
                name, g_gc_id++, name, name);
    }
}

static void emit_gc_expr_start(FILE *o) {
    if (g_gc_strings) fputs("WIND_STR_EXPR(", o);
}

static void emit_gc_expr_end(FILE *o) {
    if (g_gc_strings) fputc(')', o);
}

/* Only expressions that emit literal C initializers; no user code, calls,
   managed references or implicit runtime conversions. */
static int literal_list_item(const Expr *e, WType element) {
    if (e->implicit_conversion != WIND_CONVERT_NONE || e->null_literal) return 0;
    if (element == WT_INT || element == WT_BOOL)
        return e->scalar.constant && (e->resolved_type == WT_INT || e->resolved_type == WT_BOOL);
    if (element == WT_FRAC)
        return e->kind == EX_FRAC || (e->scalar.constant &&
               (e->resolved_type == WT_INT || e->resolved_type == WT_BOOL));
    return element == WT_STR && e->kind == EX_STR && !e->scalar.constant;
}

static int emit_literal_list(FILE *o, const Expr *list, const char *name, WType element, int ind) {
    /* Small lists keep their original code and allocation profile. */
    if (list->as.list.n < 16) return 0;
    for (int i = 0; i < list->as.list.n; i++)
        if (!literal_list_item(list->as.list.items[i], element)) return 0;
    indent(o, ind);
    fprintf(o, "{ static %s const wind$literal[] = {", ctype(element));
    for (int i = 0; i < list->as.list.n; i++) {
        if (i) fputs(", ", o);
        emit_expr(o, list->as.list.items[i]);
    }
    fputs("}; ", o);
    emit_gc_expr_start(o);
    fprintf(o, "_wl_init_literal(%s, wind$literal, %d)", name, list->as.list.n);
    emit_gc_expr_end(o);
    fputs("; }\n", o);
    return 1;
}

static void emit_list_items(FILE *o, const Stmt *s, const char *name, WType el, int ind) {
    if (fixed(el)) cg_fail("fixed-width list elements are not supported");
    const Expr *lst = s->as.decl.init;
    if (!lst) return;
    while (lst->kind == EX_GROUP) lst = lst->as.group.inner;
    if (lst->kind != EX_LIST) cg_fail("list '%s' initializer expects a [..] literal", s->as.decl.name);
    if (emit_literal_list(o, lst, name, el, ind)) return;
    for (int i = 0; i < lst->as.list.n; i++) {
        const Expr *item = lst->as.list.items[i];
        indent(o, ind);
        emit_gc_expr_start(o);
        fprintf(o, "_wl_push_%s(%s, ", list_suffix(el), name);
        emit_expr(o, item);
        fputc(')', o);
        emit_gc_expr_end(o);
        fputs(";\n", o);
    }
}

static void emit_dict_items(FILE *o, const Stmt *s, const char *name, WType key, WType value, int ind) {
    if (fixed(key) || fixed(value)) cg_fail("fixed-width dictionary keys and values are not supported");
    const Expr *d = s->as.decl.init;
    if (!d) return;
    while (d->kind == EX_GROUP) d = d->as.group.inner;
    if (d->kind != EX_DICT) cg_fail("dict '%s' initializer expects a [key: value, ...] literal", s->as.decl.name);
    for (int i = 0; i < d->as.dict.n; i++) {
        indent(o, ind);
        emit_gc_expr_start(o);
        fputs("({ uint64_t wind$key = ", o);
        emit_dict_pack(o, key, d->as.dict.keys[i], 1);
        fputs("; uint64_t wind$value = ", o);
        emit_dict_pack(o, value, d->as.dict.vals[i], 1);
        fprintf(o, "; _wd_set(%s, wind$key, wind$value); })", name);
        emit_gc_expr_end(o);
        fputs(";\n", o);
    }
}

static void emit_gc_checkpoint(FILE *o, int ind) {
    if (!g_gc_strings) return;
    indent(o, ind);
    fputs("WIND_CHECKPOINT();\n", o);
}

static const char *local_qualifier(void) {
    return g_volatile ? " volatile" : "";
}

static void emit_local_decl(FILE *o, const Stmt *s, int ind) {
    if (cg_func && cg_func->as.func.constructor && cg_func->as.func.object_receiver && cg_func->as.func.body.items[0] == s) return;
    VType v = s->as.decl.view;
    char name[32];
    snprintf(name, sizeof name, "wind$local%u", s->symbol);
    if (!s->as.decl.dtype.base.ownership && wind_escape_on_stack(&cg_escape, s)) {
        const WindStruct *object = wind_nominal_by_id(cg_program, v.elem);
        const Expr *init = s->as.decl.init;
        while (init->kind == EX_GROUP) init = init->as.group.inner;
        char storage[32];
        snprintf(storage, sizeof storage, "wind$stack%u", s->symbol);
        indent(o, ind);
        fprintf(o, "%s %s;\n", object->c_name, storage);
        indent(o, ind);
        fprintf(o, "%s %s = WIND_STR_EXPR(", ctype(v.elem), name);
        wind_emit_object_call(o, init, emit_expr, ctype, "_wind$function", NULL, storage);
        fputs(");\n", o);
        return;
    }
    if (v.ck == CK_ARRAY) {
        indent(o, ind);
        fprintf(o, "%s%s %s[%" PRIu64 "] = {0};\n",
                ctype(v.elem), local_qualifier(), name, s->scalar_count);
        emit_gc_collection_root(o, name, v, ind);
        return;
    }
    if (v.ck == CK_LIST || v.ck == CK_DICT) {
        int list = v.ck == CK_LIST;
        const char *storage = name, *type = list ? "_wl" : "_wd";
        if (!s->as.decl.init) {
            indent(o, ind);
            fprintf(o, "%s *%s %s = NULL;\n", type, local_qualifier(), name);
            emit_gc_collection_root(o, name, v, ind);
            return;
        }
        const Expr *init = s->as.decl.init;
        while (init->kind == EX_GROUP) init = init->as.group.inner;
        if (init->kind != (list ? EX_LIST : EX_DICT)) {
            int temporary = g_gc_id++;
            indent(o, ind);
            fprintf(o, "%s *wind$collection_init%d = ", type, temporary);
            emit_full_expr(o, init);
            fputs(";\n", o);
            indent(o, ind);
            fprintf(o, "%s *%s %s = wind$collection_init%d;\n", type, local_qualifier(), name, temporary);
            emit_gc_collection_root(o, name, v, ind);
            return;
        }
        char temporary[40];
        if (s->as.decl.init) {
            snprintf(temporary, sizeof temporary, "_wind$init%d", g_gc_id++);
            storage = temporary;
        }
        indent(o, ind);
        fprintf(o, "%s *%s %s = ", type, local_qualifier(), storage);
        if (list) emit_new_list(o, v.elem);
        else fprintf(o, "_wd_new(%d, %d)", v.key == WT_STR, v.elem == WT_STR);
        fputs(";\n", o);
        emit_gc_collection_root(o, storage, v, ind);
        if (list) emit_list_items(o, s, storage, v.elem, ind);
        else emit_dict_items(o, s, storage, v.key, v.elem, ind);
        if (storage == temporary) {
            indent(o, ind);
            fprintf(o, "%s *%s %s = %s;\n", type, local_qualifier(), name, storage);
            emit_gc_collection_root(o, name, v, ind);
            indent(o, ind); fprintf(o, "%s = NULL;\n", storage);
        }
        return;
    }
    WType t = v.elem;
    int temporary = g_gc_id++;
    if (s->as.decl.init) {
        /* Инициализатор видит внешнюю переменную, а не новую. */
        indent(o, ind);
        fprintf(o, "%s _wind$init%d = ", ctype(t), temporary);
        emit_full_expr(o, s->as.decl.init);
        fputs(";\n", o);
    }
    indent(o, ind);
    fprintf(o, "%s%s %s = ", ctype(t), local_qualifier(), name);
    if (s->as.decl.init) fprintf(o, "_wind$init%d", temporary);
    else fputs(t == WT_STR ? "\"\"" : hosted_structure(cg_types, t) ? "{0}" : "0", o);
    fputs(";\n", o);
    if (t >= WT_C_RESOURCE_BASE && s->as.decl.dtype.base.ownership == WIND_UNIQUE)
        fprintf(o, "WIND_CLEANUP(wind$resource%u, wind$drop%d, (void *)&%s);\n", s->symbol, (int)t, name);
    if (g_gc_strings) {
        if (t == WT_STR && wind_liveness_needs_root(&cg_live, s->symbol)) emit_gc_root(o, name, ind);
        if (t == WT_JSON) emit_gc_json_root(o, name, ind);
        emit_gc_collection_root(o, name, vt_scalar(t), ind);
    }
}

static void emit_extended_local(FILE *out, SymbolId id, int ind) {
    const WindDeferSlot *slot = wind_defer_extended_slot(&cg_defer, id);
    if (!slot || !wind_emit_defer_extend(out, &cg_defer, id)) return;
    char name[32];
    snprintf(name, sizeof name, "wind$local%u", id);
    VType v = slot->view;
    if (v.ck == CK_SCALAR) v = hosted_type_view(cg_types, v.elem);
    if (g_gc_strings && v.ck == CK_SCALAR && v.elem == WT_STR) emit_gc_root(out, name, ind);
    if (g_gc_strings && v.ck == CK_SCALAR && v.elem == WT_JSON) emit_gc_json_root(out, name, ind);
    emit_gc_collection_root(out, name, v, ind);
}

static const char *assignop_c(TokenKind op) {
    switch (op) {
        case TK_ASSIGN: return "="; case TK_PLUS_EQ: return "+=";
        case TK_MINUS_EQ: return "-="; case TK_STAR_EQ: return "*=";
        case TK_SLASH_EQ: return "/="; default: cg_fail("unknown assignment operator"); return "?";
    }
}

static TypeId resource_return_type;
static void discard_failed_return(FILE *o) {
    if (resource_return_type >= WT_C_RESOURCE_BASE)
        fprintf(o, "wind$drop%d((void *)&wind$return_value);\n", (int)resource_return_type);
}

static void emit_wgc_try(FILE *o, const Stmt *s, int ind) {
    indent(o, ind); fputs("{\n", o);
    indent(o, ind + 1); fputs("_wt_frame _wt_local __attribute__((cleanup(_wt_leave))) = _wt_enter();\n", o);
    indent(o, ind + 1); fputs("if (setjmp(_wt_jb[_wt_local.index]) == 0) {\n", o);
    emit_block(o, &s->as.tryc.body, ind + 2);
    indent(o, ind + 1); fputs("} else {\n", o);
    if (s->symbol) {
        char name[32];
        snprintf(name, sizeof name, "wind$local%u", s->symbol);
        indent(o, ind + 2); fprintf(o, "char *volatile %s = (char *)_wt_msg;\n", name);
        if (resource_return_type >= WT_C_RESOURCE_BASE || wind_liveness_needs_root(&cg_live, s->symbol)) emit_gc_root(o, name, ind + 2);
        emit_extended_local(o, s->symbol, ind + 2);
    }
    indent(o, ind + 2); fputs("_wt_caught();\n", o);
    discard_failed_return(o);
    emit_gc_checkpoint(o, ind + 2);
    emit_block_body(o, &s->as.tryc.catch_b, ind + 2);
    indent(o, ind + 1); fputs("}\n", o);
    indent(o, ind); fputs("}\n", o);
}

static void emit_spawn(FILE *o, const Stmt *s, int ind) {
    const Stmt *worker = s->task_worker;
    unsigned id = s->symbol, target = worker->symbol;
    indent(o, ind);
    fprintf(o, "WindTask *volatile wind$local%u = NULL;\n", id);
    if (g_gc_strings) {
        fprintf(o, "WIND_ROOT(&wind$local%u, task%u, 1, wind_task_trace);\n", id, id);
        fputs("{ WindStrTemps wind$args __attribute__((cleanup(wind_str_temps_leave))); wind_str_temps_enter(&wind$args);\n", o);
    } else fputs("{\n", o);
    fprintf(o, "wind$packet%u *packet = wind_str_alloc_traced(sizeof *packet, wind$packet_trace%u);\n", target, target);
    fputs("memset(packet, 0, sizeof *packet);\n", o);
    for (int i = 0; i < worker->as.func.nparams; i++) {
        TypeId type = worker->as.func.params[i].resolved;
        if (type >= WT_C_RESOURCE_BASE)
            fprintf(o, "WIND_CLEANUP(wind$pending%d, wind$drop%d, &packet->arg%d);\n", i, (int)type, i);
        fprintf(o, "packet->arg%d = ", i);
        emit_expr(o, s->as.decl.init->as.call.args[i + 1]);
        fputs(";\n", o);
    }
    for (int i = 0; i < worker->as.func.nparams; ++i) {
        TypeId type = worker->as.func.params[i].resolved;
        if (type >= WT_C_RESOURCE_BASE) fprintf(o, "wind_ffi_escrow(packet->arg%d, %d);\n", i, (int)type);
    }
    if (worker->as.func.result_type >= WT_C_RESOURCE_BASE)
        fprintf(o, "wind$local%u = wind_task_start_with_dispose(wind$worker%u, packet, wind$dispose%u);\n", id, target, target);
    else fprintf(o, "wind$local%u = wind_task_start(wind$worker%u, packet);\n", id, target);
    for (int i = worker->as.func.nparams; i-- > 0;)
        if (worker->as.func.params[i].resolved >= WT_C_RESOURCE_BASE)
            fprintf(o, "wind_cleanup_disarm(&wind$pending%d);\n", i);
    fputs("}\n", o);
    fprintf(o, "WIND_CLEANUP(wind$join%u, wind_task_cleanup, (void *)&wind$local%u);\n", id, id);
}

static void emit_stmt(FILE *o, const Stmt *s, int ind) {
    switch (s->kind) {
        case ST_VAR_DECL:
            if (s->task_worker) {
                emit_spawn(o, s, ind);
                break;
            }
            emit_local_decl(o, s, ind);
            if (!s->as.decl.is_global) emit_extended_local(o, s->symbol, ind);
            break;
        case ST_ASSIGN: {
            const Expr *tgt = s->as.assign.target;
            while (tgt->kind == EX_GROUP) tgt = tgt->as.group.inner;
            const Expr *value = s->as.assign.value;
            TokenKind op = s->as.assign.op;
            WindStorePlan plan = s->as.assign.plan;
            WType target = plan.type;
            if (target >= WT_C_RESOURCE_BASE && tgt->ownership == WIND_UNIQUE) {
                fputs("{ WindFfiHandle replacement = ", o);
                emit_full_expr(o, value);
                fprintf(o, "; wind$drop%d((void *)&wind$local%u); wind$local%u = replacement; }\n",
                        (int)target, tgt->symbol, tgt->symbol);
                break;
            }
            const Expr *slot = list_place(tgt);
            if (slot) {
                indent(o, ind);
                emit_gc_expr_start(o);
                fputs("({ ", o);
                capture_list_place(o, slot);
                if (op != TK_ASSIGN) {
                    fprintf(o, "%s wind$old = ", ctype(target));
                    emit_place(o, tgt);
                    fputs("; ", o);
                }
                fprintf(o, "%s wind$rhs = ", ctype(target));
                emit_expr(o, value);
                fputs("; ", o);
                if (tgt == slot) {
                    fprintf(o, "_wl_set_%s(wind$place_list, wind$place_index, wind$rhs); ", list_suffix(target));
                    if (!g_gc_strings) fputs("GC_reachable_here(wind$place_list); ", o);
                    fputs("})", o);
                    emit_gc_expr_end(o);
                    fputs(";\n", o);
                    break;
                }
                emit_place(o, tgt);
                fputs(" = ", o);
                if (op == TK_ASSIGN) fputs("wind$rhs", o);
                else if (fixed(target)) {
                    wind_emit_narrow_start(o, &operands, target);
                    fprintf(o, "(uint32_t)wind$old %c (uint32_t)wind$rhs))", *assignop_c(op));
                } else if (target == WT_FRAC) fprintf(o, "wind$old %c wind$rhs", *assignop_c(op));
                else fprintf(o, "%s_wind_int('%c', wind$old, wind$rhs)", plan.result_conversion == WIND_CONVERT_BOOL ? "!!" : "", *assignop_c(op));
                fputs("; ", o);
                if (!g_gc_strings) fputs("GC_reachable_here(wind$place_list); ", o);
                fputs("})", o);
                emit_gc_expr_end(o);
                fputs(";\n", o);
                break;
            }
            VType cv = tgt->kind == EX_INDEX ? coll_vtype(tgt->as.index.coll) : vt_scalar(WT_UNKNOWN);
            if (cv.ck == CK_DICT) {
                indent(o, ind);
                emit_gc_expr_start(o);
                fputs("({ _wd *wind$dict = ", o);
                emit_expr(o, tgt->as.index.coll);
                fprintf(o, "; %s wind$key = ", ctype(cv.key));
                emit_expr(o, tgt->as.index.idx);
                fprintf(o, "; %s wind$item = ", ctype(cv.elem));
                emit_expr(o, value);
                fputs("; _wd_set(wind$dict, ", o);
                const char *names[] = {"wind$key", "wind$item"};
                WType types[] = {cv.key, cv.elem};
                for (int i = 0; i < 2; i++) {
                    if (i) fputs(", ", o);
                    if (types[i] == WT_STR) fprintf(o, "(uint64_t)(uintptr_t)wstr_dup(%s)", names[i]);
                    else if (types[i] == WT_FRAC) fprintf(o, "_wd_packf(%s)", names[i]);
                    else fprintf(o, "(uint64_t)%s", names[i]);
                }
                fputs("); })", o);
                emit_gc_expr_end(o); fputs(";\n", o);
                break;
            }
            {
                indent(o, ind);
                int object_place = tgt->place.root && tgt->place.root->field.reference;
                if (object_place) { emit_gc_expr_start(o); fputs("({ ", o); }
                fputs("{ __auto_type _wind_dst = ", o);
                int protect = g_gc_strings && !object_place && needs_temps(tgt);
                if (protect) emit_gc_expr_start(o);
                fputs("&(", o);
                emit_place(o, tgt);
                fputc(')', o);
                if (protect) emit_gc_expr_end(o);
                fputs("; ", o);
                if (op != TK_ASSIGN) fprintf(o, "%s _wind_old = *_wind_dst; ", ctype(target));
                fprintf(o, "%s _wind_rhs = ", ctype(target));
                emit_full_expr(o, value);
                fputs("; *_wind_dst = ", o);
                if (op == TK_ASSIGN) fputs("_wind_rhs", o);
                else if (fixed(target)) {
                    wind_emit_narrow_start(o, &operands, target);
                    fprintf(o, "(uint32_t)_wind_old %s (uint32_t)_wind_rhs))",
                            wind_c_binop(op == TK_PLUS_EQ ? TK_PLUS : op == TK_MINUS_EQ ? TK_MINUS : TK_STAR));
                } else if (target == WT_FRAC) fprintf(o, "_wind_old %c _wind_rhs", *assignop_c(op));
                else fprintf(o, "%s_wind_int('%c', _wind_old, _wind_rhs)",
                             plan.result_conversion == WIND_CONVERT_BOOL ? "!!" : "", *assignop_c(op));
                fputs("; }", o);
                if (object_place) { fputs(" })", o); emit_gc_expr_end(o); fputc(';', o); }
                fputc('\n', o);
                break;
            }
        }
        case ST_LOCK: {
            unsigned id = s->symbol;
            fprintf(o, "{ void *volatile wind$mutex%u = ", id);
            emit_expr(o, s->as.loopl.coll);
            fputs(";\n", o);
            if (g_gc_strings) fprintf(o, "WIND_ROOT(&wind$mutex%u, mutex%u, 1, wind_ref_trace_slots);\n", id, id);
            const WindTypeShape *shape = wind_type_shape(&cg_program->type_table, s->as.loopl.coll->resolved_type);
            TypeId type = shape ? shape->element : WT_INT;
            fprintf(o, "%s volatile wind$local%u = 0; WindGuard wind$lock_guard%u = {wind$mutex%u, &wind$local%u, sizeof wind$local%u};\n",
                    ctype(type), id, id, id, id, id);
            if (g_gc_strings && (type == WT_STR || reference(type)))
                fprintf(o, "WIND_ROOT(&wind$local%u, locked%u, 1, wind_ref_trace_slots);\n", id, id);
            fprintf(o, "wind_mutex_enter(&wind$lock_guard%u); WIND_CLEANUP(wind$unlock%u, wind_mutex_leave, &wind$lock_guard%u);\n", id, id, id);
            emit_flow_body(o, &s->as.loopl.body, ind + 1, id);
            fputs("}\n", o);
            break;
        }
        case ST_IF: case ST_WHILE: case ST_REPEAT:
        case ST_FOR: {
            HostedFlow flow = {&g_rep_id, g_gc_strings, local_qualifier(),
                               emit_full_expr, needs_temps, emit_flow_body};
            wind_emit_hosted_flow(o, &flow, s, ind);
            break;
        }
        case ST_RETURN: {
            if (cg_func && cg_func->as.func.result_type >= WT_C_RESOURCE_BASE) {
                fprintf(o, "wind$drop%d((void *)&wind$return_value); wind$return_value = ", (int)cg_func->as.func.result_type);
                emit_full_expr(o, s->as.ret.value);
                fputs("; return wind$return_value;\n", o);
                break;
            }
            if (g_gc_strings && g_in_main) {
                indent(o, ind); fputs("{ int _wind_status = ", o);
                if (s->as.ret.value) emit_full_expr(o, s->as.ret.value);
                else fputc('0', o);
                fputs(cg_memcheck.level ? "; wind_cleanup_unwind(NULL); return wind_str_memcheck_finish(_wind_status, \"normal\"); }\n" :
                      "; wind_cleanup_unwind(NULL); wind_str_destroy(); return _wind_status; }\n", o);
                break;
            }
            if (g_gc_strings && (cg_defer.plan.site_count || cg_program->threads) && s->as.ret.value && cg_func) {
                indent(o, ind); fputs("wind$return_value = ", o);
                emit_full_expr(o, s->as.ret.value);
                fputs("; return wind$return_value;\n", o);
                break;
            }
            indent(o, ind); fputs("return", o);
            if (s->as.ret.value) {
                fputc(' ', o);
                 emit_full_expr(o, s->as.ret.value);
            }
            fputs(";\n", o);
            break;
        }
        case ST_TRY: {
            if (g_gc_strings) {
                emit_wgc_try(o, s, ind);
                break;
            }
            indent(o, ind); fputs("{\n", o);
            indent(o, ind + 1);
            fputs("_wt_frame _wt_guard __attribute__((cleanup(_wt_leave))) = _wt_enter();\n", o);
            indent(o, ind + 1);
            fputs("if (setjmp(_wt_jb[_wt_guard.index]) == 0) {\n", o);
            emit_block(o, &s->as.tryc.body, ind + 2);
            indent(o, ind + 1); fputs("} else {\n", o);
            if (s->symbol) {
                indent(o, ind + 2);
                fprintf(o, "char *volatile wind$local%u = (char*)_wt_msg; (void)wind$local%u;\n", s->symbol, s->symbol);
                emit_extended_local(o, s->symbol, ind + 2);
            }
            indent(o, ind + 2); fputs("_wt_caught();\n", o);
    discard_failed_return(o);
            emit_block_body(o, &s->as.tryc.catch_b, ind + 2);
            indent(o, ind + 1); fputs("}\n", o);
            indent(o, ind); fputs("}\n", o);
            break;
        }
        case ST_THROW:
            indent(o, ind); fputs("_wt_throw(", o);
            emit_full_expr(o, s->as.throwc.value);
            fputs(");\n", o);
            break;
        case ST_DEFER:
            indent(o, ind);
            wind_emit_defer_registration(o, &cg_defer, s);
            break;
        case ST_BREAK:    indent(o, ind); fputs("break;\n", o); break;
        case ST_CONTINUE: indent(o, ind); fputs("continue;\n", o); break;
        case ST_LOOP: {
            VType cv = coll_vtype(s->as.loopl.coll);
            int id = g_rep_id++;
            if (cv.ck != CK_LIST && cv.ck != CK_DICT) cg_fail("loop..in is supported over lists and dicts");
            char name[40], var[32];
            snprintf(name, sizeof name, "_wind$collection%d", id);
            snprintf(var, sizeof var, "wind$local%u", s->symbol);
            indent(o, ind); fputs("{\n", o);
            indent(o, ++ind);
            fprintf(o, "%s *%s = ", cv.ck == CK_LIST ? "_wl" : "_wd", name);
            emit_full_expr(o, s->as.loopl.coll); fputs(";\n", o);
            emit_gc_collection_root(o, name, cv, ind);
            indent(o, ind);
            fprintf(o, "_wind_iteration _wind$guard%d __attribute__((cleanup(_wind_iter_leave)));\n", id);
            indent(o, ind);
            fprintf(o, "_wind_iter_enter(&_wind$guard%d, &%s->iterators);\n", id, name);
            if (cv.ck == CK_LIST) {
                indent(o, ind);
                fprintf(o, "for (int _wind$index%d = 0; _wind$index%d < _wl_len(%s); _wind$index%d++) {\n", id, id, name, id);
                indent(o, ind + 1);
                fprintf(o, "%s%s %s = _wl_get_%s(%s, _wind$index%d);\n", ctype(cv.elem), local_qualifier(),
                         var, list_suffix(cv.elem), name, id);
                VType element = hosted_type_view(cg_types, cv.elem);
                emit_gc_collection_root(o, var, element, ind + 1);
                if (g_gc_strings && cv.elem == WT_STR && wind_liveness_needs_root(&cg_live, s->symbol))
                    emit_gc_root(o, var, ind + 1);
                emit_extended_local(o, s->symbol, ind + 1);
                emit_gc_checkpoint(o, ind + 1);
                emit_block_body(o, &s->as.loopl.body, ind + 1);
                indent(o, ind); fputs("}\n", o);
            } else {
                indent(o, ind);
                fprintf(o, "int _wind$bucket%d = 0;\n", id);
                indent(o, ind);
                fprintf(o, "for (_wde *_wind$entry%d = _wd_next(%s, &_wind$bucket%d, NULL); _wind$entry%d; "
                           "_wind$entry%d = _wd_next(%s, &_wind$bucket%d, _wind$entry%d)) {\n",
                        id, name, id, id, id, name, id, id);
                indent(o, ind + 1);
                fprintf(o, "%s%s %s = ", ctype(cv.key), local_qualifier(), var);
                emit_unpack_open(o, cv.key);
                fprintf(o, "_wind$entry%d->key);\n", id);
                if (g_gc_strings && cv.key == WT_STR && wind_liveness_needs_root(&cg_live, s->symbol))
                    emit_gc_root(o, var, ind + 1);
                emit_extended_local(o, s->symbol, ind + 1);
                emit_gc_checkpoint(o, ind + 1);
                emit_block_body(o, &s->as.loopl.body, ind + 1);
                indent(o, ind); fputs("}\n", o);
            }
            indent(o, ind - 1); fputs("}\n", o);
            break;
        }
        case ST_EXPR:
            indent(o, ind);
            fputs("(void)(", o);
            emit_full_expr(o, s->as.expr.expr);
            fputs(");\n", o);
            break;
        case ST_HTTP_SERVE: {
            indent(o, ind);   fputs("{\n", o);
            indent(o, ind+1); fputs("WindSocket _wh_sfd = _wh_listen((int)(", o);
            emit_full_expr(o, s->as.serve.port); fputs("));\n", o);
            indent(o, ind+1); fputs("WIND_CLEANUP(_wind_server, _wh_close_socket, &_wh_sfd);\n", o);
            indent(o, ind+1); fputs("char _wh_path[2048];\n", o);
            indent(o, ind+1); fputs("for(;;){\n", o);
            indent(o, ind+2); fputs("WindSocket _wh_cfd = _wh_accept(_wh_sfd, _wh_path, sizeof _wh_path);\n", o);
            indent(o, ind+2); fputs("if(_wh_cfd == WIND_INVALID_SOCKET) continue;\n", o);
            indent(o, ind+2); fputs("WIND_CLEANUP(_wind_client, _wh_close_socket, &_wh_cfd);\n", o);
            indent(o, ind+2); fputs("const char *_wh_body;\n", o);
            for (int i = 0; i < s->as.serve.nroutes; i++) {
                const Route *rt = &s->as.serve.routes[i];
                if (infer(rt->handler) != WT_STR)
                    cg_fail("http.serve: route handler must produce a str");
                indent(o, ind+2);
                fprintf(o, "%sif(strcmp(_wh_path, ", i ? "else " : "");
                emit_full_expr(o, rt->path); fputs(")==0) _wh_body = ", o);
                emit_full_expr(o, rt->handler); fputs(";\n", o);
            }
            indent(o, ind+2);
            fputs(s->as.serve.nroutes ? "else _wh_body = \"404 Not Found\";\n"
                                      : "_wh_body = \"404 Not Found\";\n", o);
            indent(o, ind+2); fputs("_wh_respond(_wh_cfd, _wh_body);\n", o);
            emit_gc_checkpoint(o, ind + 2);
            indent(o, ind+1); fputs("}\n", o);
            indent(o, ind);   fputs("}\n", o);
            break;
        }
        default:
            cg_fail("this statement is not supported yet");
    }
}

static int stmt_needs_checkpoint(const Stmt *s) {
    switch (s->kind) {
        case ST_VAR_DECL:
            return s->as.decl.dtype.kind == DT_LIST || s->as.decl.dtype.kind == DT_DICT ||
                   (s->as.decl.init && needs_temps(s->as.decl.init));
        case ST_ASSIGN:
            return needs_temps(s->as.assign.target) ||
                   needs_temps(s->as.assign.value);
        case ST_EXPR: return needs_temps(s->as.expr.expr);
        case ST_IF:
            for (int i = 0; i < s->as.iff.nclauses; i++)
                if (needs_temps(s->as.iff.clauses[i].cond)) return 1;
            return 0;
        case ST_LOCK: return 1;
        case ST_WHILE: return needs_temps(s->as.whilel.cond);
        case ST_REPEAT: return needs_temps(s->as.repeatl.count);
        case ST_FOR: return 1;
        default: return 0;
    }
}

static void emit_stmt_at_checkpoint(FILE *o, const Stmt *s, int ind) {
    const Stmt *saved_stmt = cg_stmt;
    const WindSource *saved_source = cg_source;
    cg_at(s);
    unsigned mc = cg_memcheck.level == 3 && s->kind != ST_DEFER ? emit_mc_site(o, s, ind) : 0;
    int checkpoint = g_gc_strings && stmt_needs_checkpoint(s);
    emit_stmt(o, s, ind);
    for (size_t i = wind_liveness_first_drop(&cg_live, s);
         i < cg_live.drop_count && cg_live.drops[i].statement == s; ++i) {
        indent(o, ind);
        fprintf(o, "wind$local%u = NULL;\n", cg_live.drops[i].symbol);
    }
    if (mc) fprintf(o, "wind_mc_site_leave(&wind$site_guard%u);\n", mc);
    if (checkpoint) emit_gc_checkpoint(o, ind);
    cg_stmt = saved_stmt;
    cg_source = saved_source;
}

static void emit_block_body(FILE *o, const Block *b, int ind) {
    for (int i = 0; i < b->n; i++) emit_stmt_at_checkpoint(o, b->items[i], ind);
}

static void emit_block(FILE *o, const Block *b, int ind) {
    emit_block_body(o, b, ind);
}

static void emit_func_signature(FILE *o, const Stmt *s) {
    WType ret = s->as.func.result_type;
    fprintf(o, "static %s _wind$function%u(", ctype(ret), s->symbol);
    int method = s->as.func.object_receiver || (s->as.func.owner_type < 0 && !s->as.func.constructor && !(s->as.func.flags & WIND_STATIC));
    if (s->as.func.object_receiver) fputs("void *wind$self", o);
    else if (method) fprintf(o, "volatile %s *wind$self", ctype(s->as.func.owner_type));
    else if (s->as.func.nparams == 0) fputs("void", o);
    for (int i = 0; i < s->as.func.nparams; i++) {
        if (i || method) fputs(", ", o);
        fprintf(o, "%s%s wind$local%u", ctype(s->as.func.params[i].resolved), local_qualifier(),
                s->as.func.params[i].symbol);
    }
    fputc(')', o);
}

static void plan_body(const Block *body, const Stmt *function) {
    wind_plan_defer(&cg_defer.plan, body, function);
    if (!g_gc_strings) return;
    WindCfg cfg;
    wind_cfg_build(&cfg, body, 1);
    wind_liveness_build(&cg_live, &cfg, &cg_defer.plan);
    if (!cg_memcheck.level) wind_escape_build(&cg_escape, &cfg, &cg_defer.plan, cg_program);
    wind_cfg_destroy(&cfg);
}

static void finish_body(void) {
    cg_escape = (WindEscape){0};
    wind_liveness_destroy(&cg_live);
    wind_defer_plan_destroy(&cg_defer.plan);
}

static void emit_func(FILE *o, const Stmt *s) {
    cg_at(s);
    cg_func = s;
    g_volatile = hosted_analysis_has_try(cg_analysis, &s->as.func.body);
    plan_body(&s->as.func.body, s);
    cg_defer.owner = s->symbol;
    wind_emit_defer_helpers(o, &cg_defer);
    resource_return_type = s->as.func.result_type;
    emit_func_signature(o, s);
    fputs(" {\n", o);
    if (s->as.func.result_type >= WT_C_RESOURCE_BASE)
        fprintf(o, "volatile WindFfiHandle wind$return_value = {0}; WIND_CLEANUP(wind$return_guard, wind$return_drop%d, (void *)&wind$return_value);\n",
                (int)s->as.func.result_type);
    if (s->as.func.object_receiver && g_gc_strings) emit_gc_slot(o, "wind$self", "wind_ref_trace_slots", 1);
    for (int i = 0; i < s->as.func.nparams; i++) {
        const Param *p = &s->as.func.params[i];
        WType t = p->resolved;
        char name[32];
        snprintf(name, sizeof name, "wind$local%u", p->symbol);
        if (t >= WT_C_RESOURCE_BASE && p->type.ownership == WIND_UNIQUE)
            fprintf(o, "WIND_CLEANUP(wind$resource%u, wind$drop%d, (void *)&%s);\n", p->symbol, (int)t, name);
        if (g_gc_strings && t == WT_STR && wind_liveness_needs_root(&cg_live, p->symbol))
            emit_gc_root(o, name, 1);
        if (g_gc_strings && t == WT_JSON) emit_gc_json_root(o, name, 1);
        emit_gc_collection_root(o, name, hosted_type_view(cg_types, t), 1);
    }
    emit_gc_checkpoint(o, 1);
    if (g_gc_strings && (cg_defer.plan.site_count || cg_program->threads) && s->as.func.result_type != WT_VOID &&
        s->as.func.result_type < WT_C_RESOURCE_BASE) {
        WType type = s->as.func.result_type;
        fprintf(o, "    %s volatile wind$return_value = {0};\n", ctype(type));
        if (type == WT_STR) emit_gc_root(o, "wind$return_value", 1);
        else if (type == WT_JSON) emit_gc_json_root(o, "wind$return_value", 1);
        else emit_gc_collection_root(o, "wind$return_value", hosted_type_view(cg_types, type), 1);
    }
    wind_emit_defer_function_stack(o, &cg_defer);
    emit_block_body(o, &s->as.func.body, 1);
    fputs("}\n\n", o);
    wind_emit_defer_function_end(o, &cg_defer);
    g_volatile = 0;
    cg_func = NULL;
    resource_return_type = WT_UNKNOWN;
    finish_body();
}

static void emit_callbacks(FILE *out) {
    if (!cg_has_callbacks) return;
    HostedFfiEmitter ffi = ffi_emitter();
    wind_emit_hosted_callbacks(out, &ffi, cg_has_retained);
}

static void emit_objects(FILE *out) {
    if (cg_program->threads) {
        for (int i = 0; i < cg_program->nstructures; i++) {
            const WindStruct *s = &cg_program->structures[i];
            if (s->kind == WIND_NOMINAL_INTERFACE) continue;
            int id = -1 - (int)s->id;
            fprintf(out, "static void wind$edges%d(WindSnapshot *, void *);\n", id);
            if (s->kind == WIND_NOMINAL_CLASS && !s->abstract)
                fprintf(out, "static void *wind$clone%d(const void *);\n", id);
        }
    }
    wind_emit_dispatch(out, cg_program, "_wind$function", 1);
    for (int i = 0; i < cg_program->nstructures; i++) {
        const WindStruct *s = &cg_program->structures[i];
        if (s->kind != WIND_NOMINAL_CLASS || s->abstract) continue;
        int id = -1 - (int)s->id;
        if (g_gc_strings)
            fprintf(out, "static void wind$trace_object%d(const void *p, WindGcVisit visit, void *ctx) { wind$trace%d(p, 1, visit, ctx); }\n", id, id);
        fprintf(out, "static inline void *wind$init%d(%s *p) { ", id, s->c_name);
        fprintf(out, "*p = (%s){0}; ((struct wind$object *)(void *)p)->dispatch = &wind$table%d; return p; }\n", s->c_name, id);
        fprintf(out, "static inline __attribute__((unused)) void *wind$new%d(void) { %s *p = ", id, s->c_name);
        if (g_gc_strings) fprintf(out, "wind_str_alloc_traced(sizeof *p, wind$trace_object%d)", id);
        else fputs("GC_MALLOC(sizeof *p)", out);
        fputs("; if (!p) { fputs(\"Wind: cannot allocate object\\n\", stderr); exit(EXIT_FAILURE); } ", out);
        fprintf(out, "return wind$init%d(p); }\n", id);
        if (cg_program->threads)
            fprintf(out, "static void *wind$clone%d(const void *p) { return memcpy(wind$new%d(), p, sizeof(%s)); }\n",
                    id, id, s->c_name);
    }
    for (int id = WT_C_RESOURCE_BASE; ; ++id) {
        const WindCResource *resource = hosted_resource_type(cg_types, (TypeId)id);
        if (!resource) break;
        if (cg_program->threads)
            fprintf(out, "static __attribute__((unused)) void wind$drop%d(void *slot) {\n"
                         "    volatile WindFfiHandle *h = slot; if (!h->id) return;\n"
                         "    wind_ffi_claim_for_drop(*h, %d);\n"
                         "    void *ptr = wind_ffi_take(*h, %d, \"drop\");\n"
                         "    WIND_NATIVE_VOID(0, (void)%s(ptr)); wind_ffi_retire(*h); h->id = 0;\n}\n"
                         "static __attribute__((unused)) void wind$return_drop%d(void *slot) { if (wind_unwinding()) wind$drop%d(slot); }\n"
                         "static __attribute__((unused)) void wind$drop_id%d(uint64_t id) { WindFfiHandle h = {id}; wind$drop%d(&h); }\n",
                    id, id, id, wind_c_resource_close(resource), id, id, id, id);
    }
    if (!cg_program->threads) return;
    for (size_t i = 0; i < cg_program->type_table.count; ++i)
        if (cg_program->type_table.shapes[i].kind == WIND_TYPE_LIST)
            fprintf(out, "static void wind$list_edges%zu(WindSnapshot *, void *);\n", i);
    if (cg_program->nstructures) fputs("static __attribute__((unused)) void *wind$object_edge(WindSnapshot *map, const void *p) {\n"
          "    if (!p) return NULL;\n"
          "    const struct wind$dispatch *d = ((const struct wind$object *)p)->dispatch;\n"
          "    return wind_snapshot_edge(map, p, d->clone, d->edges);\n}\n"
          "static __attribute__((unused)) void *wind$snapshot(const void *p) {\n"
          "    if (!p) return NULL;\n"
          "    const struct wind$dispatch *d = ((const struct wind$object *)p)->dispatch;\n"
          "    return wind_snapshot(p, d->clone, d->edges);\n}\n", out);
    for (size_t i = 0; i < cg_program->type_table.count; ++i) {
        const WindTypeShape *shape = &cg_program->type_table.shapes[i];
        if (shape->kind != WIND_TYPE_LIST) continue;
        TypeId type = shape->element;
        const WindTypeShape *element = wind_type_shape(&cg_program->type_table, type);
        fprintf(out, "static __attribute__((unused)) void wind$list_edges%zu(WindSnapshot *map, void *p) {\n"
                     "    _wl *list = p; (void)map; (void)list;\n", i);
        if (reference(type))
            fputs("    for (int j = 0; j < list->len; ++j) _wl_set_ref(list, j, wind$object_edge(map, _wl_get_ref(list, j)));\n", out);
        else if (hosted_structure(cg_types, type))
            fprintf(out, "    for (int j = 0; j < list->len; ++j) wind$edges%d(map, _wl_at(list, j));\n", -1-(int)type);
        else if (element && element->kind == WIND_TYPE_LIST)
            fprintf(out, "    for (int j = 0; j < list->len; ++j) _wl_set_list(list, j, wind_snapshot_edge(map, _wl_get_list(list, j), wind_clone_list, wind$list_edges%d));\n",
                    -1-(int)type);
        fputs("}\n", out);
    }
    for (int i = 0; i < cg_program->nstructures; i++) {
        const WindStruct *s = &cg_program->structures[i];
        if (s->kind == WIND_NOMINAL_INTERFACE) continue;
        fprintf(out, "static __attribute__((unused)) void wind$edges%d(WindSnapshot *map, void *p) {\n"
                     "    %s *obj = p; (void)map; (void)obj;\n", -1 - (int)s->id, s->c_name);
        const WindStruct *base = wind_nominal_by_id(cg_program, s->base);
        if (base) fprintf(out, "    wind$edges%d(map, &obj->wind$base);\n", -1 - (int)base->id);
        for (int j = 0; j < s->nfields; j++) {
            if (s->fields[j].type.ownership == WIND_FROZEN) continue;
            TypeId t = s->fields[j].resolved;
            if (reference(t))
                fprintf(out, "    obj->wind$field%d = wind$object_edge(map, obj->wind$field%d);\n", j, j);
            else if (hosted_structure(cg_types, t))
                fprintf(out, "    wind$edges%d(map, &obj->wind$field%d);\n", -1 - (int)t, j);
            else {
                const WindTypeShape *shape = wind_type_shape(&cg_program->type_table, t);
                if (shape && shape->kind == WIND_TYPE_LIST)
                    fprintf(out, "    obj->wind$field%d = wind_snapshot_edge(map, obj->wind$field%d, wind_clone_list, wind$list_edges%d);\n", j, j, -1-(int)t);
                if (shape && shape->kind == WIND_TYPE_DICT)
                    fprintf(out, "    obj->wind$field%d = wind_snapshot_edge(map, obj->wind$field%d, wind_clone_dict, NULL);\n", j, j);
            }
        }
        fputs("}\n", out);
    }
}

static void enter_main(FILE *out, const Block *body) {
    if (cg_program->threads) fputs("    wind_threads_init();\n"
                                   "    WIND_CLEANUP(wind$resource_channels, wind_resource_shutdown, NULL);\n", out);
    if (cg_memcheck.level) {
        fprintf(out, "    wind_mc_init(%d, %d, ", cg_memcheck.json, cg_memcheck.strict);
        emit_mc_string(out, cg_memcheck.output);
        fputs(");\n", out);
    }
    g_in_main = 1;
    g_volatile = hosted_analysis_has_try(cg_analysis, body);
    if (!g_gc_strings) return;
    emit_gc_slot(out, "_wt_msg", "wind_cstr_trace_slots", 1);
    for (int i = 0; i < cg_program->nglobals; i++) {
        const Stmt *global = cg_program->globals[i];
        VType type = global->as.decl.view;
        char name[32];
        snprintf(name, sizeof name, "wind$global%u", global->symbol);
        if (type.ck == CK_SCALAR && type.elem == WT_STR)
            emit_gc_root(out, name, 1);
        else if (type.ck == CK_SCALAR && type.elem == WT_JSON)
            emit_gc_json_root(out, name, 1);
        else
            emit_gc_collection_root(out, name, type, 1);
    }
}

static const char *defer_type(const WindDeferSlot *slot) {
    if (cg_func && slot->symbol == cg_func->as.func.self_symbol && !cg_func->as.func.object_receiver) {
        static char receiver_type[256];
        snprintf(receiver_type, sizeof receiver_type, "volatile %s *", ctype(cg_func->as.func.owner_type));
        return receiver_type;
    }
    if (slot->view.ck == CK_LIST) return "_wl *";
    if (slot->view.ck == CK_DICT) return "_wd *";
    return ctype(slot->view.elem != WT_UNKNOWN ? slot->view.elem : slot->type);
}

static void defer_name(char *name, size_t size, const WindDeferSlot *slot) {
    if (cg_func && slot->symbol == cg_func->as.func.self_symbol) snprintf(name, size, "wind$self");
    else snprintf(name, size, "wind$local%u", slot->symbol);
}

static void defer_trace(FILE *out, const WindDeferSlot *slot, size_t index) {
    if (slot->extended && slot->repeated) fprintf(out, "    visit(ctx, (const void *)env[%zu]);\n", index);
    if (cg_func && slot->symbol == cg_func->as.func.self_symbol && !cg_func->as.func.object_receiver) {
        fprintf(out, "    wind$trace%d(*(%s const volatile *)env[%zu], 1, visit, ctx);\n",
                -1 - (int)cg_func->as.func.owner_type, defer_type(slot), index);
        return;
    }
    VType v = slot->view;
    if (v.elem == WT_UNKNOWN) v = hosted_type_view(cg_types, slot->type);
    else if (v.ck == CK_SCALAR) v = hosted_type_view(cg_types, v.elem);
    const char *trace = v.ck == CK_LIST ? "_wl_trace_slots" : v.ck == CK_DICT ? "_wd_trace_slots" :
        v.elem == WT_STR ? "wind_str_trace_slots" : v.elem == WT_JSON ? "_wj_trace_slots" :
        (reference(v.elem) || wind_is_shared(&cg_program->type_table, v.elem)) ? "wind_ref_trace_slots" : NULL;
    if (trace) fprintf(out, "    %s(env[%zu], %" PRIu64 ", visit, ctx);\n", trace, index, slot->count ? slot->count : 1);
    else if (v.ck == CK_SCALAR && hosted_structure(cg_types, v.elem))
        fprintf(out, "    wind$trace%d(env[%zu], 1, visit, ctx);\n", -1 - (int)v.elem, index);
}

static void emit_main_helpers(FILE *out, const Block *body) {
    cg_defer.owner = 0;
    g_volatile = hosted_analysis_has_try(cg_analysis, body);
    plan_body(body, NULL);
    wind_emit_defer_helpers(out, &cg_defer);
}

static void emit_global_init(FILE *out, const Stmt *s, VType type) {
    cg_at(s);
    if (!s->as.decl.init) return;
    unsigned mc = cg_memcheck.level == 3 ? emit_mc_site(out, s, 1) : 0;
    char name[32];
    snprintf(name, sizeof name, "wind$global%u", s->symbol);
    if (type.ck == CK_LIST) {
        const Expr *init = s->as.decl.init;
        while (init->kind == EX_GROUP) init = init->as.group.inner;
        if (init->kind != EX_LIST) {
            fprintf(out, "    %s = ", name);
            emit_full_expr(out, init);
            fputs(";\n", out);
        } else {
            fprintf(out, "    %s = ", name);
            emit_new_list(out, type.elem);
            fputs(";\n", out);
            emit_list_items(out, s, name, type.elem, 1);
        }
    } else if (type.ck == CK_DICT) {
        const Expr *init = s->as.decl.init;
        while (init->kind == EX_GROUP) init = init->as.group.inner;
        if (init->kind != EX_DICT) {
            fprintf(out, "    %s = ", name);
            emit_full_expr(out, init);
            fputs(";\n", out);
        } else {
            fprintf(out, "    %s = _wd_new(%d, %d);\n", name, type.key == WT_STR, type.elem == WT_STR);
            emit_dict_items(out, s, name, type.key, type.elem, 1);
        }
    } else if (s->as.decl.init) {
        fprintf(out, "    %s = ", name);
        emit_full_expr(out, s->as.decl.init);
        fputs(";\n", out);
    } else return;
    emit_gc_checkpoint(out, 1);
    if (mc) fprintf(out, "wind_mc_site_leave(&wind$site_guard%u);\n", mc);
}

static int emit_program(const Program *p, FILE *out, WindDiagnostics *diags, int gc_strings) {
    cg_diags = diags;
    cg_program = p;
    cg_stmt = cg_func = NULL;
    cg_source = NULL;
    cg_interp_range = (WindRange){0};
    cg_has_callbacks = cg_has_retained = 0;
    for (int i = 0; i < p->nnative; i++) {
        if (wind_c_has_callbacks(p->native_imports[i].api)) cg_has_callbacks = 1;
        if (p->native_imports[i].api->subscriptions) cg_has_retained = 1;
    }
    unsigned previous = diags->count;
    g_rep_id = 0;
    g_gc_strings = gc_strings;
    g_in_main = g_gc_id = g_volatile = 0;

    if (setjmp(cg_jb)) return 0;

    wind_emit_output_notice(out);
    fputs("#include <stdio.h>\n#include <stdlib.h>\n#include <string.h>\n#include <stdarg.h>\n#include <stdint.h>\n#include <time.h>\n#include <math.h>\n\n", out);
    fputs("#include \"hosted_control.h\"\n", out);
    if (cg_memcheck.level) fputs("#include \"memcheck.h\"\n", out);
    fputs("#include \"hosted_alloc.h\"\n", out);
    wind_emit_signed32(out, "int32_t", "uint32_t");
    fputs("#include <limits.h>\n"
          "_Static_assert(INT_MIN == INT32_MIN && INT_MAX == INT32_MAX, \"Wind requires 32-bit int\");\n", out);
    wind_emit_checked_int(out, 1);
    wind_emit_range_bound(out, 1);
    fputs("static inline char *_wind_bool_text(int value) { return value ? \"true\" : \"false\"; }\n", out);
    for (int i = 0; i < p->nnative; i++)
        wind_c_emit_header(out, p->native_imports[i].api, i);

    if (g_gc_strings)
        fputs("#include \"strings_gc.h\"\n", out);
    else
        fputs("#include <gc.h>\n", out);

    fputs("#include \"hosted.h\"\n#include \"collections_gc.h\"\n", out);

    fputs("#include \"hosted_json.h\"\n", out);
    fputs("#include \"hosted_stdlib.h\"\n", out);

    if (p->threads) fputs("#include \"hosted_thread.h\"\n", out);
    fputs("#include \"hosted_http.h\"\n", out);
    wind_emit_struct_layouts(out, p, ctype, g_gc_strings, 1);
    wind_emit_struct_list_ops(out, p, g_gc_strings);

    fputs("__attribute__((unused)) static char *_wind_copy_cstr(const char *value, const char *name) {\n"
          "    if (!value) { fprintf(stderr, \"Wind: C function '%s' returned NULL\\n\", name); exit(EXIT_FAILURE); }\n"
          "    return wstr_dup(value);\n"
          "}\n\n", out);
    if (p->nnative)
        fputs("__attribute__((unused)) static int _wind_buffer_length(size_t n) {\n"
              "    if (n > INT_MAX) { fputs(\"Wind: C buffer length exceeds INT_MAX\\n\", stderr); exit(EXIT_FAILURE); }\n"
              "    return (int)n;\n}\n"
              "__attribute__((unused)) static unsigned int _wind_buffer_uint_length(size_t n) {\n"
              "    if (n > UINT_MAX) { fputs(\"Wind: C buffer length exceeds UINT_MAX\\n\", stderr); exit(EXIT_FAILURE); }\n"
              "    return (unsigned int)n;\n}\n"
              "__attribute__((unused)) static size_t _wind_shared_length(size_t a, size_t b) {\n"
              "    if (a != b) { fputs(\"Wind: C buffers sharing a length must have equal lengths\\n\", stderr); exit(EXIT_FAILURE); }\n"
              "    return a;\n}\n\n", out);

    HostedProgramEmitter emitter = {g_gc_strings, cg_memcheck.level, emit_func_signature, emit_callbacks, emit_objects,
                                    ctype, emit_func, emit_main_helpers, enter_main, emit_global_init, emit_stmt_at_checkpoint};
    if (!wind_emit_hosted_program(out, p, &emitter)) cg_fail("missing analyzed global array size");
    return diags->count == previous;
}

int wind_codegen(const Program *p, const HostedAnalysis *analysis, FILE *out, WindDiagnostics *diags, int gc_strings,
                 WindMemcheckOptions memcheck) {
    cg_memcheck = memcheck;
    mc_site_id = 0;
    cg_defer = (WindDeferEmitter){.hosted = 1, .wgc = gc_strings, .body = emit_block_body,
        .type = defer_type, .name = defer_name, .trace = defer_trace};
    cg_analysis = analysis;
    cg_types = hosted_analysis_types(analysis);
    int ok = emit_program(p, out, diags, gc_strings);
    finish_body();
    cg_analysis = NULL;
    cg_types = NULL;
    return ok;
}
