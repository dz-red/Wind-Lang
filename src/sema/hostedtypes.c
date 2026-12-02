// SPDX-License-Identifier: GPL-3.0-only

#include <stdarg.h>
#include <stdlib.h>
#include <string.h>

#include "common/fixedint.h"
#include "sema/hostedtypes.h"

struct HostedTypes {
    const Program *program;
    const HostedNames *names;
    int has_records, nrecords, nresources;
    const WindCRecord *records[WT_C_RESOURCE_BASE - WT_C_RECORD_BASE];
    const WindCResource *resources[256];
};

HostedTypes *hosted_types_create(const Program *program, const HostedNames *names) {
    HostedTypes *types = calloc(1, sizeof *types);
    if (!types) { perror("calloc"); exit(1); }
    types->program = program;
    types->names = names;
    for (int i = 0; i < program->nc_imports; i++)
        if (program->c_imports[i].binding->auto_header) types->has_records = 1;
    return types;
}

void hosted_types_destroy(HostedTypes *types) {
    free(types);
}

static WType type_error(const HostedTypeQuery *q, const char *fmt, ...) {
    char message[256];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(message, sizeof message, fmt, ap);
    va_end(ap);
    wind_diag_emit(q->diags, &(WindDiagnostic){
        .code = WD_CODEGEN, .source = q->source, .primary = hosted_type_range(q), .message = message
    });
    return WT_ERROR;
}

const WindCRecord *hosted_record_type(const HostedTypes *types, WType type) {
    return type >= WT_C_RECORD_BASE && type < (WType)(WT_C_RECORD_BASE + types->nrecords)
        ? types->records[type - WT_C_RECORD_BASE] : NULL;
}

const char *hosted_type_name(const HostedTypes *types, WType type) {
    if (type >= WT_C_RESOURCE_BASE && type < (WType)(WT_C_RESOURCE_BASE + types->nresources))
        return wind_c_resource_name(types->resources[type - WT_C_RESOURCE_BASE]);
    const WindCRecord *record = hosted_record_type(types, type);
    if (record) return record->c_type;
    switch (type) {
        case WT_I32: return "i32";
        case WT_U32: return "u32";
        case WT_U8:  return "u8";
        case WT_INT: return "int";
        case WT_FRAC: return "frac";
        case WT_STR: return "str";
        case WT_BOOL: return "bool";
        case WT_JSON: return "json";
        case WT_VOID: return "void";
        default: return "unknown";
    }
}

WType hosted_native_return_type(const char *name) {
    static const char *const names[] = {
        "acos", "asin", "atan", "atan2", "ceil", "cos", "exp", "fabs", "floor",
        "fmod", "hypot", "log", "log10", "pow", "round", "sin", "sqrt", "tan"
    };
    for (size_t i = 0; i < sizeof names / sizeof *names; i++)
        if (!strcmp(names[i], name)) return WT_FRAC;
    return WT_UNKNOWN;
}

WType hosted_c_value_type(const HostedTypeQuery *q, TokenKind kind, const WindCRecord *record,
                         const WindCResource *resource) {
    HostedTypes *types = q->types;
    if (resource) {
        int i = 0;
        while (i < types->nresources && types->resources[i] != resource) i++;
        if (i == types->nresources) {
            if (i == (int)(sizeof types->resources / sizeof *types->resources))
                return type_error(q, "too many C resource types");
            types->resources[types->nresources++] = resource;
        }
        return (WType)(WT_C_RESOURCE_BASE + i);
    }
    if (!record) return hosted_base_type(kind);
    int i = 0;
    while (i < types->nrecords && types->records[i] != record) i++;
    if (i == types->nrecords) {
        if (i == (int)(sizeof types->records / sizeof *types->records))
            return type_error(q, "too many C record types");
        types->records[types->nrecords++] = record;
    }
    return (WType)(WT_C_RECORD_BASE + i);
}

int hosted_binding_function(const HostedTypeQuery *q, const Expr *callee, const WindCFunction **result) {
    *result = NULL;
    const Expr *receiver = callee->as.dot.obj;
    if (receiver->kind != EX_IDENT) return 1;
    const Program *program = q->types->program;
    const WindCModule *module = NULL;
    for (int i = 0; i < program->nc_imports; i++)
        if ((program->c_imports[i].hosted_visible & hosted_names_module_bit(q->types->names)) &&
            !strcmp(program->c_imports[i].name, receiver->as.ident)) {
            module = program->c_imports[i].binding;
            break;
        }
    if (!module) return 1;
    WindRange range = q->interpolation.line ? q->interpolation :
        (WindRange){.line = callee->line, .col = callee->col};
    unsigned before = q->diags->count;
    *result = wind_c_resolve(module, callee->as.dot.field, q->diags, q->source, range);
    if (*result) return 1;
    if (q->diags->count != before) return 0;
    char message[256], suggestion[128];
    snprintf(message, sizeof message, "C binding `%s` has no function `%.140s`",
             module->name, callee->as.dot.field);
    snprintf(suggestion, sizeof suggestion, "This binding provides `%s.%s()`.",
             module->name, module->functions[0].name);
    wind_diag_emit(q->diags, &(WindDiagnostic){
        .code = WD_C_IMPORT, .source = q->source, .primary = range,
        .message = message, .suggestions = suggestion
    });
    return 0;
}

VType hosted_typed_ref(const HostedTypeQuery *q, const char *name, WType prefix) {
    VType value;
    HostedRefStatus status = hosted_names_typed(q->types->names, name, prefix, &value);
    if (status == HOSTED_REF_BOUND) return value;
    const char *expected = hosted_type_name(q->types, prefix);
    if (status == HOSTED_REF_UNDECLARED)
        return vt_scalar(type_error(q, "typed reference '%s.%s': variable '%s' is not declared",
                                    expected, name, name));
    return vt_scalar(type_error(q, "typed reference '%s.%s': '%s' has %stype '%s'",
                                expected, name, name, value.ck == CK_SCALAR ? "" : "element ",
                                hosted_type_name(q->types, value.elem)));
}

VType hosted_collection_type(const HostedTypeQuery *q, const Expr *expr) {
    while (expr->kind == EX_GROUP) expr = expr->as.group.inner;
    if (expr->kind == EX_IDENT) return hosted_names_value(q->types->names, expr->as.ident);
    if (expr->kind == EX_TYPED) return hosted_typed_ref(q, expr->as.typed.name,
                                                        hosted_base_type(expr->as.typed.type));
    WType prefix = hosted_names_fixed_prefix(q->types->names, expr);
    if (hosted_is_fixed(prefix)) return hosted_typed_ref(q, expr->as.dot.field, prefix);
    return vt_scalar(WT_UNKNOWN);
}

int hosted_record_field(const HostedTypeQuery *q, const Expr *expr, WType *type) {
    if (!q->types->has_records) return 0;
    WType object = hosted_expr_type(q, expr->as.dot.obj, WT_UNKNOWN);
    if (object == WT_ERROR) return -1;
    const WindCRecord *record = hosted_record_type(q->types, object);
    if (!record) return 0;
    for (int i = 0; i < record->nfields; i++) {
        const WindCField *field = &record->fields[i];
        if (strcmp(field->name, expr->as.dot.field)) continue;
        *type = hosted_base_type(field->type);
        return 1;
    }
    type_error(q, "C record `%.110s` has no field `%.100s`", record->c_type, expr->as.dot.field);
    return -1;
}

static HostedLiteral contextual_literal(const HostedTypeQuery *q, const Expr *expr, WType expected) {
    const Expr *digits;
    int negative;
    if (!hosted_is_fixed(expected) || !wind_integer_literal(expr, &digits, &negative))
        return (HostedLiteral){HOSTED_LITERAL_NONE, 0};
    TokenKind token = expected == WT_I32 ? TK_TYPE_I32 : expected == WT_U32 ? TK_TYPE_U32 : TK_TYPE_U8;
    int64_t value;
    if (wind_integer_value(token, digits, negative, &value))
        return (HostedLiteral){HOSTED_LITERAL_FIXED, value};
    type_error(q, "integer literal does not fit in `%s`", hosted_type_name(q->types, expected));
    return (HostedLiteral){HOSTED_LITERAL_ERROR, 0};
}

HostedLiteral hosted_integer_literal(const HostedTypeQuery *q, const Expr *expr, WType expected) {
    HostedLiteral literal = contextual_literal(q, expr, expected);
    if (literal.kind != HOSTED_LITERAL_NONE) return literal;
    int negative = expr->kind == EX_UNARY && expr->as.unary.op == TK_MINUS;
    if (negative) {
        expr = expr->as.unary.e;
        while (expr->kind == EX_GROUP) expr = expr->as.group.inner;
    }
    if (expr->kind != EX_INT) return (HostedLiteral){HOSTED_LITERAL_NONE, 0};
    if (expr->integer.is_bool)
        return (HostedLiteral){HOSTED_LITERAL_INT, negative ? -expr->as.ival : expr->as.ival};
    int64_t value;
    if (wind_integer_value(TK_KW_INT, expr, negative, &value))
        return (HostedLiteral){HOSTED_LITERAL_INT, value};
    type_error(q, "integer literal does not fit in `int`");
    return (HostedLiteral){HOSTED_LITERAL_ERROR, 0};
}

static int is_integer_literal(const Expr *expr) {
    const Expr *digits;
    int negative;
    return wind_integer_literal(expr, &digits, &negative);
}

static WType binary_result(TokenKind op, WType left, WType right) {
    if (hosted_wrap_operator(op) && hosted_is_fixed(left)) return left;
    switch (op) {
        case TK_EQ: case TK_NEQ: case TK_LT: case TK_GT: case TK_LE: case TK_GE:
        case TK_AND: case TK_OR: return WT_BOOL;
        default: break;
    }
    if (op == TK_PLUS && (left == WT_STR || right == WT_STR)) return WT_STR;
    return left == WT_FRAC || right == WT_FRAC ? WT_FRAC : WT_INT;
}

HostedBinaryType hosted_binary_type(const HostedTypeQuery *q, const Expr *expr, WType expected) {
    TokenKind op = expr->as.binary.op;
    const Expr *left = expr->as.binary.l, *right = expr->as.binary.r;
    int logical = op == TK_AND || op == TK_OR;
    WType context = hosted_wrap_operator(op) ? expected : WT_UNKNOWN;
    HostedBinaryType result = {WT_ERROR, WT_UNKNOWN, WT_UNKNOWN};
    if (!logical && is_integer_literal(left) && !is_integer_literal(right)) {
        result.right = hosted_expr_type(q, right, context);
        if (result.right == WT_ERROR) return result;
        result.left = hosted_expr_type(q, left, result.right);
        if (result.left == WT_ERROR) return result;
    } else {
        result.left = hosted_expr_type(q, left, context);
        if (result.left == WT_ERROR) return result;
        result.right = hosted_expr_type(q, right, logical ? WT_UNKNOWN : result.left);
        if (result.right == WT_ERROR) return result;
    }
    result.type = binary_result(op, result.left, result.right);
    return result;
}

static WType scalar_part(VType value) {
    return value.ck == CK_SCALAR ? value.elem : WT_UNKNOWN;
}

static WType member_type(const HostedTypeQuery *q, const Expr *expr) {
    WType prefix = hosted_names_fixed_prefix(q->types->names, expr);
    if (hosted_is_fixed(prefix)) return scalar_part(hosted_typed_ref(q, expr->as.dot.field, prefix));
    WType field;
    int record = hosted_record_field(q, expr, &field);
    if (record < 0) return WT_ERROR;
    if (record) return field;
    VType object = hosted_collection_type(q, expr->as.dot.obj);
    if (object.elem == WT_ERROR) return WT_ERROR;
    if (!strcmp(expr->as.dot.field, "len") &&
        (object.ck == CK_LIST || object.ck == CK_DICT ||
         (object.ck == CK_SCALAR && object.elem == WT_STR))) return WT_INT;
    return WT_UNKNOWN;
}

WType hosted_scalar_conversion(const char *name) {
    if (!strcmp(name, "int")) return WT_INT;
    if (!strcmp(name, "frac")) return WT_FRAC;
    if (!strcmp(name, "str")) return WT_STR;
    if (!strcmp(name, "bool")) return WT_BOOL;
    return WT_UNKNOWN;
}

static WType identifier_call_type(const HostedTypeQuery *q, const char *name) {
    const HostedTypes *types = q->types;
    WType conversion = hosted_scalar_conversion(name);
    if (conversion != WT_UNKNOWN) return conversion;
    if (!strcmp(name, "len")) return WT_INT;
    if (!strcmp(name, "to_str")) return WT_STR;
    const Stmt *func = hosted_names_function(types->names, name);
    WType result = func ? hosted_base_type(func->as.func.ret) : WT_UNKNOWN;
    if (result != WT_UNKNOWN) return result;
    if (hosted_names_value(types->names, name).elem == WT_UNKNOWN) {
        WType cast = hosted_base_type(wind_fixed_integer_type(name));
        if (hosted_is_fixed(cast)) return cast;
    }
    WType native = hosted_native_return_type(name);
    return native != WT_UNKNOWN ? native : type_error(q, "unknown function '%s'", name);
}

static WType method_type(const HostedTypeQuery *q, const Expr *callee) {
    const WindCFunction *binding;
    if (!hosted_binding_function(q, callee, &binding)) return WT_ERROR;
    if (binding) return hosted_c_value_type(q, binding->result, binding->result_record, binding->result_resource);
    const Expr *receiver = callee->as.dot.obj;
    const char *method = callee->as.dot.field;
    if (receiver->kind == EX_IDENT) {
        const char *name = receiver->as.ident;
        if (!strcmp(name, "file")) {
            if (!strcmp(method, "read")) return WT_STR;
            if (!strcmp(method, "exists")) return WT_BOOL;
            return WT_VOID;
        }
        if (!strcmp(name, "time")) {
            if (!strcmp(method, "now")) return WT_INT;
            if (!strcmp(method, "clock")) return WT_FRAC;
            return WT_VOID;
        }
        if (!strcmp(name, "json")) {
            if (!strcmp(method, "parse") || !strcmp(method, "decode")) return WT_JSON;
            if (!strcmp(method, "encode")) return WT_STR;
            return WT_UNKNOWN;
        }
        if (!strcmp(name, "http")) {
            if (!strcmp(method, "get") || !strcmp(method, "post")) return WT_STR;
            return WT_UNKNOWN;
        }
    }
    WType object = hosted_expr_type(q, receiver, WT_UNKNOWN);
    if (object == WT_ERROR) return WT_ERROR;
    if (object == WT_JSON) {
        if (!strcmp(method, "get") || !strcmp(method, "at")) return WT_JSON;
        if (!strcmp(method, "str") || !strcmp(method, "type")) return WT_STR;
        if (!strcmp(method, "int") || !strcmp(method, "len")) return WT_INT;
        if (!strcmp(method, "frac")) return WT_FRAC;
        if (!strcmp(method, "bool") || !strcmp(method, "has")) return WT_BOOL;
        return WT_UNKNOWN;
    }
    WType conversion = hosted_scalar_conversion(method);
    if (conversion != WT_UNKNOWN && (hosted_is_integer(object) || object == WT_FRAC || object == WT_STR))
        return conversion;
    if (!strcmp(method, "len")) return WT_INT;
    if (!strcmp(method, "has")) return WT_BOOL;
    return WT_VOID;
}

WType hosted_expr_type(const HostedTypeQuery *q, const Expr *expr, WType expected) {
    if (!expr) return WT_UNKNOWN;
    HostedLiteral literal = contextual_literal(q, expr, expected);
    if (literal.kind == HOSTED_LITERAL_ERROR) return WT_ERROR;
    if (literal.kind == HOSTED_LITERAL_FIXED) return expected;
    switch (expr->kind) {
        case EX_INT: return expr->integer.is_bool ? WT_BOOL : WT_INT;
        case EX_FRAC: return WT_FRAC;
        case EX_STR: case EX_INTERP: return WT_STR;
        case EX_IDENT: case EX_TYPED:
            return scalar_part(hosted_collection_type(q, expr));
        case EX_GROUP: return hosted_expr_type(q, expr->as.group.inner, expected);
        case EX_LIST: return type_error(q, "expected a scalar value, found a list literal");
        case EX_UNARY: {
            WType type = hosted_expr_type(q, expr->as.unary.e, expected);
            return type == WT_BOOL ? WT_INT : type;
        }
        case EX_BINARY: return hosted_binary_type(q, expr, expected).type;
        case EX_INDEX: return hosted_collection_type(q, expr->as.index.coll).elem;
        case EX_DOT: return member_type(q, expr);
        case EX_CALL: {
            const Expr *callee = expr->as.call.callee;
            if (callee->kind == EX_DOT) return method_type(q, callee);
            if (callee->kind == EX_IDENT) return identifier_call_type(q, callee->as.ident);
            return WT_UNKNOWN;
        }
        default: return WT_UNKNOWN;
    }
}
