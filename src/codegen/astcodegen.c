// SPDX-License-Identifier: GPL-3.0-only

#include <setjmp.h>
#include <inttypes.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "codegen/astcodegen.h"
#include "codegen/hostedffi.h"
#include "codegen/hostedflow.h"
#include "codegen/hostedprogram.h"
#include "codegen/hostedexpr.h"
#include "common/fixedint.h"
#include "sema/hostedcheck.h"

static jmp_buf  cg_jb;
static WindDiagnostics *cg_diags;
static const Stmt *cg_stmt, *cg_func;
static const WindSource *cg_source;
static const Program *cg_program;
static const HostedAnalysis *cg_analysis;
static HostedNames *cg_names;
static HostedTypes *cg_types;
static WindRange cg_interp_range;
static int cg_has_callbacks;
static int cg_has_retained;

static int      g_rep_id;
static int      g_gc_strings, g_in_main, g_gc_id, g_volatile;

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

static void add_local(const char *name, VType type) {
    if (!hosted_names_add_local(cg_names, name, type)) cg_fail("too many variables");
}

static WType wt_base(TokenKind t) {
    return hosted_base_type(t);
}
static WType c_value_type(TokenKind kind, const WindCRecord *record, const WindCResource *resource) {
    HostedTypeQuery q = cg_type_query();
    WType type = hosted_c_value_type(&q, kind, record, resource);
    if (type == WT_ERROR) longjmp(cg_jb, 1);
    return type;
}

static int fixed(WType type) {
    return hosted_is_fixed(type);
}

static const WindCRecord *record_of(WType type) {
    return hosted_record_type(cg_types, type);
}

static VType coll_vtype(const Expr *coll) {
    HostedTypeQuery q = cg_type_query();
    VType value = hosted_collection_type(&q, coll);
    if (value.elem == WT_ERROR) longjmp(cg_jb, 1);
    return value;
}

static const char *ctype(WType t) {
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
        case WT_VOID: return "void";
        default: cg_fail("unknown type in codegen"); return "?";
    }
}
static const char *list_suffix(WType t) {
    switch (t) {
        case WT_INT: case WT_BOOL: return "int";
        case WT_FRAC: return "frac";
        case WT_STR:  return "str";
        default: cg_fail("list: unsupported element type"); return "?";
    }
}

static WType infer(const Expr *e);
static WType infer_as(const Expr *e, WType expected);
static void emit_expr_as(FILE *o, const Expr *e, WType expected);

static int is_record_field(const Expr *e, WType *type) {
    HostedTypeQuery q = cg_type_query();
    int field = hosted_record_field(&q, e, type);
    if (field < 0) longjmp(cg_jb, 1);
    return field;
}

static HostedLiteral integer_literal(const Expr *expr, WType expected) {
    HostedTypeQuery q = cg_type_query();
    HostedLiteral literal = hosted_integer_literal(&q, expr, expected);
    if (literal.kind == HOSTED_LITERAL_ERROR) longjmp(cg_jb, 1);
    return literal;
}

static int64_t array_size(const Expr *e) {
    const int64_t *size = hosted_analysis_array_size(cg_analysis, e);
    if (!size) cg_fail("missing analyzed array size");
    return *size;
}

static HostedBinaryType binary_type(const Expr *e) {
    const HostedBinaryType *type = hosted_analysis_binary(cg_analysis, e);
    if (!type) cg_fail("missing analyzed binary operator");
    return *type;
}

static WType infer_as(const Expr *e, WType expected) {
    HostedTypeQuery q = cg_type_query();
    WType type = hosted_expr_type(&q, e, expected);
    if (type == WT_ERROR) longjmp(cg_jb, 1);
    return type;
}

static WType infer(const Expr *e) {
    return infer_as(e, WT_UNKNOWN);
}

static void emit_expr(FILE *o, const Expr *e);

static void emit_collection_value(FILE *o, WType type, const Expr *e) {
    if (type == WT_BOOL) fputs("((", o);
    emit_expr_as(o, e, type);
    if (type == WT_BOOL) fputs(") != 0)", o);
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

static void emit_dict_pack(FILE *o, WType t, const Expr *e, int dup_str) {
    if (t == WT_STR) {
        fputs(dup_str ? "(uint64_t)(uintptr_t)wstr_dup(" : "(uint64_t)(uintptr_t)(", o);
    } else if (t == WT_FRAC) {
        fputs("_wd_packf(", o);
    } else {
        fputs("(uint64_t)(", o);
    }
    emit_collection_value(o, t, e);
    fputc(')', o);
}

static void emit_unpack_open(FILE *o, WType t) {
    if (t == WT_STR)       fputs("(char*)(uintptr_t)(", o);
    else if (t == WT_FRAC) fputs("_wd_unpackf(", o);
    else                   fputs("(int)(", o);
}

static void emit_var_ref(FILE *o, const Expr *e, int read) {
    const char *name = e->kind == EX_TYPED ? e->as.typed.name : e->as.ident;
    VType t = coll_vtype(e);
    if (t.elem == WT_UNKNOWN) cg_fail("variable '%s' is not declared", name);
    if (g_gc_strings && read && (t.ck == CK_LIST || t.ck == CK_DICT ||
                                (t.ck == CK_SCALAR && (t.elem == WT_STR || t.elem == WT_JSON))))
        fprintf(o, "WIND_STR_KEEP(%s)", name);
    else fputs(name, o);
}

static HostedFfiEmitter ffi_emitter(void) {
    return (HostedFfiEmitter){cg_program, emit_expr, c_value_type, ctype};
}

static const HostedOperandEmitter operands = {emit_expr_as, ctype};

static void emit_expr(FILE *o, const Expr *e) {
    emit_expr_as(o, e, WT_UNKNOWN);
}

static void emit_expr_as(FILE *o, const Expr *e, WType expected) {
    HostedLiteral literal = integer_literal(e, expected);
    if (literal.kind == HOSTED_LITERAL_FIXED) {
        fprintf(o, "((%s)(%" PRId64 "LL))", ctype(expected), literal.value);
        return;
    }
    if (literal.kind == HOSTED_LITERAL_INT) {
        fprintf(o, "((int)%" PRId64 "LL)", literal.value);
        return;
    }
    switch (e->kind) {
        case EX_FRAC:  fprintf(o, "%a", e->as.fval); break;
        case EX_STR:   emit_c_string(o, e->as.sval); break;
        case EX_INTERP: {
            int n = e->as.interp.n;
            WindRange outer = cg_interp_range;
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
                    fputs("_wind_bool_text(", o); emit_expr(o, e->as.interp.exprs[i]); fputc(')', o);
                } else if (pt == WT_INT) {
                    fputs("(int)(", o); emit_expr(o, e->as.interp.exprs[i]); fputc(')', o);
                } else if (fixed(pt)) {
                    fprintf(o, "(%s long long)(", pt == WT_I32 ? "signed" : "unsigned");
                    emit_expr(o, e->as.interp.exprs[i]); fputc(')', o);
                } else {
                    emit_expr(o, e->as.interp.exprs[i]);
                }
            }
            fputc(')', o);
            cg_interp_range = outer;
            break;
        }
        case EX_IDENT:
        case EX_TYPED:
            emit_var_ref(o, e, 1);
            break;
        case EX_GROUP: fputc('(', o); emit_expr_as(o, e->as.group.inner, expected); fputc(')', o); break;
        case EX_UNARY: {
            const WType *type = hosted_analysis_unary(cg_analysis, e);
            if (!type) cg_fail("missing analyzed unary operator");
            wind_emit_hosted_unary(o, &operands, e->as.unary.e, *type);
            break;
        }
        case EX_BINARY:
            wind_emit_hosted_binary(o, &operands, e, binary_type(e));
            break;
        case EX_CALL: {
            const HostedConversion *conversion = hosted_analysis_conversion(cg_analysis, e);
            if (conversion) {
                if (!wind_emit_hosted_conversion(o, &operands, e, conversion)) cg_fail("invalid analyzed conversion");
                break;
            }
            const Expr *c = e->as.call.callee;
            if (c->kind == EX_DOT) {
                const HostedBindingCall *binding = hosted_analysis_binding(cg_analysis, e);
                if (binding) {
                    HostedFfiEmitter ffi = ffi_emitter();
                    if (!wind_emit_hosted_c_call(o, &ffi, e, binding)) cg_fail("missing analyzed C subscription");
                    break;
                }
                const Expr *obj = c->as.dot.obj;
                const char *m = c->as.dot.field;
            if (obj->kind == EX_IDENT && !strcmp(obj->as.ident, "time")) {
                if (!strcmp(m, "now"))   { fputs("_wtime_now()", o); break; }
                if (!strcmp(m, "clock")) { fputs("_wtime_clock()", o); break; }
                if (!strcmp(m, "sleep")) {
                    fputs("_wtime_sleep((double)(", o); emit_expr(o, e->as.call.args[0]); fputs("))", o); break;
                }
                cg_fail("module time has no method .%s", m);
            }
            if (obj->kind == EX_IDENT && !strcmp(obj->as.ident, "file")) {
                if (!strcmp(m, "read"))   { fputs("_wf_read(", o); emit_expr(o, e->as.call.args[0]); fputc(')', o); break; }
                if (!strcmp(m, "exists")) { fputs("_wf_exists(", o); emit_expr(o, e->as.call.args[0]); fputc(')', o); break; }
                if (!strcmp(m, "write"))  { fputs("_wf_write(", o); emit_expr(o, e->as.call.args[0]); fputs(", ", o); emit_expr(o, e->as.call.args[1]); fputc(')', o); break; }
                if (!strcmp(m, "append")) { fputs("_wf_append(", o); emit_expr(o, e->as.call.args[0]); fputs(", ", o); emit_expr(o, e->as.call.args[1]); fputc(')', o); break; }
                cg_fail("module file has no method .%s", m);
            }
            if (obj->kind == EX_IDENT && !strcmp(obj->as.ident, "json")) {
                if ((!strcmp(m, "parse") || !strcmp(m, "decode")) && e->as.call.nargs == 1) {
                    fputs("_wj_parse(", o); emit_expr(o, e->as.call.args[0]); fputc(')', o); break;
                }
                if (!strcmp(m, "encode") && e->as.call.nargs == 1) {
                    const Expr *a = e->as.call.args[0];
                    if (infer(a) == WT_JSON) { fputs("_wj_encode(", o); emit_expr(o, a); fputc(')', o); break; }
                    VType av = coll_vtype(a);
                    if (av.ck == CK_DICT) {
                        fprintf(o, "_wj_enc_dict_%s(", list_suffix(av.elem));
                        emit_expr(o, a); fputc(')', o); break;
                    }
                    if (av.ck == CK_LIST) {
                        fprintf(o, "_wj_enc_list_%s(", list_suffix(av.elem));
                        emit_expr(o, a); fputc(')', o); break;
                    }
                    cg_fail("json.encode expects a json value, dict[str,_] or list");
                }
                cg_fail("module json has no method .%s", m);
            }
            if (obj->kind == EX_IDENT && !strcmp(obj->as.ident, "http")) {
                if (!strcmp(m, "get") && e->as.call.nargs == 1) {
                    fputs("_wh_get(", o); emit_expr(o, e->as.call.args[0]); fputc(')', o); break;
                }
                if (!strcmp(m, "post") && e->as.call.nargs == 2) {
                    fputs("_wh_post(", o); emit_expr(o, e->as.call.args[0]); fputs(", ", o); emit_expr(o, e->as.call.args[1]); fputc(')', o); break;
                }
                cg_fail("module http: bad call .%s (use http.get(url) / http.post(url,body); http.serve is a block)", m);
            }
            if (infer(obj) == WT_JSON) {
                if (!strcmp(m, "str"))  { fputs("_wj_str(",  o); emit_expr(o, obj); fputc(')', o); break; }
                if (!strcmp(m, "int"))  { fputs("_wj_int(",  o); emit_expr(o, obj); fputc(')', o); break; }
                if (!strcmp(m, "frac")) { fputs("_wj_frac(", o); emit_expr(o, obj); fputc(')', o); break; }
                if (!strcmp(m, "bool")) { fputs("_wj_bool(", o); emit_expr(o, obj); fputc(')', o); break; }
                if (!strcmp(m, "len"))  { fputs("_wj_len(",  o); emit_expr(o, obj); fputc(')', o); break; }
                if (!strcmp(m, "type")) { fputs("_wj_type(", o); emit_expr(o, obj); fputc(')', o); break; }
                if (!strcmp(m, "get")) { fputs("_wj_get(", o); emit_expr(o, obj); fputs(", ", o); emit_expr(o, e->as.call.args[0]); fputc(')', o); break; }
                if (!strcmp(m, "at"))  { fputs("_wj_at(",  o); emit_expr(o, obj); fputs(", ", o); emit_expr(o, e->as.call.args[0]); fputc(')', o); break; }
                if (!strcmp(m, "has")) { fputs("_wj_has(", o); emit_expr(o, obj); fputs(", ", o); emit_expr(o, e->as.call.args[0]); fputc(')', o); break; }
                cg_fail("json value has no method .%s", m);
            }

                VType ov = coll_vtype(obj);
                if (ov.ck == CK_LIST) {
                    if (!strcmp(m, "add")) {
                        const Expr *item = e->as.call.args[0];
                        fprintf(o, "_wl_push_%s(", list_suffix(ov.elem));
                        emit_expr(o, obj); fputs(", ", o);
                        emit_collection_value(o, ov.elem, item); fputc(')', o);
                    } else if (!strcmp(m, "pop")) {
                        fputs("_wl_pop(", o); emit_expr(o, obj); fputc(')', o);
                    } else if (!strcmp(m, "len")) {
                        fputs("_wl_len(", o); emit_expr(o, obj); fputc(')', o);
                    } else cg_fail("unknown list method .%s", m);
                } else if (ov.ck == CK_DICT) {
                    if (!strcmp(m, "has")) {
                        fputs("_wd_has(", o); emit_expr(o, obj); fputs(", ", o);
                        emit_dict_pack(o, ov.key, e->as.call.args[0], 0); fputc(')', o);
                    } else if (!strcmp(m, "len")) {
                        fputs("_wd_len(", o); emit_expr(o, obj); fputc(')', o);
                    } else cg_fail("unknown dict method .%s", m);
                } else cg_fail("method .%s is only supported on lists/dicts", m);
                break;
            }
            if (c->kind != EX_IDENT)
                cg_fail("call supported only by function name or list method");
            const char *fn = c->as.ident;
            if (!strcmp(fn, "len") && e->as.call.nargs == 1) {
                VType collection = coll_vtype(e->as.call.args[0]);
                if (collection.ck == CK_DICT)
                    fputs("_wd_len(", o);
                else if (collection.ck == CK_LIST)
                    fputs("_wl_len(", o);
                else
                    fputs("(int)strlen(", o);
                emit_expr(o, e->as.call.args[0]); fputc(')', o);
                break;
            }
            const Stmt *func = hosted_analysis_function(cg_analysis, e);
            WType user_ret = func ? wt_base(func->as.func.ret) : WT_UNKNOWN;
            int keep = g_gc_strings && user_ret == WT_STR;
            if (keep) fputs("WIND_STR_KEEP(", o);
            if (func) fprintf(o, "_wind$function%d(", hosted_names_function_index(cg_names, func));
            else fprintf(o, "%s(", fn);
            for (int i = 0; i < e->as.call.nargs; i++) {
                if (i) fputs(", ", o);
                const Expr *arg = e->as.call.args[i];
                WType expected_arg = func ? wt_base(func->as.func.params[i].type) : WT_UNKNOWN;
                if (expected_arg == WT_BOOL) fputs("((", o);
                emit_expr_as(o, arg, expected_arg);
                if (expected_arg == WT_BOOL) fputs(") != 0)", o);
            }
            fputc(')', o);
            if (keep) fputc(')', o);
            break;
        }
        case EX_INDEX: {
            VType cv = coll_vtype(e->as.index.coll);
            if (cv.ck == CK_SCALAR && cv.elem != WT_STR)
                cg_fail("indexing requires a string, array, list or dictionary");
            int keep = g_gc_strings && cv.elem == WT_STR;
            if (keep) fputs("WIND_STR_KEEP(", o);
            if (g_gc_strings && cv.ck == CK_SCALAR) {
                fputs("wind_str_at(", o);
                emit_expr(o, e->as.index.coll); fputs(", ", o);
                emit_expr(o, e->as.index.idx); fputc(')', o);
            } else if (cv.ck == CK_LIST) {
                fprintf(o, "_wl_get_%s(", list_suffix(cv.elem));
                emit_expr(o, e->as.index.coll); fputs(", ", o);
                emit_expr(o, e->as.index.idx); fputc(')', o);
                } else if (cv.ck == CK_DICT) {
                                emit_unpack_open(o, cv.elem);
                                fputs("_wd_get(", o);
                                emit_expr(o, e->as.index.coll); fputs(", ", o);
                                emit_dict_pack(o, cv.key, e->as.index.idx, 0);
                                fputs("))", o);
                } else if (cv.ck == CK_SCALAR && cv.elem == WT_STR) {
                                fputs("wstr_at(", o);
                                emit_expr(o, e->as.index.coll); fputs(", ", o);
                                emit_expr(o, e->as.index.idx); fputc(')', o);
                            } else {
                emit_expr(o, e->as.index.coll);
                fputc('[', o); emit_expr(o, e->as.index.idx); fputc(']', o);
            }
            if (keep) fputc(')', o);
            break;
        }
        case EX_DOT: {
            WType prefix = hosted_names_fixed_prefix(cg_names, e);
            if (fixed(prefix)) {
                (void)coll_vtype(e);
                Expr ref = {.kind = EX_IDENT, .as.ident = e->as.dot.field};
                emit_var_ref(o, &ref, 1);
                break;
            }
            WType field;
            if (is_record_field(e, &field)) {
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

static void emit_block(FILE *o, const Block *b, int ind);
static void emit_block_body(FILE *o, const Block *b, int ind);
static void emit_stmt(FILE *o, const Stmt *s, int ind);
static void emit_flow_body(FILE *o, const Block *b, int ind, const char *var) {
    HostedScope scope = hosted_names_enter(cg_names);
    if (var) add_local(var, vt_scalar(WT_INT));
    emit_block_body(o, b, ind);
    hosted_names_leave(cg_names, scope);
}
static void indent(FILE *o, int n) { for (int i = 0; i < n; i++) fputs("    ", o); }

static int needs_temps_as(const Expr *e, WType expected) {
    switch (e->kind) {
        case EX_INTERP: case EX_CALL: return 1;
        case EX_IDENT: case EX_TYPED: {
            VType type = coll_vtype(e);
            return type.ck == CK_LIST || type.ck == CK_DICT ||
                   (type.ck == CK_SCALAR && (type.elem == WT_STR || type.elem == WT_JSON));
        }
        case EX_INDEX:
            return coll_vtype(e->as.index.coll).elem == WT_STR ||
                   needs_temps_as(e->as.index.coll, WT_UNKNOWN) || needs_temps_as(e->as.index.idx, WT_UNKNOWN);
        case EX_DOT: return needs_temps_as(e->as.dot.obj, WT_UNKNOWN);
        case EX_GROUP: return needs_temps_as(e->as.group.inner, expected);
        case EX_UNARY: return needs_temps_as(e->as.unary.e, expected);
        case EX_BINARY: {
            HostedBinaryType resolved = binary_type(e);
            return (e->as.binary.op == TK_PLUS && resolved.type == WT_STR) ||
                   needs_temps_as(e->as.binary.l, resolved.left) ||
                   needs_temps_as(e->as.binary.r, resolved.right);
        }
        default: return 0;
    }
}

static int needs_temps(const Expr *e) {
    return needs_temps_as(e, WT_UNKNOWN);
}

static void emit_full_expr_as(FILE *o, const Expr *e, WType expected) {
    int protect = g_gc_strings && needs_temps_as(e, expected);
    if (protect) fputs("WIND_STR_EXPR(", o);
    emit_expr_as(o, e, expected);
    if (protect) fputc(')', o);
}

static void emit_full_expr(FILE *o, const Expr *e) {
    emit_full_expr_as(o, e, WT_UNKNOWN);
}

static void emit_store_value(FILE *o, const Expr *e, WType type) {
    int checked_frac = type == WT_INT && infer(e) == WT_FRAC;
    if (type == WT_BOOL) fputs("((", o);
    else if (checked_frac) fputs("wfrac_to_int(", o);
    emit_full_expr_as(o, e, type);
    if (type == WT_BOOL) fputs(") != 0)", o);
    else if (checked_frac) fputc(')', o);
}

static void emit_gc_root(FILE *o, const char *name, int ind) {
    indent(o, ind);
    fprintf(o, "WIND_STR_ROOT(%s, %d);\n", name, g_gc_id++);
}

static void emit_gc_json_root(FILE *o, const char *name, int ind) {
    indent(o, ind);
    fprintf(o, "WIND_ROOT(&%s, %d, 1, _wj_trace_slots);\n", name, g_gc_id++);
}

static void emit_gc_collection_root(FILE *o, const char *name, VType type, int ind) {
    if (!g_gc_strings) return;
    if (type.ck == CK_LIST || type.ck == CK_DICT) {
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

static void emit_list_items(FILE *o, const Stmt *s, const char *name, WType el, int ind) {
    if (fixed(el)) cg_fail("fixed-width list elements are not supported");
    const Expr *lst = s->as.decl.init;
    if (!lst) return;
    while (lst->kind == EX_GROUP) lst = lst->as.group.inner;
    if (lst->kind != EX_LIST) cg_fail("list '%s' initializer expects a [..] literal", s->as.decl.name);
    for (int i = 0; i < lst->as.list.n; i++) {
        const Expr *item = lst->as.list.items[i];
        indent(o, ind);
        emit_gc_expr_start(o);
        fprintf(o, "_wl_push_%s(%s, ", list_suffix(el), name);
        emit_collection_value(o, el, item);
        fputc(')', o);
        emit_gc_expr_end(o);
        fputs(";\n", o);
    }
}

static void emit_dict_items(FILE *o, const Stmt *s, const char *name, WType key, WType value, int ind) {
    if (fixed(key) || fixed(value)) cg_fail("fixed-width dictionary keys and values are not supported");
    const Expr *d = s->as.decl.init;
    if (!d) return;
    if (d->kind != EX_DICT) cg_fail("dict '%s' initializer expects a [key: value, ...] literal", s->as.decl.name);
    for (int i = 0; i < d->as.dict.n; i++) {
        indent(o, ind);
        emit_gc_expr_start(o);
        fprintf(o, "_wd_set(%s, ", name);
        emit_dict_pack(o, key, d->as.dict.keys[i], 1);
        fputs(", ", o);
        emit_dict_pack(o, value, d->as.dict.vals[i], 1);
        fputc(')', o);
        emit_gc_expr_end(o);
        fputs(";\n", o);
    }
}

static void emit_gc_checkpoint(FILE *o, int ind) {
    if (!g_gc_strings) return;
    indent(o, ind);
    fputs("WIND_CHECKPOINT();\n", o);
}

static void emit_print(FILE *o, const Expr *val, int ind) {
    WType t = infer(val);
    const char *fmt = wind_c_interp_spec(t);
    if (!fmt) cg_fail("terminal.paste: cannot determine value type");
    indent(o, ind);
    fprintf(o, "printf(\"%s\\n\", ", fmt);
    if (t == WT_BOOL) { fputs("_wind_bool_text(", o); emit_full_expr(o, val); fputc(')', o); }
    else if (t == WT_INT) { fputs("(int)(", o); emit_full_expr(o, val); fputc(')', o); }
    else if (fixed(t)) {
        fprintf(o, "(%s long long)(", t == WT_I32 ? "signed" : "unsigned");
        emit_full_expr(o, val);
        fputc(')', o);
    }
    else emit_full_expr(o, val);
    fputs(");\n", o);
}

static const char *local_qualifier(void) {
    return g_volatile ? " volatile" : "";
}

static void emit_local_decl(FILE *o, const Stmt *s, int ind) {
    const DeclType *dt = &s->as.decl.dtype;
    const HostedDeclaration *plan = hosted_analysis_declaration(cg_analysis, s);
    if (!plan) cg_fail("missing analyzed declaration");
    if (plan->member) {
        Expr owner, member;
        Stmt original;
        hosted_member_stmt(s, &owner, &member, &original);
        emit_stmt(o, &original, ind);
        return;
    }
    VType v = plan->type;
    int redeclared = plan->redeclared;
    if (v.ck == CK_ARRAY) {
        add_local(s->as.decl.name, v);
        indent(o, ind);
        fprintf(o, "%s%s %s[%" PRId64 "] = {0};\n",
                ctype(v.elem), local_qualifier(), s->as.decl.name, array_size(dt->array_size));
        emit_gc_collection_root(o, s->as.decl.name, v, ind);
        return;
    }
    if (v.ck == CK_LIST || v.ck == CK_DICT) {
        int list = v.ck == CK_LIST;
        const char *name = s->as.decl.name, *storage = name, *type = list ? "_wl" : "_wd";
        char temporary[40];
        if (s->as.decl.init && hosted_names_value(cg_names, name).elem != WT_UNKNOWN) {
            snprintf(temporary, sizeof temporary, "_wind$init%d", g_gc_id++);
            storage = temporary;
        }
        indent(o, ind);
        fprintf(o, "%s *%s %s = ", type, local_qualifier(), storage);
        if (list) fprintf(o, "_wl_new(sizeof(%s)", ctype(v.elem));
        else fprintf(o, "_wd_new(%d", v.key == WT_STR);
        fprintf(o, ", %d", v.elem == WT_STR);
        fputs(");\n", o);
        emit_gc_collection_root(o, storage, v, ind);
        if (list) emit_list_items(o, s, storage, v.elem, ind);
        else emit_dict_items(o, s, storage, v.key, v.elem, ind);
        if (storage == temporary) {
            indent(o, ind);
            fprintf(o, "%s *%s %s = %s;\n", type, local_qualifier(), name, storage);
            emit_gc_collection_root(o, name, v, ind);
            indent(o, ind); fprintf(o, "%s = NULL;\n", storage);
        }
        add_local(name, v);
        return;
    }
    WType t = v.elem;
    if (redeclared) {
        if (!s->as.decl.init) return;
        indent(o, ind);
        fprintf(o, "%s = ", s->as.decl.name);
        emit_store_value(o, s->as.decl.init, t);
        fputs(";\n", o);
        return;
    }
    int temporary = g_gc_id++;
    if (s->as.decl.init) {
        /* Инициализатор видит внешнюю переменную, а не новую. */
        indent(o, ind);
        fprintf(o, "%s _wind$init%d = ", ctype(t), temporary);
        emit_store_value(o, s->as.decl.init, t);
        fputs(";\n", o);
    }
    indent(o, ind);
    fprintf(o, "%s%s %s = ", ctype(t), local_qualifier(), s->as.decl.name);
    if (s->as.decl.init) fprintf(o, "_wind$init%d", temporary);
    else fputs(t == WT_STR ? "\"\"" : "0", o);
    fputs(";\n", o);
    add_local(s->as.decl.name, vt_scalar(t));
    if (g_gc_strings) {
        if (t == WT_STR) emit_gc_root(o, s->as.decl.name, ind);
        if (t == WT_JSON) emit_gc_json_root(o, s->as.decl.name, ind);
    }
}

static const char *assignop_c(TokenKind op) {
    switch (op) {
        case TK_ASSIGN: return "="; case TK_PLUS_EQ: return "+=";
        case TK_MINUS_EQ: return "-="; case TK_STAR_EQ: return "*=";
        case TK_SLASH_EQ: return "/="; default: cg_fail("unknown assignment operator"); return "?";
    }
}

static void emit_wgc_try(FILE *o, const Stmt *s, int ind) {
    indent(o, ind); fputs("{\n", o);
    indent(o, ind + 1); fputs("_wt_frame _wt_local __attribute__((cleanup(_wt_leave))) = _wt_enter();\n", o);
    indent(o, ind + 1); fputs("if (setjmp(_wt_jb[_wt_local.index]) == 0) {\n", o);
    emit_block(o, &s->as.tryc.body, ind + 2);
    indent(o, ind + 1); fputs("} else {\n", o);
    HostedScope catch_scope = hosted_names_enter(cg_names);
    if (s->as.tryc.catch_var) {
        const char *name = s->as.tryc.catch_var;
        add_local(name, vt_scalar(WT_STR));
        indent(o, ind + 2); fprintf(o, "char *volatile %s = (char *)_wt_msg;\n", name);
        emit_gc_root(o, name, ind + 2);
    }
    indent(o, ind + 2); fputs("_wt_msg = \"\";\n", o);
    emit_block_body(o, &s->as.tryc.catch_b, ind + 2);
    hosted_names_leave(cg_names, catch_scope);
    indent(o, ind + 1); fputs("}\n", o);
    indent(o, ind); fputs("}\n", o);
}

static void emit_stmt(FILE *o, const Stmt *s, int ind) {
    switch (s->kind) {
        case ST_VAR_DECL:
            emit_local_decl(o, s, ind);
            break;
        case ST_ASSIGN: {
            const Expr *tgt = s->as.assign.target;
            const Expr *value = s->as.assign.value;
            TokenKind op = s->as.assign.op;
            const HostedAssignment *checked = hosted_analysis_assignment(cg_analysis, cg_stmt);
            if (!checked) cg_fail("missing analyzed assignment");
            HostedAssignment plan = *checked;
            WType target = plan.type;
            if (plan.kind == HOSTED_STORE_INTEGER) {
                indent(o, ind);
                fputs("{ __auto_type _wind_dst = ", o);
                int protect = g_gc_strings && needs_temps(tgt);
                if (protect) emit_gc_expr_start(o);
                fputs("&(", o);
                emit_expr(o, tgt);
                fputc(')', o);
                if (protect) emit_gc_expr_end(o);
                fputs("; ", o);
                if (op != TK_ASSIGN) fprintf(o, "%s _wind_old = *_wind_dst; ", ctype(target));
                fprintf(o, "%s _wind_rhs = ", ctype(target));
                emit_full_expr_as(o, value, target);
                fputs("; *_wind_dst = ", o);
                if (op == TK_ASSIGN) fputs("_wind_rhs", o);
                else if (fixed(target)) {
                    wind_emit_narrow_start(o, &operands, target);
                    fprintf(o, "(uint32_t)_wind_old %s (uint32_t)_wind_rhs))",
                            wind_c_binop(op == TK_PLUS_EQ ? TK_PLUS : op == TK_MINUS_EQ ? TK_MINUS : TK_STAR));
                } else fprintf(o, "%s_wind_int('%c', _wind_old, _wind_rhs)",
                                target == WT_BOOL ? "!!" : "", *assignop_c(op));
                fputs("; }\n", o);
                break;
            }
            if (plan.kind == HOSTED_STORE_FIELD) {
                indent(o, ind);
                emit_expr(o, tgt);
                fputs(" = ", o);
                emit_full_expr(o, value);
                fputs(";\n", o);
                break;
            }
            if (plan.kind == HOSTED_STORE_INDEX) {
                VType cv = plan.collection;
                if (cv.ck == CK_LIST) {
                    indent(o, ind);
                    emit_gc_expr_start(o);
                    fprintf(o, "_wl_set_%s(", list_suffix(cv.elem));
                    emit_expr(o, tgt->as.index.coll); fputs(", ", o);
                    emit_expr(o, tgt->as.index.idx);  fputs(", ", o);
                    emit_collection_value(o, cv.elem, value); fputc(')', o);
                    emit_gc_expr_end(o); fputs(";\n", o);
                    break;
                }
                if (cv.ck == CK_DICT) {
                    indent(o, ind);
                    emit_gc_expr_start(o);
                    fputs("_wd_set(", o);
                    emit_expr(o, tgt->as.index.coll); fputs(", ", o);
                    emit_dict_pack(o, cv.key, tgt->as.index.idx, 1);
                    fputs(", ", o);
                    emit_dict_pack(o, cv.elem, value, 1);
                    fputc(')', o);
                    emit_gc_expr_end(o); fputs(";\n", o);
                    break;
                }
                indent(o, ind);
                int protect = g_gc_strings && (needs_temps(tgt) || needs_temps(value));
                if (protect) emit_gc_expr_start(o);
                emit_expr(o, tgt->as.index.coll); fputc('[', o);
                emit_expr(o, tgt->as.index.idx); fputc(']', o);
                fprintf(o, " %s ", assignop_c(op));
                emit_collection_value(o, cv.elem, value);
                if (protect) emit_gc_expr_end(o);
                fputs(";\n", o);
                break;
            }
            indent(o, ind);
            if (g_gc_strings) emit_var_ref(o, tgt, 0);
            else emit_expr(o, tgt);
            fprintf(o, " %s ", assignop_c(op));
            if (op == TK_ASSIGN && coll_vtype(tgt).ck == CK_SCALAR)
                emit_store_value(o, value, target);
            else emit_full_expr(o, value);
            fputs(";\n", o);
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
            if (g_gc_strings && g_in_main) {
                indent(o, ind); fputs("{ int _wind_status = ", o);
                if (s->as.ret.value) emit_full_expr(o, s->as.ret.value);
                else fputc('0', o);
                fputs("; _wind_iter_clear(); wind_str_destroy(); return _wind_status; }\n", o);
                break;
            }
            WType expected = cg_func ? wt_base(cg_func->as.func.ret) : WT_UNKNOWN;
            indent(o, ind); fputs("return", o);
            if (s->as.ret.value) {
                fputc(' ', o);
                if (expected == WT_BOOL) fputs("((", o);
                emit_full_expr_as(o, s->as.ret.value, expected);
                if (expected == WT_BOOL) fputs(") != 0)", o);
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
            HostedScope catch_scope = hosted_names_enter(cg_names);
            if (s->as.tryc.catch_var) {
                add_local(s->as.tryc.catch_var, vt_scalar(WT_STR));
                indent(o, ind + 2);
                fprintf(o, "char *volatile %s = (char*)_wt_msg; (void)%s;\n",
                        s->as.tryc.catch_var, s->as.tryc.catch_var);
            }
            emit_block_body(o, &s->as.tryc.catch_b, ind + 2);
            hosted_names_leave(cg_names, catch_scope);
            indent(o, ind + 1); fputs("}\n", o);
            indent(o, ind); fputs("}\n", o);
            break;
        }
        case ST_THROW:
            indent(o, ind); fputs("_wt_throw(", o);
            emit_full_expr(o, s->as.throwc.value);
            fputs(");\n", o);
            break;
        case ST_BREAK:    indent(o, ind); fputs("break;\n", o); break;
        case ST_CONTINUE: indent(o, ind); fputs("continue;\n", o); break;
        case ST_OUTPUT: {
            const Expr *t = s->as.output.target;
            int ok = t->kind == EX_DOT && t->as.dot.obj->kind == EX_IDENT
                     && !strcmp(t->as.dot.obj->as.ident, "terminal")
                     && !strcmp(t->as.dot.field, "paste");
            if (!ok) cg_fail("only terminal.paste is supported for output");
            emit_print(o, s->as.output.value, ind);
            break;
        }
        case ST_LOOP: {
            VType cv = coll_vtype(s->as.loopl.coll);
            int id = g_rep_id++;
            if (cv.ck != CK_LIST && cv.ck != CK_DICT) cg_fail("loop..in is supported over lists and dicts");
            char name[40];
            snprintf(name, sizeof name, "_wind$collection%d", id);
            indent(o, ind); fputs("{\n", o);
            indent(o, ++ind);
            fprintf(o, "%s *%s = ", cv.ck == CK_LIST ? "_wl" : "_wd", name);
            emit_full_expr(o, s->as.loopl.coll); fputs(";\n", o);
            emit_gc_collection_root(o, name, cv, ind);
            indent(o, ind);
            fprintf(o, "_wind_iteration _wind$guard%d __attribute__((cleanup(_wind_iter_leave)));\n", id);
            indent(o, ind);
            fprintf(o, "_wind_iter_enter(&_wind$guard%d, &%s->iterators);\n", id, name);
            HostedScope loop_scope = hosted_names_enter(cg_names);
            if (cv.ck == CK_LIST) {
                indent(o, ind);
                fprintf(o, "for (int _wind$index%d = 0; _wind$index%d < _wl_len(%s); _wind$index%d++) {\n", id, id, name, id);
                indent(o, ind + 1);
                fprintf(o, "%s%s %s = _wl_get_%s(%s, _wind$index%d);\n", ctype(cv.elem), local_qualifier(),
                        s->as.loopl.var, list_suffix(cv.elem), name, id);
                add_local(s->as.loopl.var, vt_scalar(cv.elem));
                if (g_gc_strings && cv.elem == WT_STR) emit_gc_root(o, s->as.loopl.var, ind + 1);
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
                fprintf(o, "%s%s %s = ", ctype(cv.key), local_qualifier(), s->as.loopl.var);
                emit_unpack_open(o, cv.key);
                fprintf(o, "_wind$entry%d->key);\n", id);
                add_local(s->as.loopl.var, vt_scalar(cv.key));
                if (g_gc_strings && cv.key == WT_STR) emit_gc_root(o, s->as.loopl.var, ind + 1);
                emit_block_body(o, &s->as.loopl.body, ind + 1);
                indent(o, ind); fputs("}\n", o);
            }
            hosted_names_leave(cg_names, loop_scope);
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
            indent(o, ind+1); fputs("char _wh_path[2048];\n", o);
            indent(o, ind+1); fputs("for(;;){\n", o);
            indent(o, ind+2); fputs("WindSocket _wh_cfd = _wh_accept(_wh_sfd, _wh_path, sizeof _wh_path);\n", o);
            indent(o, ind+2); fputs("if(_wh_cfd == WIND_INVALID_SOCKET) continue;\n", o);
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
                   (s->as.decl.init && needs_temps_as(s->as.decl.init, wt_base(s->as.decl.dtype.base)));
        case ST_ASSIGN:
            return needs_temps(s->as.assign.target) ||
                   needs_temps_as(s->as.assign.value, infer(s->as.assign.target));
        case ST_OUTPUT: return needs_temps(s->as.output.value);
        case ST_EXPR: return needs_temps(s->as.expr.expr);
        case ST_IF:
            for (int i = 0; i < s->as.iff.nclauses; i++)
                if (needs_temps(s->as.iff.clauses[i].cond)) return 1;
            return 0;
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
    int checkpoint = g_gc_strings && stmt_needs_checkpoint(s);
    emit_stmt(o, s, ind);
    if (checkpoint) emit_gc_checkpoint(o, ind);
    cg_stmt = saved_stmt;
    cg_source = saved_source;
}

static void emit_block_body(FILE *o, const Block *b, int ind) {
    for (int i = 0; i < b->n; i++) emit_stmt_at_checkpoint(o, b->items[i], ind);
}

static void emit_block(FILE *o, const Block *b, int ind) {
    HostedScope scope = hosted_names_enter(cg_names);
    emit_block_body(o, b, ind);
    hosted_names_leave(cg_names, scope);
}

static void emit_func_signature(FILE *o, const Stmt *s) {
    WType ret = wt_base(s->as.func.ret);
    fprintf(o, "static %s _wind$function%d(", ctype(ret), hosted_names_function_index(cg_names, s));
    if (s->as.func.nparams == 0) fputs("void", o);
    for (int i = 0; i < s->as.func.nparams; i++) {
        if (i) fputs(", ", o);
        fprintf(o, "%s%s %s", ctype(wt_base(s->as.func.params[i].type)), local_qualifier(),
                s->as.func.params[i].name);
    }
    fputc(')', o);
}

static void emit_func(FILE *o, const Stmt *s) {
    hosted_names_set_module(cg_names, s->as.func.hosted_module);
    cg_at(s);
    cg_func = s;
    g_volatile = hosted_analysis_has_try(cg_analysis, &s->as.func.body);
    emit_func_signature(o, s);
    fputs(" {\n", o);
    HostedScope function_scope = hosted_names_enter(cg_names);
    for (int i = 0; i < s->as.func.nparams; i++) {
        const Param *p = &s->as.func.params[i];
        WType t = wt_base(p->type);
        add_local(p->name, vt_scalar(t));
        if (g_gc_strings && t == WT_STR) emit_gc_root(o, p->name, 1);
    }
    emit_block_body(o, &s->as.func.body, 1);
    hosted_names_leave(cg_names, function_scope);
    fputs("}\n\n", o);
    g_volatile = 0;
    cg_func = NULL;
    hosted_names_set_module(cg_names, 0);
}

static void emit_callbacks(FILE *out) {
    if (!cg_has_callbacks) return;
    HostedFfiEmitter ffi = ffi_emitter();
    wind_emit_hosted_callbacks(out, &ffi, cg_has_retained);
}

static void enter_main(FILE *out, const Block *body) {
    g_in_main = 1;
    g_volatile = hosted_analysis_has_try(cg_analysis, body);
    if (!g_gc_strings) return;
    emit_gc_root(out, "_wt_msg", 1);
    int count;
    const HostedSymbol *globals = hosted_names_globals(cg_names, &count);
    for (int i = 0; i < count; i++) {
        VType type = globals[i].value;
        if (type.ck == CK_SCALAR && type.elem == WT_STR)
            emit_gc_root(out, globals[i].name, 1);
        else if (type.ck == CK_SCALAR && type.elem == WT_JSON)
            emit_gc_json_root(out, globals[i].name, 1);
        else
            emit_gc_collection_root(out, globals[i].name, type, 1);
    }
}

static void emit_global_init(FILE *out, const Stmt *s, VType type) {
    cg_at(s);
    const char *name = s->as.decl.name;
    if (type.ck == CK_LIST) {
        fprintf(out, "    %s = _wl_new(sizeof(%s), %d);\n", name, ctype(type.elem), type.elem == WT_STR);
        emit_list_items(out, s, name, type.elem, 1);
    } else if (type.ck == CK_DICT) {
        fprintf(out, "    %s = _wd_new(%d, %d);\n", name, type.key == WT_STR, type.elem == WT_STR);
        emit_dict_items(out, s, name, type.key, type.elem, 1);
    } else if (s->as.decl.init) {
        fprintf(out, "    %s = ", name);
        emit_store_value(out, s->as.decl.init, type.elem);
        fputs(";\n", out);
    } else return;
    emit_gc_checkpoint(out, 1);
}

static int emit_program(const Program *p, FILE *out, WindDiagnostics *diags, int gc_strings) {
    cg_diags = diags;
    cg_program = p;
    cg_stmt = cg_func = NULL;
    cg_source = NULL;
    cg_interp_range = (WindRange){0};
    cg_has_callbacks = cg_has_retained = 0;
    for (int i = 0; i < p->nc_imports; i++) {
        if (wind_c_has_callbacks(p->c_imports[i].binding)) cg_has_callbacks = 1;
        if (p->c_imports[i].binding->subscriptions) cg_has_retained = 1;
    }
    unsigned previous = diags->count;
    g_rep_id = 0;
    g_gc_strings = gc_strings;
    g_in_main = g_gc_id = g_volatile = 0;

    if (setjmp(cg_jb)) return 0;

    fputs("/* Includes Wind support code licensed GPL-3.0-only, without an output exception. */\n", out);
    fputs("#include <stdio.h>\n#include <stdlib.h>\n#include <string.h>\n#include <stdarg.h>\n#include <stdint.h>\n#include <time.h>\n#include <math.h>\n\n", out);
    wind_emit_signed32(out, "int32_t", "uint32_t");
    fputs("#include <limits.h>\n"
          "_Static_assert(INT_MIN == INT32_MIN && INT_MAX == INT32_MAX, \"Wind requires 32-bit int\");\n", out);
    wind_emit_checked_int(out, 1);
    fputs("static inline char *_wind_bool_text(int value) { return value ? \"true\" : \"false\"; }\n", out);
    for (int i = 0; i < p->nc_imports; i++)
        wind_c_emit_header(out, p->c_imports[i].binding, i);

    fputs("#include \"hosted_control.h\"\n", out);
    if (g_gc_strings)
        fputs("#include \"strings_gc.h\"\n", out);
    else
        fputs("#include <gc.h>\n", out);

    fputs("#include \"hosted.h\"\n#include \"collections_gc.h\"\n", out);

    fputs("#include \"hosted_json.h\"\n", out);

    fputs("#include \"hosted_http.h\"\n#ifdef _WIN32\n#include <windows.h>\n#endif\n", out);

    fputs("__attribute__((unused)) static char *_wind_copy_cstr(const char *value, const char *name) {\n"
          "    if (!value) { fprintf(stderr, \"Wind: C function '%s' returned NULL\\n\", name); exit(EXIT_FAILURE); }\n"
          "    return wstr_dup(value);\n"
          "}\n\n", out);
    if (p->nc_imports)
        fputs("__attribute__((unused)) static int _wind_buffer_length(size_t n) {\n"
              "    if (n > INT_MAX) { fputs(\"Wind: C buffer length exceeds INT_MAX\\n\", stderr); exit(EXIT_FAILURE); }\n"
              "    return (int)n;\n}\n"
              "__attribute__((unused)) static size_t _wind_shared_length(size_t a, size_t b) {\n"
              "    if (a != b) { fputs(\"Wind: C buffers sharing a length must have equal lengths\\n\", stderr); exit(EXIT_FAILURE); }\n"
              "    return a;\n}\n\n", out);

    HostedProgramEmitter emitter = {cg_analysis, g_gc_strings, emit_func_signature, emit_callbacks,
                                    ctype, emit_func, enter_main, emit_global_init, emit_stmt_at_checkpoint};
    if (!wind_emit_hosted_program(out, p, &emitter)) cg_fail("missing analyzed global array size");
    return diags->count == previous;
}

int wind_codegen(const Program *p, const HostedAnalysis *analysis, FILE *out, WindDiagnostics *diags, int gc_strings) {
    cg_analysis = analysis;
    cg_names = hosted_analysis_names(analysis);
    cg_types = hosted_analysis_types(analysis);
    int ok = emit_program(p, out, diags, gc_strings);
    cg_analysis = NULL;
    cg_types = NULL;
    cg_names = NULL;
    return ok;
}
