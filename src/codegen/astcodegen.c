// SPDX-License-Identifier: GPL-3.0-only

#include <setjmp.h>
#include <inttypes.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "codegen/astcodegen.h"
#include "common/fixedint.h"
#include "sema/hostedcheck.h"

typedef enum {
    WT_INT, WT_FRAC, WT_STR, WT_VOID, WT_BOOL, WT_JSON, WT_UNKNOWN,
    WT_I32, WT_U32, WT_U8,
    WT_C_RECORD_BASE = 256, WT_C_RESOURCE_BASE = 512
} WType;

typedef enum { CK_SCALAR, CK_ARRAY, CK_LIST, CK_DICT } CKind;
typedef struct { CKind ck; WType elem; WType key; } VType;
static VType vt_scalar(WType t) { VType v; v.ck = CK_SCALAR; v.elem = t; v.key = WT_UNKNOWN; return v; }

typedef struct { const char *name; VType vt; } Sym;

static jmp_buf  cg_jb;
static WindDiagnostics *cg_diags;
static const Stmt *cg_stmt, *cg_func;
static const WindSource *cg_source;
static const Program *cg_program;
static WindRange cg_interp_range;
static int cg_has_handles;
static int cg_has_callbacks;
static int cg_has_retained;
static int cg_has_records, cg_nrecords;
static const WindCRecord *cg_records[256];
static int cg_nresources;
static const WindCResource *cg_resources[256];

static Sym      g_glob[256]; static int g_nglob;
static Sym      g_loc[256];  static int g_nloc;
static int g_scope;
static const Stmt *g_func[256]; static int g_nfunc;
static int      g_rep_id;
static int      g_gc_strings, g_in_main, g_gc_id, g_volatile;

static _Noreturn void cg_fail(const char *fmt, ...) {
    char message[256];
    va_list ap; va_start(ap, fmt);
    vsnprintf(message, sizeof message, fmt, ap);
    va_end(ap);
    wind_diag_emit(cg_diags, &(WindDiagnostic){
        .code = WD_CODEGEN, .source = cg_source, .message = message,
        .primary = cg_interp_range.line ? cg_interp_range :
                   cg_stmt ? (WindRange){.line = cg_stmt->line, .col = cg_stmt->col} : (WindRange){0}
    });
    longjmp(cg_jb, 1);
}

static void cg_at(const Stmt *s) {
    cg_stmt = s;
    if (s->source) cg_source = s->source;
}

static void sym_add(Sym *arr, int *n, const char *name, VType vt) {
    if (*n >= 256) cg_fail("too many variables");
    arr[*n].name = name;
    arr[*n].vt = vt; (*n)++;
}
static int local_declared(const char *name, int first) {
    for (int i = g_nloc - 1; i >= first; i--) if (!strcmp(g_loc[i].name, name)) return 1;
    return 0;
}
static VType var_vtype(const char *name) {
    for (int i = g_nloc - 1; i >= 0; i--) if (!strcmp(g_loc[i].name, name)) return g_loc[i].vt;
    for (int i = g_nglob - 1; i >= 0; i--) if (!strcmp(g_glob[i].name, name)) return g_glob[i].vt;
    return vt_scalar(WT_UNKNOWN);
}
static WType var_type(const char *name) {
    VType v = var_vtype(name);
    return v.ck == CK_SCALAR ? v.elem : WT_UNKNOWN;
}
static const Stmt *find_func(const char *name) {
    for (int i = 0; i < g_nfunc; i++) if (!strcmp(g_func[i]->as.func.name, name)) return g_func[i];
    return NULL;
}

static WType native_ret(const char *name) {
    static const char *names[] = {
        "acos", "asin", "atan", "atan2", "ceil", "cos", "exp", "fabs", "floor",
        "fmod", "hypot", "log", "log10", "pow", "round", "sin", "sqrt", "tan"
    };
    for (size_t i = 0; i < sizeof names / sizeof *names; i++)
        if (!strcmp(names[i], name)) return WT_FRAC;
    return WT_UNKNOWN;
}

static WType wt_base(TokenKind t) {
    switch (t) {
        case TK_TYPE_I32: return WT_I32;
        case TK_TYPE_U32: return WT_U32;
        case TK_TYPE_U8: return WT_U8;
        case TK_KW_INT:  return WT_INT;
        case TK_KW_FRAC: return WT_FRAC;
        case TK_KW_STR:  return WT_STR;
        case TK_KW_BOOL: return WT_BOOL;
        case TK_KW_VOID: return WT_VOID;
        default:         return WT_UNKNOWN;
    }
}
static WType c_value_type(TokenKind kind, const WindCRecord *record, const WindCResource *resource) {
    if (resource) {
        int i = 0;
        while (i < cg_nresources && cg_resources[i] != resource) i++;
        if (i == cg_nresources) {
            if (i == (int)(sizeof cg_resources / sizeof *cg_resources)) cg_fail("too many C resource types");
            cg_resources[cg_nresources++] = resource;
        }
        return (WType)(WT_C_RESOURCE_BASE + i);
    }
    if (!record) return wt_base(kind);
    int i = 0;
    while (i < cg_nrecords && cg_records[i] != record) i++;
    if (i == cg_nrecords) {
        if (i == (int)(sizeof cg_records / sizeof *cg_records)) cg_fail("too many C record types");
        cg_records[cg_nrecords++] = record;
    }
    return (WType)(WT_C_RECORD_BASE + i);
}

static WType func_ret(const char *name) {
    const Stmt *func = find_func(name);
    return func ? wt_base(func->as.func.ret) : WT_UNKNOWN;
}

static TokenKind fixed_token(WType type) {
    switch (type) {
        case WT_I32: return TK_TYPE_I32;
        case WT_U32: return TK_TYPE_U32;
        case WT_U8: return TK_TYPE_U8;
        default: return TK_BAD;
    }
}

static int fixed(WType type) {
    return fixed_token(type) != TK_BAD;
}

static const WindCRecord *record_of(WType type) {
    return type >= WT_C_RECORD_BASE && type < WT_C_RESOURCE_BASE ? cg_records[type - WT_C_RECORD_BASE] : NULL;
}

static const char *wind_type_name(WType t) {
    if (t >= WT_C_RESOURCE_BASE) return wind_c_resource_name(cg_resources[t - WT_C_RESOURCE_BASE]);
    const WindCRecord *record = record_of(t);
    if (record) return record->c_type;
    switch (t) {
        case WT_I32: return "i32";
        case WT_U32: return "u32";
        case WT_U8: return "u8";
        case WT_INT:  return "int";
        case WT_FRAC: return "frac";
        case WT_STR:  return "str";
        case WT_BOOL: return "bool";
        case WT_JSON: return "json";
        case WT_VOID: return "void";
        default:      return "unknown";
    }
}

static VType typed_ref_name(WType prefix, const char *name) {
    VType v = var_vtype(name);
    if (v.elem == WT_UNKNOWN)
        cg_fail("typed reference '%s.%s': variable '%s' is not declared",
                wind_type_name(prefix), name, name);
    if (v.elem != prefix)
        cg_fail("typed reference '%s.%s': '%s' has %stype '%s'",
                wind_type_name(prefix), name, name,
                v.ck == CK_SCALAR ? "" : "element ", wind_type_name(v.elem));
    return v;
}

static VType typed_ref(const Expr *e) {
    return typed_ref_name(wt_base(e->as.typed.type), e->as.typed.name);
}

static WType fixed_ref_prefix(const Expr *e) {
    if (e->kind != EX_DOT || e->as.dot.obj->kind != EX_IDENT) return WT_UNKNOWN;
    const char *name = e->as.dot.obj->as.ident;
    if (var_vtype(name).elem != WT_UNKNOWN) return WT_UNKNOWN;
    return wt_base(wind_fixed_integer_type(name));
}

static VType coll_vtype(const Expr *coll) {
    if (coll->kind == EX_IDENT) return var_vtype(coll->as.ident);
    if (coll->kind == EX_TYPED) return typed_ref(coll);
    WType prefix = fixed_ref_prefix(coll);
    if (fixed(prefix)) return typed_ref_name(prefix, coll->as.dot.field);
    return vt_scalar(WT_UNKNOWN);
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

static int handle_type(WType type) {
    return type >= WT_C_RESOURCE_BASE;
}

static void reject_handle_type(WType type, const char *context) {
    if (handle_type(type)) cg_fail("C handles cannot be used %s", context);
    if (record_of(type)) cg_fail("C record values cannot be used %s", context);
}

static void reject_handle(const Expr *e, const char *context) {
    if (cg_has_handles || cg_has_records) reject_handle_type(infer(e), context);
}

static int is_record_field(const Expr *e, WType *type) {
    if (!cg_has_records) return 0;
    const WindCRecord *record = record_of(infer(e->as.dot.obj));
    if (!record) return 0;
    for (int i = 0; i < record->nfields; i++) {
        const WindCField *field = &record->fields[i];
        if (strcmp(field->name, e->as.dot.field)) continue;
        *type = wt_base(field->type);
        return 1;
    }
    cg_fail("C record `%.110s` has no field `%.100s`", record->c_type, e->as.dot.field);
    return 0;
}

static _Noreturn void c_call_error(const Expr *callee, const char *message, const char *suggestions) {
    WindRange range = {.line = callee->line, .col = callee->col};
    wind_diag_emit(cg_diags, &(WindDiagnostic){
        .code = WD_C_IMPORT, .source = cg_source,
        .primary = cg_interp_range.line ? cg_interp_range : range,
        .message = message, .suggestions = suggestions
    });
    longjmp(cg_jb, 1);
}

static const WindCFunction *imported_c_function(const Expr *callee) {
    const Expr *receiver = callee->as.dot.obj;
    if (receiver->kind != EX_IDENT) return NULL;
    const WindCModule *module = NULL;
    for (int i = 0; i < cg_program->nc_imports; i++)
        if (!strcmp(cg_program->c_imports[i].name, receiver->as.ident)) {
            module = cg_program->c_imports[i].binding;
            break;
        }
    if (!module) return NULL;
    char message[256], suggestion[128];
    WindRange range = cg_interp_range.line ? cg_interp_range :
        (WindRange){.line = callee->line, .col = callee->col};
    unsigned before = cg_diags->count;
    const WindCFunction *function = wind_c_resolve(module, callee->as.dot.field, cg_diags, cg_source, range);
    if (function) return function;
    if (cg_diags->count != before) longjmp(cg_jb, 1);
    snprintf(message, sizeof message, "C binding `%s` has no function `%.140s`",
             module->name, callee->as.dot.field);
    snprintf(suggestion, sizeof suggestion, "This binding provides `%s.%s()`.",
             module->name, module->functions[0].name);
    c_call_error(callee, message, suggestion);
}

static int is_integer_literal(const Expr *e) {
    const Expr *digits;
    int negative;
    return wind_integer_literal(e, &digits, &negative);
}

static int fixed_literal(const Expr *expr, WType type, int64_t *value) {
    const Expr *digits;
    int negative;
    if (!fixed(type) || !wind_integer_literal(expr, &digits, &negative)) return 0;
    if (!wind_integer_value(fixed_token(type), digits, negative, value))
        cg_fail("integer literal does not fit in `%s`", wind_type_name(type));
    return 1;
}

static void match_fixed(WType expected, WType actual) {
    if ((fixed(expected) || fixed(actual)) && expected != actual)
        cg_fail("expected `%s`, found `%s`", wind_type_name(expected), wind_type_name(actual));
}

static void reject_fixed(const Expr *expr, const char *context) {
    if (expr && fixed(infer(expr)))
        cg_fail("fixed-width integers require an explicit conversion %s", context);
}

static int wrap_operator(TokenKind op) {
    return op == TK_PLUS || op == TK_MINUS || op == TK_STAR;
}

static int integer_type(WType type) {
    return fixed(type) || type == WT_INT || type == WT_BOOL;
}

static int legacy_int(WType type) {
    return type == WT_INT || type == WT_BOOL;
}

static int checked_op(TokenKind op) {
    return wrap_operator(op) || op == TK_SLASH || op == TK_MOD;
}

static int legacy_literal(const Expr *e, int64_t *value) {
    int negative = e->kind == EX_UNARY && e->as.unary.op == TK_MINUS;
    if (negative) {
        e = e->as.unary.e;
        while (e->kind == EX_GROUP) e = e->as.group.inner;
    }
    if (e->kind != EX_INT) return 0;
    if (e->integer.is_bool) {
        *value = negative ? -e->as.ival : e->as.ival;
    } else if (!wind_integer_value(TK_KW_INT, e, negative, value)) {
        cg_fail("integer literal does not fit in `int`");
    }
    return 1;
}

static int64_t array_constant(const Expr *e) {
    int64_t a, b, value;
    if (legacy_literal(e, &value)) return value;
    if (e->kind == EX_GROUP) return array_constant(e->as.group.inner);
    if (e->kind == EX_UNARY) {
        value = -array_constant(e->as.unary.e);
    } else if (e->kind == EX_BINARY) {
        TokenKind op = e->as.binary.op;
        a = array_constant(e->as.binary.l);
        if ((op == TK_AND && !a) || (op == TK_OR && a)) return !!a;
        b = array_constant(e->as.binary.r);
        switch (op) {
            case TK_PLUS: value = a + b; break;
            case TK_MINUS: value = a - b; break;
            case TK_STAR: value = a * b; break;
            case TK_SLASH: case TK_MOD:
                if (!b) cg_fail("integer division by zero in array size");
                if (a == INT32_MIN && b == -1)
                    cg_fail("integer overflow in array size");
                value = op == TK_SLASH ? a / b : a % b;
                break;
            case TK_EQ: return a == b;
            case TK_NEQ: return a != b;
            case TK_LT: return a < b;
            case TK_LE: return a <= b;
            case TK_GT: return a > b;
            case TK_GE: return a >= b;
            case TK_AND: case TK_OR: return !!b;
            default: cg_fail("array size requires a constant integer expression");
        }
    } else {
        cg_fail("array size requires a constant integer expression");
    }
    if (value < INT32_MIN || value > INT32_MAX) cg_fail("integer overflow in array size");
    return value;
}

static int64_t array_size(const Expr *e) {
    int64_t size = array_constant(e);
    if (size <= 0) cg_fail("array size must be positive");
    return size;
}

static WType infer_binary(const Expr *e, WType expected, WType *lt, WType *rt) {
    TokenKind op = e->as.binary.op;
    const Expr *l = e->as.binary.l, *r = e->as.binary.r;
    int logical = op == TK_AND || op == TK_OR;
    WType context = wrap_operator(op) ? expected : WT_UNKNOWN;
    if (!logical && is_integer_literal(l) && !is_integer_literal(r)) {
        *rt = infer_as(r, context);
        *lt = infer_as(l, *rt);
    } else {
        *lt = infer_as(l, context);
        *rt = infer_as(r, logical ? WT_UNKNOWN : *lt);
    }
    if (fixed(*lt) || fixed(*rt)) {
        if (op == TK_SLASH || op == TK_MOD)
            cg_fail("division and remainder are not available for fixed-width integers");
        if (!logical) match_fixed(*lt, *rt);
        else if (!integer_type(*lt) || !integer_type(*rt))
            cg_fail("logical operators on fixed-width integers require integer operands");
        if (wrap_operator(op)) return *lt;
    }
    switch (op) {
        case TK_EQ: case TK_NEQ: case TK_LT: case TK_GT: case TK_LE: case TK_GE:
        case TK_AND: case TK_OR: return WT_BOOL;
        default: break;
    }
    if (op == TK_PLUS && (*lt == WT_STR || *rt == WT_STR)) return WT_STR;
    if (op == TK_MOD && (!legacy_int(*lt) || !legacy_int(*rt)))
        cg_fail("remainder requires integer operands");
    if (*lt == WT_FRAC || *rt == WT_FRAC) return WT_FRAC;
    return WT_INT;
}

static WType infer_as(const Expr *e, WType expected) {
    if (!e) return WT_UNKNOWN;
    int64_t literal;
    if (fixed_literal(e, expected, &literal)) return expected;
    switch (e->kind) {
        case EX_INT:    return e->integer.is_bool ? WT_BOOL : WT_INT;
        case EX_FRAC:   return WT_FRAC;
        case EX_STR:    return WT_STR;
        case EX_INTERP: return WT_STR;
        case EX_IDENT:  return var_type(e->as.ident);
        case EX_TYPED: {
            VType v = typed_ref(e);
            return v.ck == CK_SCALAR ? v.elem : WT_UNKNOWN;
        }
        case EX_GROUP:  return infer_as(e->as.group.inner, expected);
        case EX_UNARY: {
            WType type = infer_as(e->as.unary.e, expected);
            return type == WT_BOOL ? WT_INT : type;
        }
        case EX_BINARY: {
            WType lt, rt;
            return infer_binary(e, expected, &lt, &rt);
        }
        case EX_INDEX:  return coll_vtype(e->as.index.coll).elem;
        case EX_DOT: {
            WType prefix = fixed_ref_prefix(e);
            if (fixed(prefix)) {
                VType v = typed_ref_name(prefix, e->as.dot.field);
                return v.ck == CK_SCALAR ? v.elem : WT_UNKNOWN;
            }
            WType field;
            if (is_record_field(e, &field)) return field;
            VType ov = coll_vtype(e->as.dot.obj);
            if ((ov.ck == CK_LIST || ov.ck == CK_DICT) && !strcmp(e->as.dot.field, "len")) return WT_INT;
            if (ov.ck == CK_SCALAR && ov.elem == WT_STR && !strcmp(e->as.dot.field, "len")) return WT_INT;
            return WT_UNKNOWN;
        }
        case EX_CALL: {
            const Expr *c = e->as.call.callee;
            if (c->kind == EX_DOT) {
                const WindCFunction *binding = imported_c_function(c);
                if (binding) return c_value_type(binding->result, binding->result_record, binding->result_resource);
                const Expr *o2 = c->as.dot.obj;
                if (o2->kind == EX_IDENT && !strcmp(o2->as.ident, "file")) {
                    if (!strcmp(c->as.dot.field, "read"))   return WT_STR;
                    if (!strcmp(c->as.dot.field, "exists")) return WT_BOOL;
                    return WT_VOID;
                }
                if (o2->kind == EX_IDENT && !strcmp(o2->as.ident, "time")) {
                    if (!strcmp(c->as.dot.field, "now"))   return WT_INT;
                    if (!strcmp(c->as.dot.field, "clock")) return WT_FRAC;
                    return WT_VOID;
                }
                if (o2->kind == EX_IDENT && !strcmp(o2->as.ident, "json")) {
                    const char *m = c->as.dot.field;
                    if (!strcmp(m, "parse") || !strcmp(m, "decode")) return WT_JSON;
                    if (!strcmp(m, "encode")) return WT_STR;
                    return WT_UNKNOWN;
                }
                if (o2->kind == EX_IDENT && !strcmp(o2->as.ident, "http")) {
                    const char *m = c->as.dot.field;
                    if (!strcmp(m, "get") || !strcmp(m, "post")) return WT_STR;
                    return WT_UNKNOWN;
                }
                if (infer(o2) == WT_JSON) {
                    const char *m = c->as.dot.field;
                    if (!strcmp(m, "get") || !strcmp(m, "at")) return WT_JSON;
                    if (!strcmp(m, "str") || !strcmp(m, "type")) return WT_STR;
                    if (!strcmp(m, "int") || !strcmp(m, "len")) return WT_INT;
                    if (!strcmp(m, "frac")) return WT_FRAC;
                    if (!strcmp(m, "bool") || !strcmp(m, "has")) return WT_BOOL;
                    return WT_UNKNOWN;
                }
                {
                    WType st = infer(o2);
                    if (st == WT_INT || st == WT_FRAC || st == WT_STR || st == WT_BOOL || fixed(st)) {
                        const char *m = c->as.dot.field;
                        if (!strcmp(m, "int"))  return WT_INT;
                        if (!strcmp(m, "frac")) return WT_FRAC;
                        if (!strcmp(m, "str"))  return WT_STR;
                        if (!strcmp(m, "bool")) return WT_BOOL;
                    }
                }
                if (!strcmp(c->as.dot.field, "len")) return WT_INT;
                if (!strcmp(c->as.dot.field, "has")) return WT_BOOL;
                return WT_VOID;
            }
            if (c->kind == EX_IDENT) {
                if (!strcmp(c->as.ident, "int"))  return WT_INT;
                if (!strcmp(c->as.ident, "frac")) return WT_FRAC;
                if (!strcmp(c->as.ident, "str") || !strcmp(c->as.ident, "to_str")) return WT_STR;
                if (!strcmp(c->as.ident, "bool")) return WT_BOOL;
                if (!strcmp(c->as.ident, "len")) return WT_INT;
                WType t = func_ret(c->as.ident);
                if (t != WT_UNKNOWN) return t;
                if (var_vtype(c->as.ident).elem == WT_UNKNOWN) {
                    WType cast = wt_base(wind_fixed_integer_type(c->as.ident));
                    if (fixed(cast)) return cast;
                }
                return native_ret(c->as.ident);
            }
            return WT_UNKNOWN;
        }
        default: return WT_UNKNOWN;
    }
}

static int value_compatible(WType want, WType have) {
    return want == have || (want == WT_FRAC && legacy_int(have)) ||
           (want == WT_INT && have == WT_BOOL) ||
           (want == WT_BOOL && (have == WT_INT || have == WT_FRAC));
}

static WType infer(const Expr *e) {
    return infer_as(e, WT_UNKNOWN);
}

static void check_return(const Stmt *s) {
    if (!cg_func) return;
    WType want = wt_base(cg_func->as.func.ret);
    WType have = s->as.ret.value ? infer_as(s->as.ret.value, want) : WT_VOID;
    if (want == WT_VOID ? !s->as.ret.value : value_compatible(want, have)) return;

    const char *expected = wind_type_name(want), *actual = wind_type_name(have);
    char message[256], expected_label[48], actual_label[48], note[192];
    if (want == WT_VOID)
        snprintf(message, sizeof message, "a void function cannot return a value");
    else
        snprintf(message, sizeof message, "expected `%s`, found `%s` in function `%.140s`",
                 expected, actual, cg_func->as.func.name);
    snprintf(expected_label, sizeof expected_label, "expected `%s`", expected);
    snprintf(actual_label, sizeof actual_label, "found `%s`", actual);
    snprintf(note, sizeof note, "function `%.120s` declares a return type of `%s`", cg_func->as.func.name, expected);
    const char *suggestions = "Return a value of the declared type, or change the signature if the function\n"
                              "  is intended to return a different type.";
    if (want == WT_INT && have == WT_STR) {
        suggestions = "To return an integer literal, use `return 100` instead of `return \"100\"`.\n"
                      "  To convert a string containing a number, use `return int(text)`.\n"
                      "  If the function should return text, declare `-> str` instead.";
    } else if (want == WT_VOID) {
        suggestions = "Use `return` without a value if the function should not return one.\n"
                      "  Otherwise, declare the intended return type after `->`.";
    }
    wind_diag_emit(cg_diags, &(WindDiagnostic){
        .code = WD_RETURN, .source = cg_func->source,
        .primary = s->as.ret.range, .secondary = cg_func->as.func.type_range,
        .message = message, .title = "return type mismatch",
        .label = actual_label, .secondary_label = expected_label, .note = note,
        .suggestions = suggestions
    });
}

static void emit_expr(FILE *o, const Expr *e);

static void check_collection_value(WType want, WType have, const char *role) {
    if (!strcmp(role, "list element")) reject_handle_type(have, "as list elements");
    if (!value_compatible(want, have))
        cg_fail("%s: expected `%s`, found `%s`", role, wind_type_name(want), wind_type_name(have));
}

static void check_index(const Expr *index, CKind kind) {
    WType type = infer(index);
    if (!(kind == CK_ARRAY ? integer_type(type) : legacy_int(type)))
        cg_fail("collection index: expected an integer, found `%s`", wind_type_name(type));
}

static void emit_collection_value(FILE *o, WType type, const Expr *e) {
    if (type == WT_BOOL) fputs("!!(", o);
    emit_expr_as(o, e, type);
    if (type == WT_BOOL) fputc(')', o);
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

static const char *interp_spec(WType t) {
    switch (t) {
        case WT_I32: return "%lld";
        case WT_U32: case WT_U8: return "%llu";
        case WT_INT: return "%d";
        case WT_FRAC: return "%g";
        case WT_STR: case WT_BOOL: return "%s";
        default: return NULL;
    }
}

static void emit_dict_pack(FILE *o, WType t, const Expr *e, int dup_str, const char *role) {
    reject_handle(e, "as dictionary keys or values");
    check_collection_value(t, infer(e), role);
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

static const char *binop_c(TokenKind op) {
    switch (op) {
        case TK_PLUS: return "+"; case TK_MINUS: return "-";
        case TK_STAR: return "*"; case TK_SLASH: return "/";
        case TK_MOD:  return "%";
        case TK_EQ: return "=="; case TK_NEQ: return "!=";
        case TK_LT: return "<";  case TK_GT: return ">";
        case TK_LE: return "<="; case TK_GE: return ">=";
        case TK_AND: return "&&"; case TK_OR: return "||";
        default: cg_fail("unsupported binary operator"); return "?";
    }
}

static void emit_var_ref(FILE *o, const Expr *e, int read) {
    const char *name = e->kind == EX_TYPED ? e->as.typed.name : e->as.ident;
    VType t = e->kind == EX_TYPED ? typed_ref(e) : var_vtype(name);
    if (t.elem == WT_UNKNOWN) cg_fail("variable '%s' is not declared", name);
    if (g_gc_strings && read && (t.ck == CK_LIST || t.ck == CK_DICT ||
                                (t.ck == CK_SCALAR && (t.elem == WT_STR || t.elem == WT_JSON))))
        fprintf(o, "WIND_STR_KEEP(%s)", name);
    else fputs(name, o);
}

static int one_typo(const char *a, const char *b) {
    while (*a && *a == *b) { a++; b++; }
    if (!*a && !*b) return 0;
    if (*a && !strcmp(a + 1, b)) return 1;
    if (*b && !strcmp(a, b + 1)) return 1;
    if (!*a || !*b) return 0;
    return !strcmp(a + 1, b + 1) ||
           (a[0] == b[1] && a[1] == b[0] && !strcmp(a + 2, b + 2));
}

static _Noreturn void interpolation_error(const Expr *expr, WType type) {
    char message[256], title[256], note[256], suggestions[384];
    WindDiagnostic diag = {
        .code = WD_INTERPOLATION, .source = cg_source, .primary = cg_interp_range,
        .message = message,
        .suggestions = "Check the names and types in the expression. For example, with `str.title = \"Wind\"`,\n"
                       "  write `terminal.paste -> \"=== ${title} ===\"`."
    };
    if (type == WT_UNKNOWN) {
        snprintf(message, sizeof message, "cannot determine the type of this interpolation expression");
    } else {
        snprintf(message, sizeof message, "cannot interpolate a value of type `%s`", wind_type_name(type));
    }
    if (expr->kind == EX_DOT && expr->as.dot.obj->kind == EX_IDENT) {
        const char *prefix = expr->as.dot.obj->as.ident, *name = expr->as.dot.field;
        WType declared = var_type(name);
        const char *expected = wind_type_name(declared);
        if (var_vtype(prefix).elem == WT_UNKNOWN && interp_spec(declared) && one_typo(prefix, expected)) {
            snprintf(message, sizeof message, "unknown type prefix `%.80s` for `%.120s`", prefix, name);
            snprintf(title, sizeof title, "unknown type prefix `%.80s`", prefix);
            snprintf(note, sizeof note, "`%.120s` is declared as `%s`", name, expected);
            snprintf(suggestions, sizeof suggestions, "Use `${%s.%.120s}` or `${%.120s}`.",
                     expected, name, name);
            diag.title = title;
            diag.note = note;
            diag.suggestions = suggestions;
        }
    }
    wind_diag_emit(cg_diags, &diag);
    longjmp(cg_jb, 1);
}

static int callback_index(const Expr *arg, const WindCCallback *signature) {
    if (arg->kind != EX_IDENT || var_vtype(arg->as.ident).elem != WT_UNKNOWN) return -1;
    int index = 0;
    for (int i = 0; i < cg_program->body.n; i++) {
        const Stmt *s = cg_program->body.items[i];
        if (s->kind != ST_FUNC) continue;
        int id = index++;
        if (strcmp(s->as.func.name, arg->as.ident)) continue;
        if (s->as.func.ret != signature->result || s->as.func.nparams != signature->nargs) return -1;
        for (int j = 0; j < signature->nargs; j++)
            if (s->as.func.params[j].type != signature->args[j]) return -1;
        return id;
    }
    return -1;
}

static int scalar_callback(const Stmt *s) {
    WType result = wt_base(s->as.func.ret);
    if (result != WT_INT && result != WT_FRAC && result != WT_VOID) return 0;
    for (int i = 0; i < s->as.func.nparams; i++) {
        WType arg = wt_base(s->as.func.params[i].type);
        if (arg != WT_INT && arg != WT_FRAC) return 0;
    }
    return 1;
}

static void emit_callback(FILE *o, const Stmt *s, int id, int retained) {
    if (!scalar_callback(s)) return;
    int returns = wt_base(s->as.func.ret) != WT_VOID;
    const char *type = ctype(wt_base(s->as.func.ret));
    if (retained) fprintf(o, "static _Thread_local WindFfiSubscription *_wind_cb_saved_%d;\n", id);
    else fprintf(o, "static _Thread_local int _wind_cb_active_%d;\n", id);
    fprintf(o, "__attribute__((unused)) static %s _wind_cb_%s%d(", type, retained ? "retained_" : "", id);
    if (!s->as.func.nparams) fputs("void", o);
    for (int i = 0; i < s->as.func.nparams; i++)
        fprintf(o, "%s%s _arg%d", i ? ", " : "", ctype(wt_base(s->as.func.params[i].type)), i);
    fputs(") {\n", o);
    if (retained)
        fprintf(o, "    WindFfiSubscription *_sub = _wind_cb_saved_%d;\n    wind_ffi_callback_enter(_sub);\n", id);
    else
        fprintf(o, "    if (!_wind_cb_active_%d) { fputs(\"Wind: C callback called outside its native call or on another thread\\n\", stderr); exit(EXIT_FAILURE); }\n", id);
    fputs("    int _old_floor = _wind_cb_floor;\n    _wind_cb_floor = _wt_depth;\n    ", o);
    if (returns) fprintf(o, "%s _result = ", type);
    fprintf(o, "%s(", s->as.func.name);
    for (int i = 0; i < s->as.func.nparams; i++) fprintf(o, "%s_arg%d", i ? ", " : "", i);
    fputs(");\n    _wt_depth = _wind_cb_floor;\n    _wind_cb_floor = _old_floor;\n", o);
    if (retained) fputs("    wind_ffi_callback_leave(_sub);\n", o);
    if (returns) fputs("    return _result;\n", o);
    fputs("}\n", o);
}

static int subscription_index(const WindCSubscription *wanted, FILE *declarations) {
    int id = 0;
    for (int i = 0; i < cg_program->nc_imports; i++) {
        const WindCSubscription *sub = cg_program->c_imports[i].binding->subscriptions;
        for (; sub; sub = sub->next, id++) {
            if (sub == wanted) return id;
            if (declarations)
                fprintf(declarations, "static _Thread_local WindFfiSubscription _wind_sub_%d __attribute__((unused));\n", id);
        }
    }
    if (wanted) cg_fail("unknown C callback subscription");
    return -1;
}

static void emit_buffer_length(FILE *o, const Expr *e, const WindCFunction *binding,
                               const int *arg_index, unsigned sources) {
    int i = 0;
    while (!(sources & (1u << i))) i++;
    sources &= ~(1u << i);
    if (sources) fputs("_wind_shared_length(", o);
    const Expr *array = e->as.call.args[arg_index[i]];
    fputs("sizeof(", o);
    emit_expr(o, array);
    fputc(')', o);
    if (!wind_c_byte_buffer(binding->args[i])) {
        fputs(" / sizeof((", o);
        emit_expr(o, array);
        fputs(")[0])", o);
    }
    if (sources) {
        fputs(", ", o);
        emit_buffer_length(o, e, binding, arg_index, sources);
        fputc(')', o);
    }
}

static void emit_c_call(FILE *o, const Expr *e, const WindCFunction *binding) {
    /* Вложенный вызов может расширить таблицу привязки. */
    WindCFunction signature = *binding;
    binding = &signature;
    const Expr *callee = e->as.call.callee;
    char name[160], message[256];
    if (callee->kind == EX_DOT)
        snprintf(name, sizeof name, "%.70s.%.70s", callee->as.dot.obj->as.ident, binding->name);
    else
        snprintf(name, sizeof name, "%.150s", binding->symbol);
    int arg_index[WIND_C_MAX_PARAMS], callback[WIND_C_MAX_PARAMS];
    unsigned source_buffers[WIND_C_MAX_PARAMS] = {0};
    int nargs = 0, has_callback = 0, has_resources = 0;
    for (int i = 0; i < binding->nargs; i++) {
        callback[i] = -1;
        if (binding->buffer_lengths[i]) source_buffers[binding->buffer_lengths[i] - 1] |= 1u << i;
    }
    for (int i = 0; i < binding->nargs; i++)
        arg_index[i] = source_buffers[i] ? -1 : nargs++;
    if (e->as.call.nargs != nargs) {
        if (!nargs)
            snprintf(message, sizeof message, "`%s()` expects no arguments", name);
        else
            snprintf(message, sizeof message, "`%s()` expects %d argument(s), got %d",
                     name, nargs, e->as.call.nargs);
        c_call_error(callee, message, NULL);
    }
    for (int i = 0; i < binding->nargs; i++) {
        if (arg_index[i] < 0) continue;
        int n = arg_index[i];
        const Expr *arg = e->as.call.args[n];
        if (binding->args[i] == TK_C_CALLBACK) {
            callback[i] = callback_index(arg, &binding->callbacks[i]);
            if (callback[i] < 0)
                c_call_error(arg, "C callback requires a named Wind function with the exact signature", NULL);
            has_callback = 1;
            continue;
        }
        TokenKind elem = wind_c_buffer_element(binding->args[i]);
        int bytes = wind_c_byte_buffer(binding->args[i]);
        if (bytes || elem != TK_BAD) {
            const char *var = arg->kind == EX_IDENT ? arg->as.ident :
                arg->kind == EX_TYPED ? arg->as.typed.name : NULL;
            VType v = coll_vtype(arg);
            if (bytes && (v.ck != CK_ARRAY || (v.elem != WT_INT && v.elem != WT_FRAC)))
                c_call_error(arg, "C byte buffer requires a named `int` or `frac` array", NULL);
            if (!bytes && (v.ck != CK_ARRAY || v.elem != wt_base(elem)))
                c_call_error(arg, "C buffer requires a named array of the matching element type", NULL);
            if (g_volatile && var && local_declared(var, 0))
                c_call_error(arg, "local arrays in a function with `try` cannot be borrowed by C", NULL);
            continue;
        }
        WType expected = c_value_type(binding->args[i], binding->arg_records[i], binding->arg_resources[i]);
        WType actual = infer(arg);
        if (binding->arg_resources[i]) has_resources = 1;
        if (expected != actual) {
            snprintf(message, sizeof message, "argument %d of `%s()` expects `%s`, found `%s`",
                     n + 1, name, wind_type_name(expected), wind_type_name(actual));
            c_call_error(arg, message, NULL);
        }
    }
    int sub = binding->subscription ? subscription_index(binding->subscription, NULL) : -1;
    int wrapped = has_callback || has_resources || sub >= 0;
    if (wrapped) {
        fputs("({ ", o);
        for (int i = 0; i < binding->nargs; i++) {
            if (arg_index[i] < 0 || callback[i] >= 0) continue;
            fprintf(o, "__auto_type _wind_arg_%d = (", i);
            emit_expr(o, e->as.call.args[arg_index[i]]);
            fputs("); ", o);
        }
        for (int i = 0; i < binding->nargs; i++) {
            if (!binding->arg_resources[i]) continue;
            WType type = c_value_type(TK_C_RESOURCE, NULL, binding->arg_resources[i]);
            fprintf(o, "void *_wind_ptr_%d = wind_ffi_%s(_wind_arg_%d, %u, \"%s\"); ",
                    i, binding->consumes_resource ? "take" : "pin", i, (unsigned)type, binding->symbol);
        }
        if (sub >= 0) {
            if (binding->stops_subscription)
                fprintf(o, "wind_ffi_unsubscribe(&_wind_sub_%d, \"%s\"); ", sub, binding->symbol);
            else
                fprintf(o, "wind_ffi_subscribe(&_wind_sub_%d, &_wind_cb_saved_%d, \"%s\"); ",
                        sub, callback[0], binding->symbol);
        } else {
            for (int i = 0; i < binding->nargs; i++)
                if (callback[i] >= 0) fprintf(o, "++_wind_cb_active_%d; ", callback[i]);
        }
        if (binding->result != TK_KW_VOID) fputs("__auto_type _wind_cb_result = ", o);
    }
    if (binding->result_resource) fputs("wind_ffi_open(", o);
    if (binding->copy_string) fputs("_wind_copy_cstr(", o);
    fprintf(o, "(%s)(", binding->symbol);
    for (int i = 0; i < binding->nargs; i++) {
        if (i) fputs(", ", o);
        if (source_buffers[i]) {
            int int_length = binding->args[i] == TK_KW_INT;
            if (int_length) fputs("_wind_buffer_length(", o);
            emit_buffer_length(o, e, binding, arg_index, source_buffers[i]);
            if (int_length) fputc(')', o);
        } else if (callback[i] >= 0) {
            fprintf(o, "_wind_cb_%s%d", sub >= 0 ? "retained_" : "", callback[i]);
        } else if (binding->arg_resources[i]) {
            fprintf(o, "_wind_ptr_%d", i);
        } else {
            if (binding->args[i] == TK_C_UCHAR_BUFFER) fputs("(unsigned char *)", o);
            if (binding->args[i] == TK_C_CONST_UCHAR_BUFFER) fputs("(const unsigned char *)", o);
            if (wrapped) fprintf(o, "_wind_arg_%d", i);
            else emit_expr(o, e->as.call.args[arg_index[i]]);
        }
    }
    fputc(')', o);
    if (binding->result_resource) {
        WType type = c_value_type(TK_C_RESOURCE, NULL, binding->result_resource);
        fprintf(o, ", %u, \"%s\")", (unsigned)type, binding->symbol);
    }
    if (binding->copy_string) fprintf(o, ", \"%s\")", binding->symbol);
    if (wrapped) {
        fputs("; ", o);
        if (sub >= 0) {
            fprintf(o, "wind_ffi_%s(&_wind_sub_%d); ",
                    binding->stops_subscription ? "unsubscribed" : "subscribed", sub);
        } else {
            for (int i = 0; i < binding->nargs; i++)
                if (callback[i] >= 0) fprintf(o, "--_wind_cb_active_%d; ", callback[i]);
        }
        for (int i = 0; i < binding->nargs; i++)
            if (binding->arg_resources[i])
                fprintf(o, "wind_ffi_%s(_wind_arg_%d); ", binding->consumes_resource ? "retire" : "unpin", i);
        fputs(binding->result == TK_KW_VOID ? " (void)0; })" : "_wind_cb_result; })", o);
    }
}

static void emit_narrow_start(FILE *o, WType type) {
    if (type == WT_I32) fputs("_wind_signed32((uint32_t)(", o);
    else fprintf(o, "((%s)(", ctype(type));
}

static void emit_fixed_text(FILE *o, const Expr *e, WType t) {
    fprintf(o, "wstr_build(\"%s\", (%s long long)(", interp_spec(t), t == WT_I32 ? "signed" : "unsigned");
    emit_expr(o, e);
    fputs("))", o);
}

static void emit_fixed_binary(FILE *o, const Expr *e, WType lt, WType rt, WType result) {
    fprintf(o, "({ %s _wind_l = ", ctype(lt));
    emit_expr_as(o, e->as.binary.l, lt);
    fprintf(o, "; %s _wind_r = ", ctype(rt));
    emit_expr_as(o, e->as.binary.r, rt);
    fputs("; ", o);
    const char *op = binop_c(e->as.binary.op);
    if (fixed(result)) {
        emit_narrow_start(o, result);
        fprintf(o, "(uint32_t)_wind_l %s (uint32_t)_wind_r)); })", op);
    } else fprintf(o, "_wind_l %s _wind_r; })", op);
}

static void emit_expr(FILE *o, const Expr *e) {
    emit_expr_as(o, e, WT_UNKNOWN);
}

static void emit_expr_as(FILE *o, const Expr *e, WType expected) {
    int64_t literal;
    if (fixed_literal(e, expected, &literal)) {
        fprintf(o, "((%s)(%" PRId64 "LL))", ctype(expected), literal);
        return;
    }
    if (legacy_literal(e, &literal)) {
        fprintf(o, "((int)%" PRId64 "LL)", literal);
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
                const char *spec = interp_spec(type);
                if (!spec) interpolation_error(expr, type);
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
            WType type = infer_as(e->as.unary.e, expected);
            reject_handle_type(type, "with operators");
            if (fixed(type)) {
                emit_narrow_start(o, type);
                fputs("0U - (uint32_t)(", o);
                emit_expr_as(o, e->as.unary.e, type);
                fputs(")))", o);
                break;
            }
            if (legacy_int(type)) fputs("_wind_int('-', 0, ", o);
            else fputs("(-", o);
            emit_expr(o, e->as.unary.e);
            fputc(')', o);
            break;
        }
        case EX_BINARY: {
            TokenKind op = e->as.binary.op;
            WType lt, rt;
            WType type = infer_binary(e, expected, &lt, &rt);
            reject_handle_type(lt, "with operators");
            reject_handle_type(rt, "with operators");
            if ((fixed(lt) || fixed(rt)) && op != TK_AND && op != TK_OR) {
                emit_fixed_binary(o, e, lt, rt, type);
                break;
            }
            if (op == TK_PLUS && type == WT_STR) {
                fputs("wstr_cat(", o);
                emit_expr(o, e->as.binary.l); fputs(", ", o);
                emit_expr(o, e->as.binary.r); fputc(')', o);
                break;
            }
            if ((op == TK_EQ || op == TK_NEQ)
                && lt == WT_STR && rt == WT_STR) {
                fputs("(strcmp(", o);
                emit_expr(o, e->as.binary.l); fputs(", ", o);
                emit_expr(o, e->as.binary.r);
                fprintf(o, ") %s 0)", op == TK_EQ ? "==" : "!=");
                break;
            }
            if (checked_op(op) && legacy_int(lt) && legacy_int(rt)) {
                fputs("({ int _wind_l = ", o);
                emit_expr(o, e->as.binary.l);
                fputs("; int _wind_r = ", o);
                emit_expr(o, e->as.binary.r);
                fprintf(o, "; _wind_int('%c', _wind_l, _wind_r); })", *binop_c(op));
                break;
            }
            fputc('(', o);
            emit_expr(o, e->as.binary.l);
            fprintf(o, " %s ", binop_c(op));
            emit_expr(o, e->as.binary.r);
            fputc(')', o);
            break;
        }
        case EX_CALL: {
            const Expr *c = e->as.call.callee;
            if (c->kind == EX_DOT) {
                const WindCFunction *binding = imported_c_function(c);
                if (binding) {
                    emit_c_call(o, e, binding);
                    break;
                }
                for (int i = 0; i < e->as.call.nargs; i++) {
                    reject_handle(e->as.call.args[i], "as arguments to non-binding functions");
                    reject_fixed(e->as.call.args[i], "as arguments to methods");
                }
                const Expr *obj = c->as.dot.obj;
                const char *m = c->as.dot.field;
            if (obj->kind == EX_IDENT && !strcmp(obj->as.ident, "time")) {
                if (!strcmp(m, "now"))   { fputs("_wtime_now()", o); break; }
                if (!strcmp(m, "clock")) { fputs("_wtime_clock()", o); break; }
                if (!strcmp(m, "sleep")) {
                    if (e->as.call.nargs != 1) cg_fail("time.sleep expects 1 argument");
                    fputs("_wtime_sleep((double)(", o); emit_expr(o, e->as.call.args[0]); fputs("))", o); break;
                }
                cg_fail("module time has no method .%s", m);
            }
            if (obj->kind == EX_IDENT && !strcmp(obj->as.ident, "file")) {
                int expected = (!strcmp(m, "write") || !strcmp(m, "append")) ? 2 : 1;
                if (e->as.call.nargs != expected) cg_fail("file.%s expects %d argument(s)", m, expected);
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
                        if (av.key != WT_STR) cg_fail("json.encode: dict keys must be str");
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
                if (e->as.call.nargs != 1) cg_fail("json .%s expects exactly 1 argument", m);
                if (!strcmp(m, "get")) { fputs("_wj_get(", o); emit_expr(o, obj); fputs(", ", o); emit_expr(o, e->as.call.args[0]); fputc(')', o); break; }
                if (!strcmp(m, "at"))  { fputs("_wj_at(",  o); emit_expr(o, obj); fputs(", ", o); emit_expr(o, e->as.call.args[0]); fputc(')', o); break; }
                if (!strcmp(m, "has")) { fputs("_wj_has(", o); emit_expr(o, obj); fputs(", ", o); emit_expr(o, e->as.call.args[0]); fputc(')', o); break; }
                cg_fail("json value has no method .%s", m);
            }
            {
                WType ot = infer(obj);
                if (ot == WT_INT || ot == WT_FRAC || ot == WT_STR || ot == WT_BOOL || fixed(ot)) {
                    if (!strcmp(m, "int")) {
                        if (ot == WT_STR) { fputs("wstr_to_int(", o); emit_expr(o, obj); fputc(')', o); }
                        else { fputs(ot == WT_U32 ? "_wind_signed32(" : "(int)(", o); emit_expr(o, obj); fputc(')', o); }
                        break;
                    }
                    if (!strcmp(m, "frac")) {
                        if (ot == WT_STR) { fputs("wstr_to_frac(", o); emit_expr(o, obj); fputc(')', o); }
                        else { fputs("(double)(", o); emit_expr(o, obj); fputc(')', o); }
                        break;
                    }
                    if (!strcmp(m, "str")) {
                        if (ot == WT_STR) { emit_expr(o, obj); }
                        else if (fixed(ot)) { emit_fixed_text(o, obj, ot); }
                        else if (ot == WT_BOOL) { fputs("_wind_bool_text(", o); emit_expr(o, obj); fputc(')', o); }
                        else if (ot == WT_FRAC) { fputs("wstr_from_frac(", o); emit_expr(o, obj); fputc(')', o); }
                        else { fputs("wstr_from_int(", o); emit_expr(o, obj); fputc(')', o); }
                        break;
                    }
                    if (!strcmp(m, "bool")) { fputs("((", o); emit_expr(o, obj); fputs(")!=0)", o); break; }
                }
            }

                VType ov = coll_vtype(obj);
                if (ov.ck == CK_LIST) {
                    if (!strcmp(m, "add")) {
                        if (e->as.call.nargs != 1) cg_fail(".add expects exactly 1 argument");
                        const Expr *item = e->as.call.args[0];
                        check_collection_value(ov.elem, infer(item), "list element");
                        fprintf(o, "_wl_push_%s(", list_suffix(ov.elem));
                        emit_expr(o, obj); fputs(", ", o);
                        emit_collection_value(o, ov.elem, item); fputc(')', o);
                    } else if (!strcmp(m, "pop")) {
                        if (e->as.call.nargs) cg_fail(".pop expects no arguments");
                        fputs("_wl_pop(", o); emit_expr(o, obj); fputc(')', o);
                    } else if (!strcmp(m, "len")) {
                        if (e->as.call.nargs) cg_fail(".len expects no arguments");
                        fputs("_wl_len(", o); emit_expr(o, obj); fputc(')', o);
                    } else cg_fail("unknown list method .%s", m);
                } else if (ov.ck == CK_DICT) {
                    if (!strcmp(m, "has")) {
                        if (e->as.call.nargs != 1) cg_fail(".has expects exactly 1 argument");
                        fputs("_wd_has(", o); emit_expr(o, obj); fputs(", ", o);
                        emit_dict_pack(o, ov.key, e->as.call.args[0], 0, "dictionary key"); fputc(')', o);
                    } else if (!strcmp(m, "len")) {
                        if (e->as.call.nargs) cg_fail(".len expects no arguments");
                        fputs("_wd_len(", o); emit_expr(o, obj); fputc(')', o);
                    } else cg_fail("unknown dict method .%s", m);
                } else cg_fail("method .%s is only supported on lists/dicts", m);
                break;
            }
            if (c->kind != EX_IDENT)
                cg_fail("call supported only by function name or list method");
            const char *fn = c->as.ident;
            if (!strcmp(fn, "len") && e->as.call.nargs == 1) {
                reject_handle(e->as.call.args[0], "as arguments to non-binding functions");
                reject_fixed(e->as.call.args[0], "as a length argument");
                if (infer(e->as.call.args[0]) == WT_STR)
                    fputs("(int)strlen(", o);
                else if (g_gc_strings && coll_vtype(e->as.call.args[0]).ck == CK_DICT)
                    fputs("_wd_len(", o);
                else if (g_gc_strings && coll_vtype(e->as.call.args[0]).ck != CK_LIST)
                    cg_fail("--gc-strings: len() expects a string, list or dictionary");
                else
                    fputs("_wl_len(", o);
                emit_expr(o, e->as.call.args[0]); fputc(')', o);
                break;
            }
            if (e->as.call.nargs == 1 &&
                (!strcmp(fn, "str") || !strcmp(fn, "to_str") ||
                 !strcmp(fn, "int") || !strcmp(fn, "frac") || !strcmp(fn, "bool"))) {
                const Expr *arg = e->as.call.args[0];
                WType at = infer(arg);
                reject_handle_type(at, "as arguments to non-binding functions");
                if (!strcmp(fn, "str") || !strcmp(fn, "to_str")) {
                    if (at == WT_STR) { emit_expr(o, arg); }
                    else if (fixed(at)) { emit_fixed_text(o, arg, at); }
                    else if (at == WT_BOOL) { fputs("_wind_bool_text(", o); emit_expr(o, arg); fputc(')', o); }
                    else if (at == WT_INT) {
                        fputs("wstr_from_int(", o); emit_expr(o, arg); fputc(')', o);
                    } else if (at == WT_FRAC) {
                        fputs("wstr_from_frac(", o); emit_expr(o, arg); fputc(')', o);
                    } else cg_fail("str(): cannot determine argument type");
                } else if (!strcmp(fn, "int")) {
                    if (at == WT_STR) { fputs("wstr_to_int(", o); emit_expr(o, arg); fputc(')', o); }
                    else { fputs(at == WT_U32 ? "_wind_signed32(" : "(int)(", o); emit_expr(o, arg); fputc(')', o); }
                } else if (!strcmp(fn, "bool")) {
                    fputs("((", o); emit_expr(o, arg); fputs(")!=0)", o);
                } else {
                    if (at == WT_STR) { fputs("wstr_to_frac(", o); emit_expr(o, arg); fputc(')', o); }
                    else { fputs("(double)(", o); emit_expr(o, arg); fputc(')', o); }
                }
                break;
            }
            const Stmt *func = find_func(fn);
            WType user_ret = func ? wt_base(func->as.func.ret) : WT_UNKNOWN;
            if (!func) {
                WType cast = wt_base(wind_fixed_integer_type(fn));
                if (fixed(cast) && var_vtype(fn).elem == WT_UNKNOWN) {
                    if (e->as.call.nargs != 1) cg_fail("`%s` expects exactly one argument", fn);
                    const Expr *arg = e->as.call.args[0];
                    WType want = wt_base(wind_cast_literal_type(arg));
                    WType actual = infer_as(arg, want);
                    if (!integer_type(actual)) cg_fail("integer conversion requires an integer or `bool` operand");
                    emit_narrow_start(o, cast);
                    emit_expr_as(o, arg, want);
                    fputs("))", o);
                    break;
                }
                if (g_gc_strings && native_ret(fn) == WT_UNKNOWN)
                    cg_fail("--gc-strings: unknown function '%s'", fn);
            }
            int keep = g_gc_strings && user_ret == WT_STR;
            if (func && e->as.call.nargs != func->as.func.nparams)
                cg_fail("`%s` expects %d argument(s), got %d", fn, func->as.func.nparams, e->as.call.nargs);
            if (keep) fputs("WIND_STR_KEEP(", o);
            fprintf(o, "%s(", fn);
            for (int i = 0; i < e->as.call.nargs; i++) {
                if (i) fputs(", ", o);
                const Expr *arg = e->as.call.args[i];
                WType want = func && i < func->as.func.nparams ? wt_base(func->as.func.params[i].type) : WT_UNKNOWN;
                WType actual = infer_as(arg, want);
                reject_handle_type(actual, "as arguments to non-binding functions");
                if (func && !value_compatible(want, actual))
                    cg_fail("argument %d of `%s`: expected `%s`, found `%s`",
                            i + 1, fn, wind_type_name(want), wind_type_name(actual));
                if (!func) match_fixed(want, actual);
                if (want == WT_BOOL) fputs("!!(", o);
                emit_expr_as(o, arg, want);
                if (want == WT_BOOL) fputc(')', o);
            }
            fputc(')', o);
            if (keep) fputc(')', o);
            break;
        }
        case EX_INDEX: {
            VType cv = coll_vtype(e->as.index.coll);
            if (cv.ck == CK_SCALAR && cv.elem != WT_STR)
                cg_fail("indexing requires a string, array, list or dictionary");
            if (cv.ck != CK_DICT) check_index(e->as.index.idx, cv.ck);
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
                                emit_dict_pack(o, cv.key, e->as.index.idx, 0, "dictionary key");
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
            WType prefix = fixed_ref_prefix(e);
            if (fixed(prefix)) {
                typed_ref_name(prefix, e->as.dot.field);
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
static void emit_block_from(FILE *o, const Block *b, int ind, int first_local);
static void emit_stmt(FILE *o, const Stmt *s, int ind);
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
            WType lt, rt;
            WType type = infer_binary(e, expected, &lt, &rt);
            return (e->as.binary.op == TK_PLUS && type == WT_STR) ||
                   needs_temps_as(e->as.binary.l, lt) || needs_temps_as(e->as.binary.r, rt);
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

static void emit_initializer(FILE *o, const Expr *e, WType expected) {
    match_fixed(expected, infer_as(e, expected));
    emit_full_expr_as(o, e, expected);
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
    if (lst->kind != EX_LIST) cg_fail("list '%s' initializer expects a [..] literal", s->as.decl.name);
    for (int i = 0; i < lst->as.list.n; i++) {
        const Expr *item = lst->as.list.items[i];
        check_collection_value(el, infer(item), "list element");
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
        emit_dict_pack(o, key, d->as.dict.keys[i], 1, "dictionary key");
        fputs(", ", o);
        emit_dict_pack(o, value, d->as.dict.vals[i], 1, "dictionary value");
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
    const char *fmt = interp_spec(t);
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
    if (!s->as.decl.is_global && dt->kind == DT_SCALAR && wind_fixed_type(dt->base)) {
        const char *prefix = wind_token_kind_name(dt->base);
        VType receiver = var_vtype(prefix);
        if (record_of(receiver.elem)) {
            Expr owner = {.kind = EX_IDENT, .as.ident = (char *)prefix};
            Expr member = {.kind = EX_DOT, .as.dot = {&owner, s->as.decl.name}};
            Stmt original = {.kind = s->as.decl.init ? ST_ASSIGN : ST_EXPR};
            if (s->as.decl.init) {
                original.as.assign.target = &member;
                original.as.assign.value = s->as.decl.init;
                original.as.assign.op = TK_ASSIGN;
            } else original.as.expr.expr = &member;
            emit_stmt(o, &original, ind);
            return;
        }
        if (!s->as.decl.init && !strcmp(s->as.decl.name, "len") &&
            (receiver.ck == CK_LIST || receiver.ck == CK_DICT || receiver.elem == WT_STR))
            return;
    }
    if (s->as.decl.is_global) cg_fail("global declarations must be at the top level");
    if (dt->kind == DT_ARRAY) {
        if (local_declared(s->as.decl.name, g_scope))
            cg_fail("array '%s' is already declared", s->as.decl.name);
        WType el = wt_base(dt->base);
        if (el == WT_VOID || el == WT_UNKNOWN) cg_fail("unknown array type '%s'", s->as.decl.name);
        VType vt; vt.ck = CK_ARRAY; vt.elem = el; vt.key = WT_UNKNOWN;
        sym_add(g_loc, &g_nloc, s->as.decl.name, vt);
        indent(o, ind);
        fprintf(o, "%s%s %s[%" PRId64 "] = {0};\n",
                ctype(el), local_qualifier(), s->as.decl.name, array_size(dt->array_size));
        emit_gc_collection_root(o, s->as.decl.name, vt, ind);
        return;
    }
    if (dt->kind == DT_LIST || dt->kind == DT_DICT) {
        int list = dt->kind == DT_LIST;
        const char *name = s->as.decl.name, *storage = name, *type = list ? "_wl" : "_wd";
        if (local_declared(name, g_scope)) cg_fail("collection '%s' is already declared", name);
        VType v = {list ? CK_LIST : CK_DICT, wt_base(list ? dt->base : dt->val),
                   list ? WT_UNKNOWN : wt_base(dt->key)};
        if (v.elem == WT_VOID || v.elem == WT_UNKNOWN ||
            (!list && (v.key == WT_VOID || v.key == WT_UNKNOWN)))
            cg_fail("unknown collection type '%s'", name);
        char temporary[40];
        if (s->as.decl.init && var_vtype(name).elem != WT_UNKNOWN) {
            snprintf(temporary, sizeof temporary, "_wind_init_%d", g_gc_id++);
            storage = temporary;
        }
        indent(o, ind);
        fprintf(o, "%s *%s %s = ", type, local_qualifier(), storage);
        if (list) fprintf(o, "_wl_new(sizeof(%s)", ctype(v.elem));
        else fprintf(o, "_wd_new(%d", v.key == WT_STR);
        if (g_gc_strings) fprintf(o, ", %d", v.elem == WT_STR);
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
        sym_add(g_loc, &g_nloc, name, v);
        return;
    }
    WType t;
    if (dt->kind == DT_INFER)        t = infer(s->as.decl.init);
    else if (dt->kind == DT_SCALAR)  t = wt_base(dt->base);
    else cg_fail("unknown declaration kind");
    if (dt->kind != DT_INFER && (cg_has_handles || cg_has_records))
        reject_handle_type(infer_as(s->as.decl.init, t), "in a scalar declaration; use var");
    if (t == WT_VOID || t == WT_UNKNOWN) cg_fail("cannot infer type of variable '%s'", s->as.decl.name);

    if (local_declared(s->as.decl.name, g_scope)) {
        VType prev = var_vtype(s->as.decl.name);
        if (prev.ck != CK_SCALAR || prev.elem != t)
            cg_fail("variable '%s' is already declared with a different type", s->as.decl.name);
        if (!s->as.decl.init) return;
        indent(o, ind);
        fprintf(o, "%s = ", s->as.decl.name);
        emit_initializer(o, s->as.decl.init, t);
        fputs(";\n", o);
        return;
    }
    int temporary = g_gc_id++;
    if (s->as.decl.init) {
        /* Инициализатор видит внешнюю переменную, а не новую. */
        indent(o, ind);
        fprintf(o, "%s _wind_init_%d = ", ctype(t), temporary);
        emit_initializer(o, s->as.decl.init, t);
        fputs(";\n", o);
    }
    indent(o, ind);
    fprintf(o, "%s%s %s = ", ctype(t), local_qualifier(), s->as.decl.name);
    if (s->as.decl.init) fprintf(o, "_wind_init_%d", temporary);
    else fputs(t == WT_STR ? "\"\"" : "0", o);
    fputs(";\n", o);
    sym_add(g_loc, &g_nloc, s->as.decl.name, vt_scalar(t));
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
    int saved_locals = g_nloc;
    indent(o, ind); fputs("{\n", o);
    indent(o, ind + 1); fputs("_wt_frame _wt_local __attribute__((cleanup(_wt_leave))) = _wt_enter();\n", o);
    indent(o, ind + 1); fputs("if (setjmp(_wt_jb[_wt_local.index]) == 0) {\n", o);
    emit_block(o, &s->as.tryc.body, ind + 2);
    indent(o, ind + 1); fputs("} else {\n", o);
    if (s->as.tryc.catch_var) {
        const char *name = s->as.tryc.catch_var;
        sym_add(g_loc, &g_nloc, name, vt_scalar(WT_STR));
        indent(o, ind + 2); fprintf(o, "char *volatile %s = _wt_msg;\n", name);
        emit_gc_root(o, name, ind + 2);
    }
    indent(o, ind + 2); fputs("_wt_msg = \"\";\n", o);
    emit_block_from(o, &s->as.tryc.catch_b, ind + 2, saved_locals);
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
            WType target = infer(tgt);
            TokenKind op = s->as.assign.op;
            WType actual = infer_as(value, target);
            int array_element = tgt->kind == EX_INDEX && coll_vtype(tgt->as.index.coll).ck == CK_ARRAY;
            if (array_element) {
                if (op != TK_ASSIGN && !integer_type(target) && target != WT_FRAC)
                    cg_fail("compound assignment requires a numeric array element");
                check_collection_value(target, actual, "array element");
            }
            if (tgt->kind == EX_IDENT || tgt->kind == EX_TYPED || fixed(fixed_ref_prefix(tgt))) {
                VType dst = coll_vtype(tgt);
                if (dst.ck != CK_SCALAR) {
                    VType src = coll_vtype(value);
                    if (op != TK_ASSIGN || dst.ck == CK_ARRAY ||
                        src.ck != dst.ck || src.elem != dst.elem || src.key != dst.key)
                        cg_fail("collection assignment requires '=' and matching list or dictionary types");
                }
            }
            match_fixed(target, actual);
            if (fixed(target) || (legacy_int(target) && op != TK_ASSIGN && tgt->kind != EX_DOT &&
                                  (tgt->kind != EX_INDEX || array_element))) {
                int place = tgt->kind == EX_IDENT || tgt->kind == EX_TYPED ||
                            fixed(fixed_ref_prefix(tgt)) ||
                            (tgt->kind == EX_INDEX && coll_vtype(tgt->as.index.coll).ck == CK_ARRAY);
                if (!place) cg_fail("assignment requires an addressable integer");
                if (fixed(target) && op == TK_SLASH_EQ)
                    cg_fail("division and remainder are not available for fixed-width integers");
                if (!fixed(target) && !legacy_int(actual))
                    cg_fail("integer compound assignment requires an integer value");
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
                    emit_narrow_start(o, target);
                    fprintf(o, "(uint32_t)_wind_old %s (uint32_t)_wind_rhs))",
                            binop_c(op == TK_PLUS_EQ ? TK_PLUS : op == TK_MINUS_EQ ? TK_MINUS : TK_STAR));
                } else fprintf(o, "%s_wind_int('%c', _wind_old, _wind_rhs)",
                               array_element && target == WT_BOOL ? "!!" : "", *assignop_c(op));
                fputs("; }\n", o);
                break;
            }
            WType field;
            if (tgt->kind == EX_DOT && is_record_field(tgt, &field)) {
                if (tgt->as.dot.obj->kind != EX_IDENT)
                    cg_fail("C record field assignment requires a named variable");
                if (s->as.assign.op != TK_ASSIGN || infer(s->as.assign.value) != field)
                    cg_fail("C record field assignment requires '=' and a value of type `%s`",
                            wind_type_name(field));
                indent(o, ind);
                emit_expr(o, tgt);
                fputs(" = ", o);
                emit_full_expr(o, s->as.assign.value);
                fputs(";\n", o);
                break;
            }
            if (cg_has_handles || cg_has_records) {
                if ((handle_type(target) || handle_type(actual)) &&
                    (target != actual || s->as.assign.op != TK_ASSIGN))
                    cg_fail("C handle assignment requires '=' and matching handle types");
                if ((record_of(target) || record_of(actual)) &&
                    (target != actual || s->as.assign.op != TK_ASSIGN))
                    cg_fail("C record assignment requires '=' and matching record types");
            }
            if (tgt->kind == EX_INDEX) {
                VType cv = coll_vtype(tgt->as.index.coll);
                if (cv.ck == CK_LIST) {
                    if (s->as.assign.op != TK_ASSIGN)
                        cg_fail("list: only '=' is supported for elements (not +=)");
                    check_index(tgt->as.index.idx, cv.ck);
                    check_collection_value(cv.elem, actual, "list element");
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
                    if (s->as.assign.op != TK_ASSIGN)
                        cg_fail("dict: only '=' is supported for elements (not +=)");
                    indent(o, ind);
                    emit_gc_expr_start(o);
                    fputs("_wd_set(", o);
                    emit_expr(o, tgt->as.index.coll); fputs(", ", o);
                    emit_dict_pack(o, cv.key, tgt->as.index.idx, 1, "dictionary key");
                    fputs(", ", o);
                    emit_dict_pack(o, cv.elem, value, 1, "dictionary value");
                    fputc(')', o);
                    emit_gc_expr_end(o); fputs(";\n", o);
                    break;
                }
                if (cv.ck == CK_ARRAY) {
                    indent(o, ind);
                    int protect = g_gc_strings && (needs_temps(tgt) || needs_temps(value));
                    if (protect) emit_gc_expr_start(o);
                    check_index(tgt->as.index.idx, cv.ck);
                    emit_expr(o, tgt->as.index.coll); fputc('[', o);
                    emit_expr(o, tgt->as.index.idx); fputc(']', o);
                    fprintf(o, " %s ", assignop_c(s->as.assign.op));
                    emit_collection_value(o, cv.elem, value);
                    if (protect) emit_gc_expr_end(o);
                    fputs(";\n", o);
                    break;
                }
                cg_fail("indexed assignment requires an array, list or dictionary");
            }
            if (tgt->kind != EX_IDENT && tgt->kind != EX_TYPED && tgt->kind != EX_INDEX)
                cg_fail("assignment supported to a variable or element a[i]");
            indent(o, ind);
            if (g_gc_strings) emit_var_ref(o, tgt, 0);
            else emit_expr(o, tgt);
            fprintf(o, " %s ", assignop_c(s->as.assign.op));
            emit_full_expr(o, s->as.assign.value);
            fputs(";\n", o);
            break;
        }
        case ST_IF: {
            for (int i = 0; i < s->as.iff.nclauses; i++) {
                reject_handle(s->as.iff.clauses[i].cond, "as conditions");
                indent(o, ind);
                fputs(i == 0 ? "if (" : "else if (", o);
                emit_full_expr(o, s->as.iff.clauses[i].cond);
                fputs(") {\n", o);
                emit_block(o, &s->as.iff.clauses[i].body, ind + 1);
                indent(o, ind); fputs("}\n", o);
            }
            if (s->as.iff.has_else) {
                indent(o, ind); fputs("else {\n", o);
                emit_block(o, &s->as.iff.else_b, ind + 1);
                indent(o, ind); fputs("}\n", o);
            }
            break;
        }
        case ST_WHILE:
            reject_handle(s->as.whilel.cond, "as conditions");
            indent(o, ind); fputs("while (", o);
            emit_full_expr(o, s->as.whilel.cond); fputs(") {\n", o);
            if (g_gc_strings && needs_temps(s->as.whilel.cond)) emit_gc_checkpoint(o, ind + 1);
            emit_block(o, &s->as.whilel.body, ind + 1);
            indent(o, ind); fputs("}\n", o);
            break;
        case ST_REPEAT: {
            reject_handle(s->as.repeatl.count, "as loop bounds");
            reject_fixed(s->as.repeatl.count, "as a repeat count");
            int id = g_rep_id++;
            indent(o, ind);
            fprintf(o, "for (int __rep%d = 0; __rep%d < (", id, id);
            emit_full_expr(o, s->as.repeatl.count);
            fprintf(o, "); __rep%d++) {\n", id);
            if (g_gc_strings && needs_temps(s->as.repeatl.count)) emit_gc_checkpoint(o, ind + 1);
            emit_block(o, &s->as.repeatl.body, ind + 1);
            indent(o, ind); fputs("}\n", o);
            break;
        }
        case ST_FOR: {
            reject_handle(s->as.forr.from, "as loop bounds");
            reject_fixed(s->as.forr.from, "as a range bound");
            const char *v = s->as.forr.var;
            int before_loop = g_nloc;
            int temporary = g_gc_id++;
            indent(o, ind);
            fprintf(o, "int _wind_init_%d = ", temporary);
            emit_full_expr(o, s->as.forr.from);
            fputs(";\n", o);
            sym_add(g_loc, &g_nloc, v, vt_scalar(WT_INT));
            reject_handle(s->as.forr.to, "as loop bounds");
            reject_fixed(s->as.forr.to, "as a range bound");
            indent(o, ind);
            fprintf(o, "for (int%s %s = _wind_init_%d; %s < (",
                    local_qualifier(), v, temporary, v);
            emit_full_expr(o, s->as.forr.to);
            fprintf(o, "); %s = _wind_int('+', %s, 1)) {\n", v, v);
            if (g_gc_strings && needs_temps(s->as.forr.to)) emit_gc_checkpoint(o, ind + 1);
            emit_block_from(o, &s->as.forr.body, ind + 1, before_loop);
            indent(o, ind); fputs("}\n", o);
            break;
        }
        case ST_RETURN:
            if (g_in_main) {
                reject_handle(s->as.ret.value, "as a program exit status");
                reject_fixed(s->as.ret.value, "as a program exit status");
            }
            if (g_gc_strings && g_in_main) {
                indent(o, ind); fputs("{ int _wind_status = ", o);
                if (s->as.ret.value) emit_full_expr(o, s->as.ret.value);
                else fputc('0', o);
                fputs("; wind_str_destroy(); return _wind_status; }\n", o);
                break;
            }
            check_return(s);
            indent(o, ind); fputs("return", o);
            if (s->as.ret.value) {
                fputc(' ', o);
                WType expected = cg_func ? wt_base(cg_func->as.func.ret) : WT_UNKNOWN;
                if (expected == WT_BOOL) fputs("!!(", o);
                emit_full_expr_as(o, s->as.ret.value, expected);
                if (expected == WT_BOOL) fputc(')', o);
            }
            fputs(";\n", o);
            break;
        case ST_TRY: {
            if (g_gc_strings) {
                emit_wgc_try(o, s, ind);
                break;
            }
            indent(o, ind); fputs("{\n", o);
            indent(o, ind + 1);
            fputs("if (_wt_depth >= 32) { fprintf(stderr, \"try: too deep\\n\"); exit(1); }\n", o);
            indent(o, ind + 1);
            fputs("_wt_frame _wt_guard __attribute__((cleanup(_wt_leave))) = {_wt_depth++};\n", o);
            indent(o, ind + 1);
            fputs("if (setjmp(_wt_jb[_wt_guard.index]) == 0) {\n", o);
            emit_block(o, &s->as.tryc.body, ind + 2);
            indent(o, ind + 1); fputs("} else {\n", o);
            int before_catch = g_nloc;
            if (s->as.tryc.catch_var) {
                sym_add(g_loc, &g_nloc, s->as.tryc.catch_var, vt_scalar(WT_STR));
                indent(o, ind + 2);
                fprintf(o, "char *volatile %s = (char*)_wt_msg; (void)%s;\n",
                        s->as.tryc.catch_var, s->as.tryc.catch_var);
            }
            emit_block_from(o, &s->as.tryc.catch_b, ind + 2, before_catch);
            indent(o, ind + 1); fputs("}\n", o);
            indent(o, ind); fputs("}\n", o);
            break;
        }
        case ST_THROW:
            reject_handle(s->as.throwc.value, "as exceptions");
            reject_fixed(s->as.throwc.value, "as an exception");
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
            int before_loop = g_nloc;
            if (cv.ck != CK_LIST && cv.ck != CK_DICT) cg_fail("loop..in is supported over lists and dicts");
            char name[40];
            snprintf(name, sizeof name, "_wind_iter_%d", id);
            indent(o, ind); fputs("{\n", o);
            indent(o, ++ind);
            fprintf(o, "%s *%s = ", cv.ck == CK_LIST ? "_wl" : "_wd", name);
            emit_full_expr(o, s->as.loopl.coll); fputs(";\n", o);
            emit_gc_collection_root(o, name, cv, ind);
            if (cv.ck == CK_LIST) {
                indent(o, ind);
                fprintf(o, "for (int __it%d = 0; __it%d < _wl_len(%s); __it%d++) {\n", id, id, name, id);
                indent(o, ind + 1);
                fprintf(o, "%s%s %s = _wl_get_%s(%s, __it%d);\n", ctype(cv.elem), local_qualifier(),
                        s->as.loopl.var, list_suffix(cv.elem), name, id);
                sym_add(g_loc, &g_nloc, s->as.loopl.var, vt_scalar(cv.elem));
                if (g_gc_strings && cv.elem == WT_STR) emit_gc_root(o, s->as.loopl.var, ind + 1);
                emit_block_from(o, &s->as.loopl.body, ind + 1, before_loop);
                indent(o, ind); fputs("}\n", o);
            } else {
                indent(o, ind);
                fprintf(o, "for (int __b%d = 0; __b%d < %s->nb; __b%d++)\n", id, id, name, id);
                indent(o, ind + 1);
                fprintf(o, "for (_wde *__e%d = %s->b[__b%d]; __e%d; __e%d = __e%d->next) {\n",
                        id, name, id, id, id, id);
                indent(o, ind + 2);
                fprintf(o, "%s%s %s = ", ctype(cv.key), local_qualifier(), s->as.loopl.var);
                emit_unpack_open(o, cv.key);
                fprintf(o, "__e%d->key);\n", id);
                sym_add(g_loc, &g_nloc, s->as.loopl.var, vt_scalar(cv.key));
                if (g_gc_strings && cv.key == WT_STR) emit_gc_root(o, s->as.loopl.var, ind + 2);
                emit_block_from(o, &s->as.loopl.body, ind + 2, before_loop);
                indent(o, ind + 1); fputs("}\n", o);
            }
            indent(o, ind - 1); fputs("}\n", o);
            break;
        }
        case ST_EXPR:
            indent(o, ind);
            emit_full_expr(o, s->as.expr.expr);
            fputs(";\n", o);
            break;
        case ST_HTTP_SERVE: {
            indent(o, ind);   fputs("{\n", o);
            indent(o, ind+1); fputs("int _wh_sfd = _wh_listen((int)(", o);
            emit_full_expr(o, s->as.serve.port); fputs("));\n", o);
            indent(o, ind+1); fputs("char _wh_path[2048];\n", o);
            indent(o, ind+1); fputs("for(;;){\n", o);
            indent(o, ind+2); fputs("int _wh_cfd = _wh_accept(_wh_sfd, _wh_path, sizeof _wh_path);\n", o);
            indent(o, ind+2); fputs("if(_wh_cfd < 0) continue;\n", o);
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

static void emit_block_from(FILE *o, const Block *b, int ind, int first_local) {
    int before_scope = g_scope;
    g_scope = first_local;
    for (int i = 0; i < b->n; i++) emit_stmt_at_checkpoint(o, b->items[i], ind);
    g_nloc = first_local;
    g_scope = before_scope;
}

static void emit_block(FILE *o, const Block *b, int ind) {
    emit_block_from(o, b, ind, g_nloc);
}

static int block_has_try(const Block *block) {
    for (int i = 0; i < block->n; i++) {
        const Stmt *s = block->items[i];
        switch (s->kind) {
            case ST_TRY: return 1;
            case ST_IF:
                for (int j = 0; j < s->as.iff.nclauses; j++)
                    if (block_has_try(&s->as.iff.clauses[j].body)) return 1;
                if (s->as.iff.has_else && block_has_try(&s->as.iff.else_b)) return 1;
                break;
            case ST_WHILE: if (block_has_try(&s->as.whilel.body)) return 1; break;
            case ST_REPEAT: if (block_has_try(&s->as.repeatl.body)) return 1; break;
            case ST_FOR: if (block_has_try(&s->as.forr.body)) return 1; break;
            case ST_LOOP: if (block_has_try(&s->as.loopl.body)) return 1; break;
            default: break;
        }
    }
    return 0;
}

static void emit_func_signature(FILE *o, const Stmt *s) {
    WType ret = wt_base(s->as.func.ret);
    fprintf(o, "%s %s(", ctype(ret), s->as.func.name);
    if (s->as.func.nparams == 0) fputs("void", o);
    for (int i = 0; i < s->as.func.nparams; i++) {
        if (i) fputs(", ", o);
        fprintf(o, "%s%s %s", ctype(wt_base(s->as.func.params[i].type)), local_qualifier(),
                s->as.func.params[i].name);
    }
    fputc(')', o);
}

static void emit_func(FILE *o, const Stmt *s) {
    cg_at(s);
    cg_func = s;
    g_volatile = block_has_try(&s->as.func.body);
    emit_func_signature(o, s);
    fputs(" {\n", o);
    g_nloc = 0;
    for (int i = 0; i < s->as.func.nparams; i++) {
        const Param *p = &s->as.func.params[i];
        WType t = wt_base(p->type);
        sym_add(g_loc, &g_nloc, p->name, vt_scalar(t));
        if (g_gc_strings && t == WT_STR) emit_gc_root(o, p->name, 1);
    }
    emit_block_from(o, &s->as.func.body, 1, 0);
    fputs("}\n\n", o);
    g_volatile = 0;
    cg_func = NULL;
}

int wind_codegen(const Program *p, FILE *out, WindDiagnostics *diags, int gc_strings) {
    cg_diags = diags;
    cg_program = p;
    cg_stmt = cg_func = NULL;
    cg_source = NULL;
    cg_interp_range = (WindRange){0};
    cg_has_handles = cg_has_callbacks = cg_has_retained = cg_has_records = cg_nrecords = cg_nresources = 0;
    for (int i = 0; i < p->nc_imports; i++) {
        if (p->c_imports[i].binding->runtime_source) cg_has_handles = 1;
        if (wind_c_has_callbacks(p->c_imports[i].binding)) cg_has_callbacks = 1;
        if (p->c_imports[i].binding->subscriptions) cg_has_retained = 1;
        if (p->c_imports[i].binding->auto_header) cg_has_records = 1;
    }
    unsigned previous = diags->count;
    g_nglob = g_nloc = g_nfunc = g_rep_id = g_scope = 0;
    g_gc_strings = gc_strings;
    g_in_main = g_gc_id = g_volatile = 0;

    if (setjmp(cg_jb)) return 0;

    for (int i = 0; i < p->body.n; i++) {
        const Stmt *s = p->body.items[i];
        if (s->kind != ST_FUNC) continue;
        cg_at(s);
        if (g_nfunc >= 256) cg_fail("too many functions");
        if ((size_t)s->as.func.nparams > sizeof g_loc / sizeof *g_loc) cg_fail("too many parameters");
        if (find_func(s->as.func.name)) cg_fail("duplicate function name `%s`", s->as.func.name);
        if (!wind_check_hosted_signature(s, diags)) return 0;
        g_func[g_nfunc++] = s;
    }
    for (int i = 0; i < p->body.n; i++) {
        Stmt *s = p->body.items[i];
        cg_at(s);
        if (s->kind == ST_VAR_DECL && s->as.decl.is_global) {
                    if (var_vtype(s->as.decl.name).elem != WT_UNKNOWN)
                        cg_fail("global variable '%s' is already declared", s->as.decl.name);
                    const DeclType *dt = &s->as.decl.dtype;
                    VType vt;
                    if (dt->kind == DT_ARRAY) {
                        WType el = wt_base(dt->base);
                        if (el == WT_VOID || el == WT_UNKNOWN) cg_fail("unknown global array type '%s'", s->as.decl.name);
                        vt.ck = CK_ARRAY; vt.elem = el; vt.key = WT_UNKNOWN;
                    } else if (dt->kind == DT_LIST) {
                        WType el = wt_base(dt->base);
                        if (el == WT_VOID || el == WT_UNKNOWN) cg_fail("unknown global list type '%s'", s->as.decl.name);
                        vt.ck = CK_LIST; vt.elem = el; vt.key = WT_UNKNOWN;
                    } else if (dt->kind == DT_DICT) {
                        WType kt = wt_base(dt->key), el_t = wt_base(dt->val);
                        if (kt == WT_VOID || kt == WT_UNKNOWN || el_t == WT_VOID || el_t == WT_UNKNOWN)
                            cg_fail("unknown global dict type '%s'", s->as.decl.name);
                        vt.ck = CK_DICT; vt.elem = el_t; vt.key = kt;
                    } else {
                        WType t = (dt->kind == DT_INFER) ? infer(s->as.decl.init) : wt_base(dt->base);
                        if (dt->kind != DT_INFER && (cg_has_handles || cg_has_records))
                            reject_handle_type(infer_as(s->as.decl.init, t), "in a scalar declaration; use var");
                        if (t == WT_VOID || t == WT_UNKNOWN) cg_fail("cannot infer type of global '%s'", s->as.decl.name);
                        vt = vt_scalar(t);
                    }
                    sym_add(g_glob, &g_nglob, s->as.decl.name, vt);
                }
            }

    fputs("/* Includes Wind support code licensed GPL-3.0-only, without an output exception. */\n", out);
    fputs("#include <stdio.h>\n#include <stdlib.h>\n#include <string.h>\n#include <stdarg.h>\n#include <stdint.h>\n#include <time.h>\n#include <math.h>\n\n", out);
    wind_emit_signed32(out, "int32_t", "uint32_t");
    fputs("#include <limits.h>\n"
          "_Static_assert(INT_MIN == INT32_MIN && INT_MAX == INT32_MAX, \"Wind requires 32-bit int\");\n", out);
    wind_emit_checked_int(out, 1);
    fputs("static inline char *_wind_bool_text(int value) { return value ? \"true\" : \"false\"; }\n", out);
    for (int i = 0; i < p->nc_imports; i++)
        wind_c_emit_header(out, p->c_imports[i].binding, i);

    if (cg_has_callbacks)
        fputs("static _Thread_local int _wind_cb_floor = -1;\n"
              "static void _wind_cb_check_throw(int depth) {\n"
              "    if (_wind_cb_floor >= 0 && depth <= _wind_cb_floor) {\n"
              "        fputs(\"Wind: exception cannot escape a C callback\\n\", stderr); exit(EXIT_FAILURE);\n"
              "    }\n}\n", out);
    else fputs("#define _wind_cb_check_throw(depth) ((void)0)\n", out);
    if (g_gc_strings) {
        fputs("#include \"strings_gc.h\"\n#include \"collections_gc.h\"\n"
              "#define WIND_GROW(p,used,n) wind_str_grow((p),(used),(n))\n"
              "#include <setjmp.h>\n"
              "typedef struct {int index;} _wt_frame;\n"
              "static jmp_buf _wt_jb[32];\n"
              "static WindStrState _wt_state[32];\n"
              "static int _wt_depth;\n"
              "static char *_wt_msg = \"\";\n"
              "__attribute__((unused)) static _wt_frame _wt_enter(void) {\n"
              "    if (_wt_depth >= 32) { fputs(\"try: too deep\\n\", stderr); exit(1); }\n"
              "    _wt_state[_wt_depth] = wind_str_snapshot();\n"
              "    return (_wt_frame){_wt_depth++};\n"
              "}\n"
              "__attribute__((unused)) static void _wt_leave(_wt_frame *frame) {\n"
              "    if (_wt_depth == frame->index + 1) --_wt_depth;\n"
              "}\n"
              "__attribute__((unused,noreturn)) static void _wt_throw(char *msg) {\n"
              "    _wind_cb_check_throw(_wt_depth);\n"
              "    _wt_msg = msg ? msg : \"\";\n"
              "    if (_wt_depth) {\n"
              "        int index = --_wt_depth;\n"
              "        wind_str_unwind(_wt_state[index]);\n"
              "        longjmp(_wt_jb[index], 1);\n"
              "    }\n"
              "    fprintf(stderr, \"uncaught: %s\\n\", _wt_msg); exit(1);\n"
              "}\n\n", out);
    } else {

    fputs("#include <gc.h>\n"
          "#define wind_str_alloc malloc\n"
          "#define WIND_GROW(p,used,n) realloc((p),(n))\n"
          "#define malloc(n)    GC_MALLOC(n)\n"
          "#define calloc(n,m)  GC_MALLOC((size_t)(n)*(size_t)(m))\n"
          "#define realloc(p,n) GC_REALLOC((p),(n))\n"
          "#define free(p)      ((void)(p))\n\n", out);

    fputs("#include <setjmp.h>\n"
          "static jmp_buf _wt_jb[32]; static int _wt_depth = 0;\n"
          "static const char *_wt_msg = \"\";\n"
          "typedef struct {int index;} _wt_frame;\n"
          "__attribute__((unused)) static void _wt_leave(_wt_frame *frame) {\n"
          "    if (_wt_depth == frame->index + 1) --_wt_depth;\n"
          "}\n"
          "__attribute__((unused)) static void _wt_throw(const char *m){\n"
          "    _wind_cb_check_throw(_wt_depth);\n"
          "    _wt_msg = m ? m : \"\";\n"
          "    if (_wt_depth > 0) longjmp(_wt_jb[--_wt_depth], 1);\n"
          "    fprintf(stderr, \"uncaught: %s\\n\", _wt_msg); exit(1);\n}\n\n", out);
    }

    fputs("__attribute__((unused)) static char *wstr_cat(const char *a, const char *b){\n"
          "    size_t la=strlen(a), lb=strlen(b);\n"
          "    char *r=wind_str_alloc(la+lb+1); memcpy(r,a,la); memcpy(r+la,b,lb+1); return r;\n}\n"
          "__attribute__((unused)) static char *wstr_build(const char *fmt, ...){\n"
          "    va_list a, b; va_start(a, fmt); va_copy(b, a);\n"
          "    int n = vsnprintf(NULL, 0, fmt, a); va_end(a);\n"
          "    char *r = wind_str_alloc((size_t)n + 1); vsnprintf(r, (size_t)n + 1, fmt, b); va_end(b);\n"
          "    return r;\n}\n"
          "__attribute__((unused)) static char *wstr_from_int(long v){\n"
          "    char t[32]; int n = snprintf(t, sizeof t, \"%ld\", v);\n"
          "    char *r = wind_str_alloc((size_t)n + 1); memcpy(r, t, (size_t)n + 1); return r;\n}\n"
          "__attribute__((unused)) static char *wstr_from_frac(double v){\n"
          "    char t[64]; int n = snprintf(t, sizeof t, \"%g\", v);\n"
          "    char *r = wind_str_alloc((size_t)n + 1); memcpy(r, t, (size_t)n + 1); return r;\n}\n"
          "__attribute__((unused)) static long   wstr_to_int(const char *s){ return strtol(s, NULL, 10); }\n"
          "__attribute__((unused)) static double wstr_to_frac(const char *s){ return strtod(s, NULL); }\n\n", out);

    if (!g_gc_strings) {
    fputs("__attribute__((unused)) static char *wstr_at(const char *s, int i){\n"
          "    if(!s || i < 0 || (size_t)i >= strlen(s)){ fprintf(stderr, \"str index %d out of range\\n\", i); exit(1); }\n"
          "    char *r = malloc(2); r[0] = s[i]; r[1] = 0; return r; }\n\n", out);

    fputs("typedef struct { void *data; int len; int cap; int esz; } _wl;\n"
          "__attribute__((unused)) static _wl *_wl_new(int esz){\n"
          "    _wl *l=malloc(sizeof *l); l->data=NULL; l->len=0; l->cap=0; l->esz=esz; return l; }\n"
          "__attribute__((unused)) static void _wl_grow(_wl *l){\n"
          "    if(l->len<l->cap) return; int nc=l->cap?l->cap*2:4;\n"
          "    l->data=realloc(l->data,(size_t)nc*l->esz); l->cap=nc; }\n"
          "__attribute__((unused)) static void _wl_oob(_wl *l,int i){\n"
          "    if(i<0||i>=l->len){ fprintf(stderr,\"list index %d out of range (len=%d)\\n\",i,l->len); exit(1);} }\n"
          "__attribute__((unused)) static void _wl_push_int(_wl *l,int v){ _wl_grow(l); ((int*)l->data)[l->len++]=v; }\n"
          "__attribute__((unused)) static void _wl_push_frac(_wl *l,double v){ _wl_grow(l); ((double*)l->data)[l->len++]=v; }\n"
          "__attribute__((unused)) static void _wl_push_str(_wl *l,char *v){ _wl_grow(l); ((char**)l->data)[l->len++]=v; }\n"
          "__attribute__((unused)) static int    _wl_get_int(_wl *l,int i){ _wl_oob(l,i); return ((int*)l->data)[i]; }\n"
          "__attribute__((unused)) static double _wl_get_frac(_wl *l,int i){ _wl_oob(l,i); return ((double*)l->data)[i]; }\n"
          "__attribute__((unused)) static char  *_wl_get_str(_wl *l,int i){ _wl_oob(l,i); return ((char**)l->data)[i]; }\n"
          "__attribute__((unused)) static void _wl_set_int(_wl *l,int i,int v){ _wl_oob(l,i); ((int*)l->data)[i]=v; }\n"
          "__attribute__((unused)) static void _wl_set_frac(_wl *l,int i,double v){ _wl_oob(l,i); ((double*)l->data)[i]=v; }\n"
          "__attribute__((unused)) static void _wl_set_str(_wl *l,int i,char *v){ _wl_oob(l,i); ((char**)l->data)[i]=v; }\n"
          "__attribute__((unused)) static int  _wl_len(_wl *l){ return l->len; }\n"
          "__attribute__((unused)) static void _wl_pop(_wl *l){ if(l->len>0) l->len--; }\n\n", out);

    fputs("typedef struct _wde { struct _wde *next; uint64_t key; uint64_t val; } _wde;\n"
          "typedef struct { _wde **b; int nb; int count; int ks; } _wd;\n"
          "__attribute__((unused)) static char *wstr_dup(const char *s){ size_t n=strlen(s)+1; char *r=malloc(n); memcpy(r,s,n); return r; }\n"
          "__attribute__((unused)) static uint64_t _wd_packf(double d){ uint64_t u; memcpy(&u,&d,8); return u; }\n"
          "__attribute__((unused)) static double _wd_unpackf(uint64_t u){ double d; memcpy(&d,&u,8); return d; }\n"
          "__attribute__((unused)) static _wd *_wd_new(int ks){ _wd *d=malloc(sizeof *d); d->nb=16; d->b=calloc((size_t)d->nb,sizeof(_wde*)); d->count=0; d->ks=ks; return d; }\n"
          "__attribute__((unused)) static uint64_t _wd_h(_wd *d,uint64_t k){ if(d->ks){ const char*s=(const char*)(uintptr_t)k; uint64_t h=1469598103934665603ULL; while(*s){ h^=(unsigned char)*s++; h*=1099511628211ULL; } return h; } return k*1099511628211ULL+1234567ULL; }\n"
          "__attribute__((unused)) static int _wd_eq(_wd *d,uint64_t a,uint64_t b){ if(d->ks) return strcmp((const char*)(uintptr_t)a,(const char*)(uintptr_t)b)==0; return a==b; }\n"
          "__attribute__((unused)) static void _wd_set(_wd *d,uint64_t k,uint64_t v){ uint64_t i=_wd_h(d,k)%(uint64_t)d->nb; for(_wde*e=d->b[i];e;e=e->next) if(_wd_eq(d,e->key,k)){ e->val=v; return; } _wde*e=malloc(sizeof*e); e->key=k; e->val=v; e->next=d->b[i]; d->b[i]=e; d->count++; }\n"
          "__attribute__((unused)) static uint64_t _wd_get(_wd *d,uint64_t k){ uint64_t i=_wd_h(d,k)%(uint64_t)d->nb; for(_wde*e=d->b[i];e;e=e->next) if(_wd_eq(d,e->key,k)) return e->val; fprintf(stderr,\"dict: key not found\\n\"); exit(1); }\n"
          "__attribute__((unused)) static int _wd_has(_wd *d,uint64_t k){ uint64_t i=_wd_h(d,k)%(uint64_t)d->nb; for(_wde*e=d->b[i];e;e=e->next) if(_wd_eq(d,e->key,k)) return 1; return 0; }\n"
          "__attribute__((unused)) static int _wd_len(_wd *d){ return d->count; }\n\n", out);

    }

    fputs("__attribute__((unused)) static long _wtime_now(void){ return (long)time(NULL); }\n"
          "__attribute__((unused)) static double _wtime_clock(void){\n"
          "    struct timespec ts; clock_gettime(CLOCK_MONOTONIC,&ts);\n"
          "    return (double)ts.tv_sec + (double)ts.tv_nsec/1e9; }\n"
          "__attribute__((unused)) static void _wtime_sleep(double s){\n"
          "    struct timespec ts; ts.tv_sec=(time_t)s; ts.tv_nsec=(long)((s-(double)ts.tv_sec)*1e9);\n"
          "    nanosleep(&ts,NULL); }\n\n", out);

    fputs("__attribute__((unused)) static char *_wf_read(const char *path){\n"
          "    FILE *f=fopen(path,\"rb\"); if(!f){ fprintf(stderr,\"file.read: cannot open %s\\n\",path); exit(1);} \n"
          "    fseek(f,0,SEEK_END); long sz=ftell(f); fseek(f,0,SEEK_SET); if(sz<0) sz=0;\n"
          "    char *b=wind_str_alloc((size_t)sz+1); size_t g=fread(b,1,(size_t)sz,f); b[g]=0; fclose(f); return b; }\n"
          "__attribute__((unused)) static void _wf_write(const char *path,const char *t){\n"
          "    FILE *f=fopen(path,\"w\"); if(!f){ fprintf(stderr,\"file.write: cannot open %s\\n\",path); exit(1);} if(t) fputs(t,f); fclose(f); }\n"
          "__attribute__((unused)) static void _wf_append(const char *path,const char *t){\n"
          "    FILE *f=fopen(path,\"a\"); if(!f){ fprintf(stderr,\"file.append: cannot open %s\\n\",path); exit(1);} if(t) fputs(t,f); fclose(f); }\n"
          "__attribute__((unused)) static int _wf_exists(const char *path){\n"
          "    FILE *f=fopen(path,\"r\"); if(f){ fclose(f); return 1;} return 0; }\n\n", out);

    fputs(
      "typedef enum { WJ_NUL,WJ_BOO,WJ_INT,WJ_FRC,WJ_STR,WJ_ARR,WJ_OBJ } _wjt;\n"
      "typedef struct _wj { _wjt t; long i; double f; char *s; struct _wj **el; char **ky; int n; } _wj;\n", out);
    if (g_gc_strings) {
        fputs("static void _wj_trace(const void *data, WindGcVisit visit, void *context) {\n"
              "    const _wj *j = data;\n"
              "    visit(context, j->s); visit(context, j->el); visit(context, j->ky);\n"
              "    for (int i = 0; i < j->n; i++) {\n"
              "        visit(context, j->el[i]);\n"
              "        if (j->ky) visit(context, j->ky[i]);\n"
              "    }\n"
              "}\n"
              "__attribute__((unused)) static void _wj_trace_slots(const volatile void *data, size_t n, WindGcVisit visit, void *context) {\n"
              "    _wj *const volatile *slots = data;\n"
              "    for (size_t i = 0; i < n; i++) visit(context, slots[i]);\n"
              "}\n"
              "#define WIND_JSON_NEW() wind_str_alloc_traced(sizeof(_wj), _wj_trace)\n", out);
    } else {
        fputs("#define WIND_JSON_NEW() malloc(sizeof(_wj))\n", out);
    }
    fputs(
      "static _wj *_wj_pv(const char **p);\n"
      "__attribute__((unused)) static _wj *_wj_mk(_wjt t){ _wj *j=WIND_JSON_NEW(); *j=(_wj){.t=t}; return j; }\n"
      "__attribute__((unused)) static void _wj_ws(const char **p){ while(**p==' '||**p=='\\t'||**p=='\\n'||**p=='\\r') (*p)++; }\n"
      "__attribute__((unused)) static char *_wj_pstr(const char **p){\n"
      "    (*p)++; size_t cap=16,n=0; char *b=wind_str_alloc(cap);\n"
      "    while(**p && **p!='\"'){ char c=**p;\n"
      "        if(c=='\\\\'){ (*p)++; char e=**p; switch(e){ case 'n':c='\\n';break; case 't':c='\\t';break; case 'r':c='\\r';break; default:c=e; } }\n"
      "        if(n+1>=cap){ cap*=2; b=WIND_GROW(b,n,cap); }\n"
      "        b[n++]=c; (*p)++; }\n"
      "    if(**p=='\"') (*p)++;\n"
      "    b[n]=0; return b; }\n"
      "__attribute__((unused)) static _wj *_wj_pv(const char **p){ _wj_ws(p); char c=**p;\n"
      "    if(c=='\"'){ _wj *j=_wj_mk(WJ_STR); j->s=_wj_pstr(p); return j; }\n"
      "    if(c=='{'){ (*p)++; _wj *j=_wj_mk(WJ_OBJ); _wj_ws(p); if(**p=='}'){ (*p)++; return j; }\n"
      "        int cap=4; j->ky=wind_str_alloc((size_t)cap*sizeof(char*)); j->el=wind_str_alloc((size_t)cap*sizeof(_wj*));\n"
      "        for(;;){ _wj_ws(p); char *k=_wj_pstr(p); _wj_ws(p); if(**p==':')(*p)++; _wj *v=_wj_pv(p);\n"
      "            if(j->n>=cap){ cap*=2; j->ky=WIND_GROW(j->ky,(size_t)j->n*sizeof(char*),(size_t)cap*sizeof(char*)); j->el=WIND_GROW(j->el,(size_t)j->n*sizeof(_wj*),(size_t)cap*sizeof(_wj*)); }\n"
      "            j->ky[j->n]=k; j->el[j->n]=v; j->n++; _wj_ws(p);\n"
      "            if(**p==','){ (*p)++; continue; } if(**p=='}') (*p)++; break; }\n"
      "        return j; }\n"
      "    if(c=='['){ (*p)++; _wj *j=_wj_mk(WJ_ARR); _wj_ws(p); if(**p==']'){ (*p)++; return j; }\n"
      "        int cap=4; j->el=wind_str_alloc((size_t)cap*sizeof(_wj*));\n"
      "        for(;;){ _wj *v=_wj_pv(p);\n"
      "            if(j->n>=cap){ cap*=2; j->el=WIND_GROW(j->el,(size_t)j->n*sizeof(_wj*),(size_t)cap*sizeof(_wj*)); }\n"
      "            j->el[j->n++]=v; _wj_ws(p);\n"
      "            if(**p==','){ (*p)++; continue; } if(**p==']') (*p)++; break; }\n"
      "        return j; }\n"
      "    if(c=='t'){ *p+=4; _wj *j=_wj_mk(WJ_BOO); j->i=1; return j; }\n"
      "    if(c=='f'){ *p+=5; _wj *j=_wj_mk(WJ_BOO); j->i=0; return j; }\n"
      "    if(c=='n'){ *p+=4; return _wj_mk(WJ_NUL); }\n"
      "    char *end; double d=strtod(*p,&end); int isf=0;\n"
      "    for(const char *q=*p;q<end;q++) if(*q=='.'||*q=='e'||*q=='E') isf=1;\n"
      "    _wj *j; if(isf){ j=_wj_mk(WJ_FRC); j->f=d; } else { j=_wj_mk(WJ_INT); j->i=(long)d; }\n"
      "    *p=end; return j; }\n"
      "__attribute__((unused)) static _wj *_wj_parse(const char *s){ const char *p=s; return _wj_pv(&p); }\n", out);
    fputs(
      "__attribute__((unused)) static _wj _wj_nul_s = { WJ_NUL,0,0,0,0,0,0 };\n"
      "__attribute__((unused)) static _wj *_wj_get(_wj *j,const char *k){ if(j&&j->t==WJ_OBJ) for(int i=0;i<j->n;i++) if(!strcmp(j->ky[i],k)) return j->el[i]; return &_wj_nul_s; }\n"
      "__attribute__((unused)) static _wj *_wj_at(_wj *j,int i){ if(j&&j->t==WJ_ARR&&i>=0&&i<j->n) return j->el[i]; return &_wj_nul_s; }\n"
      "__attribute__((unused)) static int _wj_has(_wj *j,const char *k){ if(j&&j->t==WJ_OBJ) for(int i=0;i<j->n;i++) if(!strcmp(j->ky[i],k)) return 1; return 0; }\n"
      "__attribute__((unused)) static long _wj_int(_wj *j){ if(!j) return 0; switch(j->t){ case WJ_INT: case WJ_BOO: return j->i; case WJ_FRC: return (long)j->f; case WJ_STR: return strtol(j->s,0,10); default: return 0; } }\n"
      "__attribute__((unused)) static double _wj_frac(_wj *j){ if(!j) return 0; switch(j->t){ case WJ_FRC: return j->f; case WJ_INT: case WJ_BOO: return (double)j->i; case WJ_STR: return strtod(j->s,0); default: return 0; } }\n"
      "__attribute__((unused)) static int _wj_bool(_wj *j){ if(!j) return 0; switch(j->t){ case WJ_BOO: case WJ_INT: return j->i!=0; case WJ_NUL: return 0; default: return 1; } }\n"
      "__attribute__((unused)) static int _wj_len(_wj *j){ if(!j) return 0; if(j->t==WJ_ARR||j->t==WJ_OBJ) return j->n; if(j->t==WJ_STR) return (int)strlen(j->s); return 0; }\n"
      "__attribute__((unused)) static char *_wj_type(_wj *j){ static const char *nm[]={\"null\",\"bool\",\"int\",\"frac\",\"str\",\"array\",\"object\"}; return (char*)(j?nm[j->t]:\"null\"); }\n", out);
    fputs(
      "typedef struct { char *p; size_t n,cap; } _wjb;\n"
      "__attribute__((unused)) static void _wjb_ch(_wjb *b,char c){ if(b->n+1>=b->cap){ b->cap=b->cap?b->cap*2:32; b->p=WIND_GROW(b->p,b->n,b->cap); } b->p[b->n++]=c; }\n"
      "__attribute__((unused)) static void _wjb_s(_wjb *b,const char *s){ while(*s) _wjb_ch(b,*s++); }\n"
      "__attribute__((unused)) static void _wjb_q(_wjb *b,const char *s){ _wjb_ch(b,'\"'); for(;*s;s++){ unsigned char c=(unsigned char)*s; switch(c){ case '\"': _wjb_s(b,\"\\\\\\\"\"); break; case '\\\\': _wjb_s(b,\"\\\\\\\\\"); break; case '\\n': _wjb_s(b,\"\\\\n\"); break; case '\\t': _wjb_s(b,\"\\\\t\"); break; case '\\r': _wjb_s(b,\"\\\\r\"); break; default: _wjb_ch(b,(char)c); } } _wjb_ch(b,'\"'); }\n"
      "__attribute__((unused)) static void _wj_enc(_wjb *b,_wj *j){ char t[64]; if(!j){ _wjb_s(b,\"null\"); return; }\n"
      "    switch(j->t){ case WJ_NUL: _wjb_s(b,\"null\"); break; case WJ_BOO: _wjb_s(b,j->i?\"true\":\"false\"); break;\n"
      "        case WJ_INT: snprintf(t,sizeof t,\"%ld\",j->i); _wjb_s(b,t); break;\n"
      "        case WJ_FRC: snprintf(t,sizeof t,\"%g\",j->f); _wjb_s(b,t); break;\n"
      "        case WJ_STR: _wjb_q(b,j->s); break;\n"
      "        case WJ_ARR: _wjb_ch(b,'['); for(int i=0;i<j->n;i++){ if(i)_wjb_ch(b,','); _wj_enc(b,j->el[i]); } _wjb_ch(b,']'); break;\n"
      "        case WJ_OBJ: _wjb_ch(b,'{'); for(int i=0;i<j->n;i++){ if(i)_wjb_ch(b,','); _wjb_q(b,j->ky[i]); _wjb_ch(b,':'); _wj_enc(b,j->el[i]); } _wjb_ch(b,'}'); break; } }\n"
      "__attribute__((unused)) static char *_wj_encode(_wj *j){ _wjb b={0,0,0}; _wj_enc(&b,j); _wjb_ch(&b,0); return b.p; }\n"
      "__attribute__((unused)) static char *_wj_str(_wj *j){ if(!j) return wstr_dup(\"\"); switch(j->t){ case WJ_STR: return j->s; case WJ_INT: return wstr_from_int(j->i); case WJ_BOO: return wstr_dup(j->i?\"true\":\"false\"); case WJ_FRC: return wstr_from_frac(j->f); case WJ_NUL: return wstr_dup(\"null\"); default: return _wj_encode(j); } }\n", out);
    fputs(
      "__attribute__((unused)) static char *_wj_enc_dict_str(_wd *d){ _wjb b={0,0,0}; _wjb_ch(&b,'{'); int f=1; for(int i=0;i<d->nb;i++) for(_wde *e=d->b[i];e;e=e->next){ if(!f)_wjb_ch(&b,','); f=0; _wjb_q(&b,(char*)(uintptr_t)e->key); _wjb_ch(&b,':'); _wjb_q(&b,(char*)(uintptr_t)e->val); } _wjb_ch(&b,'}'); _wjb_ch(&b,0); return b.p; }\n"
      "__attribute__((unused)) static char *_wj_enc_dict_int(_wd *d){ _wjb b={0,0,0}; char t[32]; _wjb_ch(&b,'{'); int f=1; for(int i=0;i<d->nb;i++) for(_wde *e=d->b[i];e;e=e->next){ if(!f)_wjb_ch(&b,','); f=0; _wjb_q(&b,(char*)(uintptr_t)e->key); _wjb_ch(&b,':'); snprintf(t,sizeof t,\"%d\",(int)e->val); _wjb_s(&b,t); } _wjb_ch(&b,'}'); _wjb_ch(&b,0); return b.p; }\n"
      "__attribute__((unused)) static char *_wj_enc_dict_frac(_wd *d){ _wjb b={0,0,0}; char t[64]; _wjb_ch(&b,'{'); int f=1; for(int i=0;i<d->nb;i++) for(_wde *e=d->b[i];e;e=e->next){ if(!f)_wjb_ch(&b,','); f=0; _wjb_q(&b,(char*)(uintptr_t)e->key); _wjb_ch(&b,':'); snprintf(t,sizeof t,\"%g\",_wd_unpackf(e->val)); _wjb_s(&b,t); } _wjb_ch(&b,'}'); _wjb_ch(&b,0); return b.p; }\n"
      "__attribute__((unused)) static char *_wj_enc_list_int(_wl *l){ _wjb b={0,0,0}; char t[32]; _wjb_ch(&b,'['); for(int i=0;i<l->len;i++){ if(i)_wjb_ch(&b,','); snprintf(t,sizeof t,\"%d\",((int*)l->data)[i]); _wjb_s(&b,t); } _wjb_ch(&b,']'); _wjb_ch(&b,0); return b.p; }\n"
      "__attribute__((unused)) static char *_wj_enc_list_frac(_wl *l){ _wjb b={0,0,0}; char t[64]; _wjb_ch(&b,'['); for(int i=0;i<l->len;i++){ if(i)_wjb_ch(&b,','); snprintf(t,sizeof t,\"%g\",((double*)l->data)[i]); _wjb_s(&b,t); } _wjb_ch(&b,']'); _wjb_ch(&b,0); return b.p; }\n"
      "__attribute__((unused)) static char *_wj_enc_list_str(_wl *l){ _wjb b={0,0,0}; _wjb_ch(&b,'['); for(int i=0;i<l->len;i++){ if(i)_wjb_ch(&b,','); _wjb_q(&b,((char**)l->data)[i]); } _wjb_ch(&b,']'); _wjb_ch(&b,0); return b.p; }\n\n", out);

    fputs(
      "#ifdef _WIN32\n"
      "#include <winsock2.h>\n#include <ws2tcpip.h>\n"
      "#include <windows.h>\n"
      "#ifndef _SSIZE_T_DEFINED\n#define _SSIZE_T_DEFINED\ntypedef long long ssize_t;\n#endif\n"
      "static int _wsa_ready=0;\n"
      "static void _wsa_init(void){ if(!_wsa_ready){ WSADATA _w; WSAStartup(MAKEWORD(2,2),&_w); _wsa_ready=1; } }\n"
      "#define close closesocket\n"
      "#define read(f,b,n) recv((f),(char*)(b),(int)(n),0)\n"
      "#define write(f,b,n) send((f),(const char*)(b),(int)(n),0)\n"
      "#else\n"
      "#include <sys/socket.h>\n#include <netinet/in.h>\n#include <arpa/inet.h>\n#include <netdb.h>\n#include <unistd.h>\n"
      "static void _wsa_init(void){}\n"
      "#endif\n"
      "__attribute__((unused)) static char *_wh_req(const char *method,const char *url,const char *body){\n"
      "    _wsa_init();\n"
      "    const char *u=url; if(!strncmp(u,\"http://\",7)) u+=7;\n"
      "    char host[256]; int port=80; char path[1024];\n"
      "    const char *slash=strchr(u,'/'); const char *hostend=slash?slash:(u+strlen(u));\n"
      "    const char *colon=memchr(u,':',(size_t)(hostend-u));\n"
      "    size_t hl=(size_t)((colon?colon:hostend)-u); if(hl>=sizeof host) hl=sizeof host-1;\n"
      "    memcpy(host,u,hl); host[hl]=0; if(colon) port=atoi(colon+1);\n"
      "    if(slash) snprintf(path,sizeof path,\"%s\",slash); else { path[0]='/'; path[1]=0; }\n"
      "    struct addrinfo hints; memset(&hints,0,sizeof hints); hints.ai_family=AF_INET; hints.ai_socktype=SOCK_STREAM;\n"
      "    char ps[16]; snprintf(ps,sizeof ps,\"%d\",port); struct addrinfo *res;\n"
      "    if(getaddrinfo(host,ps,&hints,&res)){ fprintf(stderr,\"http: cannot resolve %s\\n\",host); exit(1); }\n"
      "    int fd=socket(res->ai_family,res->ai_socktype,res->ai_protocol);\n"
      "    if(fd<0||connect(fd,res->ai_addr,res->ai_addrlen)){ fprintf(stderr,\"http: cannot connect %s:%d\\n\",host,port); exit(1); }\n"
      "    freeaddrinfo(res);\n"
      "    _wjb rq={0,0,0}; _wjb_s(&rq,method); _wjb_ch(&rq,' '); _wjb_s(&rq,path);\n"
      "    _wjb_s(&rq,\" HTTP/1.0\\r\\nHost: \"); _wjb_s(&rq,host); _wjb_s(&rq,\"\\r\\nConnection: close\\r\\n\");\n"
      "    if(body){ char cl[96]; snprintf(cl,sizeof cl,\"Content-Type: application/json\\r\\nContent-Length: %zu\\r\\n\",strlen(body)); _wjb_s(&rq,cl); }\n"
      "    _wjb_s(&rq,\"\\r\\n\"); if(body) _wjb_s(&rq,body); _wjb_ch(&rq,0);\n"
      "    size_t total=rq.n-1,sent=0; while(sent<total){ ssize_t w=write(fd,rq.p+sent,total-sent); if(w<=0) break; sent+=(size_t)w; }\n"
      "    _wjb rs={0,0,0}; char buf[4096]; ssize_t r;\n"
      "    while((r=read(fd,buf,sizeof buf))>0) for(ssize_t i=0;i<r;i++) _wjb_ch(&rs,buf[i]);\n"
      "    close(fd); _wjb_ch(&rs,0); if(!rs.p) return wstr_dup(\"\");\n"
      "    char *sep=strstr(rs.p,\"\\r\\n\\r\\n\"); return wstr_dup(sep?sep+4:rs.p); }\n"
      "__attribute__((unused)) static char *_wh_get(const char *url){ return _wh_req(\"GET\",url,0); }\n"
      "__attribute__((unused)) static char *_wh_post(const char *url,const char *body){ return _wh_req(\"POST\",url,body); }\n", out);
    fputs(
      "__attribute__((unused)) static int _wh_listen(int port){\n"
      "    _wsa_init();\n"
      "    int sfd=socket(AF_INET,SOCK_STREAM,0); if(sfd<0){ perror(\"socket\"); exit(1); }\n"
      "    int yes=1; setsockopt(sfd,SOL_SOCKET,SO_REUSEADDR,(char*)&yes,(int)sizeof yes);\n"
      "    struct sockaddr_in addr; memset(&addr,0,sizeof addr);\n"
      "    addr.sin_family=AF_INET; addr.sin_addr.s_addr=INADDR_ANY; addr.sin_port=htons((unsigned short)port);\n"
      "    if(bind(sfd,(struct sockaddr*)&addr,sizeof addr)<0){ fprintf(stderr,\"http.serve: cannot bind port %d\\n\",port); exit(1); }\n"
      "    if(listen(sfd,16)<0){ perror(\"listen\"); exit(1); }\n"
      "    fprintf(stderr,\"http.serve: listening on port %d\\n\",port); return sfd; }\n"
      "__attribute__((unused)) static int _wh_accept(int sfd,char *path,size_t cap){\n"
      "    int cfd=accept(sfd,0,0); if(cfd<0) return -1;\n"
      "    char req[8192]; ssize_t n=read(cfd,req,sizeof req-1); if(n<0) n=0; req[n]=0;\n"
      "    path[0]='/'; path[1]=0; char *sp=strchr(req,' ');\n"
      "    if(sp){ char *sp2=strchr(sp+1,' '); if(sp2){ size_t pl=(size_t)(sp2-sp-1); if(pl>=cap) pl=cap-1; memcpy(path,sp+1,pl); path[pl]=0; } }\n"
      "    return cfd; }\n"
      "__attribute__((unused)) static void _wh_respond(int cfd,const char *body){\n"
      "    if(!body) body=\"\";\n"
      "    char hdr[256]; int hn=snprintf(hdr,sizeof hdr,\"HTTP/1.1 200 OK\\r\\nContent-Type: text/html; charset=utf-8\\r\\nContent-Length: %zu\\r\\nConnection: close\\r\\n\\r\\n\",strlen(body));\n"
      "    if(write(cfd,hdr,(size_t)hn)>=0){ size_t bl=strlen(body),off=0; while(off<bl){ ssize_t ww=write(cfd,body+off,bl-off); if(ww<=0) break; off+=(size_t)ww; } }\n"
      "    close(cfd); }\n\n", out);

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

    for (int i = 0; i < p->body.n; i++)
        if (p->body.items[i]->kind == ST_FUNC) {
            cg_at(p->body.items[i]);
            emit_func_signature(out, p->body.items[i]); fputs(";\n", out);
        }
    if (cg_has_callbacks) {
        if (cg_has_retained) subscription_index(NULL, out);
        int id = 0;
        for (int i = 0; i < p->body.n; i++) {
            const Stmt *s = p->body.items[i];
            if (s->kind != ST_FUNC) continue;
            emit_callback(out, s, id, 0);
            if (cg_has_retained) emit_callback(out, s, id, 1);
            id++;
        }
    }
    fputs("\n", out);

    for (int i = 0; i < p->body.n; i++) {
        Stmt *s = p->body.items[i];
        if (s->kind != ST_VAR_DECL || !s->as.decl.is_global) continue;
        cg_at(s);
        const DeclType *dt = &s->as.decl.dtype;
        if (dt->kind == DT_ARRAY) {
            fprintf(out, "%s %s[%" PRId64 "];\n",
                    ctype(wt_base(dt->base)), s->as.decl.name, array_size(dt->array_size));
        } else if (dt->kind == DT_LIST || dt->kind == DT_DICT) {
            fprintf(out, "%s *%s;\n", dt->kind == DT_LIST ? "_wl" : "_wd", s->as.decl.name);
        } else {
            WType t = (dt->kind == DT_INFER) ? infer(s->as.decl.init) : wt_base(dt->base);
            fprintf(out, "%s %s%s;\n", ctype(t), s->as.decl.name,
                    t == WT_STR ? " = \"\"" : "");
        }
    }
    fputs("\n", out);

    for (int i = 0; i < p->body.n; i++)
        if (p->body.items[i]->kind == ST_FUNC) emit_func(out, p->body.items[i]);

    fputs("int main(void) {\n", out);
    if (!g_gc_strings) fputs("    GC_INIT();\n", out);
    fputs("#ifdef _WIN32\n", out);
    fputs("    SetConsoleOutputCP(65001);\n", out);
    fputs("#endif\n", out);
    g_nloc = 0;
    g_in_main = 1;
    g_volatile = block_has_try(&p->body);
    if (g_gc_strings) {
        emit_gc_root(out, "_wt_msg", 1);
        for (int i = 0; i < g_nglob; i++) {
            VType type = g_glob[i].vt;
            if (type.ck == CK_SCALAR && type.elem == WT_STR)
                emit_gc_root(out, g_glob[i].name, 1);
            else if (type.ck == CK_SCALAR && type.elem == WT_JSON)
                emit_gc_json_root(out, g_glob[i].name, 1);
            else
                emit_gc_collection_root(out, g_glob[i].name, type, 1);
        }
    }
    for (int i = 0; i < p->body.n; i++) {
        Stmt *s = p->body.items[i];
        if (s->kind != ST_VAR_DECL || !s->as.decl.is_global) continue;
        cg_at(s);
        const DeclType *dt = &s->as.decl.dtype;
        if (dt->kind == DT_LIST) {
            WType el = wt_base(dt->base);
            fprintf(out, "    %s = _wl_new(sizeof(%s)", s->as.decl.name, ctype(el));
            if (g_gc_strings) fprintf(out, ", %d", el == WT_STR);
            fputs(");\n", out);
            emit_list_items(out, s, s->as.decl.name, el, 1);
            emit_gc_checkpoint(out, 1);
        } else if (dt->kind == DT_DICT) {
            WType key = wt_base(dt->key), value = wt_base(dt->val);
            fprintf(out, "    %s = _wd_new(%d", s->as.decl.name, key == WT_STR);
            if (g_gc_strings) fprintf(out, ", %d", value == WT_STR);
            fputs(");\n", out);
            emit_dict_items(out, s, s->as.decl.name, key, value, 1);
            emit_gc_checkpoint(out, 1);
        } else if (s->as.decl.init) {
            indent(out, 1);
            fprintf(out, "%s = ", s->as.decl.name);
            WType type = dt->kind == DT_INFER ? infer(s->as.decl.init) : wt_base(dt->base);
            emit_initializer(out, s->as.decl.init, type);
            fputs(";\n", out);
            emit_gc_checkpoint(out, 1);
        }
    }
    for (int i = 0; i < p->body.n; i++) {
        Stmt *s = p->body.items[i];
        if (s->kind == ST_FUNC) continue;
        if (s->kind == ST_VAR_DECL && s->as.decl.is_global) continue;
        emit_stmt_at_checkpoint(out, s, 1);
    }
    if (g_gc_strings) fputs("    wind_str_destroy();\n", out);
    indent(out, 1); fputs("return 0;\n}\n", out);
    for (int i = 0; i < p->nc_imports; i++)
        wind_c_emit_checks(out, p->c_imports[i].binding, i);
    return diags->count == previous;
}
