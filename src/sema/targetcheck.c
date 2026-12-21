// SPDX-License-Identifier: GPL-3.0-only

#include <string.h>
#include <stdlib.h>

#include "sema/targetcheck.h"
#include "common/fixedint.h"
#include "sema/signature.h"
#include "sema/nominal.h"
#include "modules/modules.h"
#include "sema/address.h"
#include "sema/defer.h"
#include "sema/expression.h"

typedef struct {
    const char *name;
    TypeId type;
    unsigned id;
    int depth, address_depth, is_const;
} ScalarLocal;

typedef struct {
    const Program *program;
    const WindSource *source;
    WindDiagnostics *diags;
    TypeId result;
    const Stmt *function;
    ScalarLocal locals[256];
    int nlocals;
    int depth;
    unsigned next_local;
    SymbolId symbol_base;
    int verify_addresses, defer_depth;
    const WindDeferPlan *defer_plan;
} TargetCheck;

static int target_has_value(const void *ctx, const char *name);

static WindRange at(int line, int col, int width) {
    return (WindRange){line, col, line, col + width};
}

static int unavailable(const TargetCheck *check, WindRange range, const char *message, const char *suggestion) {
    wind_diag_emit(check->diags, &(WindDiagnostic){
        .code = WD_TARGET_FEATURE, .source = check->source, .primary = range,
        .message = message, .suggestions = suggestion
    });
    return 0;
}

static TypeId type_error(const TargetCheck *check, WindRange range, const char *message) {
    wind_diag_emit(check->diags, &(WindDiagnostic){
        .code = WD_TARGET_TYPE, .source = check->source, .primary = range, .message = message
    });
    return WT_ERROR;
}

static int scalar(TypeId type) {
    return wind_is_integer(type);
}

static int pointer(TypeId type) {
    return wind_type_pointee(type) != WT_UNKNOWN;
}

static int value_type(TypeId type) {
    return scalar(type) || pointer(type);
}

static int carries_address(const Program *p, TypeId type) {
    if (pointer(type)) return 1;
    const WindStruct *s = wind_struct_by_id(p, type);
    if (s) for (int i = 0; i < s->nfields; i++)
        if (carries_address(p, s->fields[i].resolved)) return 1;
    return 0;
}

static int check_stmt_feature(const TargetCheck *check, const Stmt *stmt) {
    WindRange range = at(stmt->line, stmt->col, 1);
    switch (stmt->kind) {
        case ST_HTTP_SERVE:
            return unavailable(check, at(stmt->line, stmt->col, 4), "http.serve requires the hosted target", NULL);
        case ST_TRY: case ST_THROW:
            return unavailable(check, range, "exceptions require the hosted target", NULL);
        case ST_LOOP:
            return unavailable(check, range, "collection loops require the hosted target", NULL);
        case ST_VAR_DECL: {
            const DeclType *type = &stmt->as.decl.dtype;
            if (type->kind == DT_LIST || type->kind == DT_DICT)
                return unavailable(check, range, "dynamic collections require the hosted target", NULL);
            if (type->kind == DT_ARRAY) {
                if (!stmt->as.decl.is_global || !wind_is_fixed_integer(wind_builtin_type(type->base)))
                    return unavailable(check, range, "freestanding arrays must be global arrays of `i32`, `u32`, or `u8`", NULL);
                return 1;
            }
            if (type->kind == DT_SCALAR && wind_builtin_type(type->base) == WT_STR)
                return unavailable(check, range, "`str` requires the hosted target", NULL);
            if (type->kind == DT_SCALAR && wind_builtin_type(type->base) == WT_FRAC)
                return unavailable(check, range, "`frac` is not available for the freestanding target yet", NULL);
            if (type->nominal >= 0 && !type->base.named && type->kind != DT_INFER &&
                (type->kind != DT_SCALAR || !value_type(wind_builtin_type(type->base))))
                return unavailable(check, range, "this declaration is not available for the freestanding target", NULL);
            if (stmt->as.decl.is_global && (type->kind == DT_INFER || pointer(wind_builtin_type(type->base))))
                return unavailable(check, range, "freestanding globals require an explicit integer or `bool` type", NULL);
            return 1;
        }
        default: return 1;
    }
}

int wind_check_freestanding_unit(const Program *program, const WindSource *source,
                                WindDiagnostics *diags, int imported) {
    TargetCheck check = {.program = program, .source = source, .diags = diags};
    for (int i = 0; i < program->body.n; i++) {
        const Stmt *stmt = program->body.items[i];
        if (stmt->kind == ST_FUNC) {
            if (imported && stmt->as.func.linkage == WIND_FUNC_EXPORT)
                return unavailable(&check, at(stmt->line, stmt->col, 6),
                                   "`export func` is only available in the entry file", NULL);
            continue;
        }
        if (!check_stmt_feature(&check, stmt)) return 0;
        if (stmt->kind == ST_VAR_DECL && stmt->as.decl.is_global) continue;
        return unavailable(&check, at(stmt->line, stmt->col, 1),
                           imported ? "freestanding modules may only declare functions" :
                                      "top-level code is not available for the freestanding target",
                           "Place executable code inside a function.");
    }
    return 1;
}

static unsigned target_module(const TargetCheck *check) {
    if (check->function) return check->function->as.func.hosted_module;
    return wind_module_for_source(check->program, check->source);
}

static const Stmt *find_global(const TargetCheck *check, const char *name) {
    return wind_find_global(check->program, target_module(check), name);
}

static const char *reference_name(const Expr *expr) {
    if (expr->kind == EX_IDENT) return expr->as.ident;
    if (expr->kind == EX_TYPED) return expr->as.typed.name;
    return NULL;
}

static int mismatch(const TargetCheck *check, WindRange range, TypeId expected, TypeId actual) {
    if (actual == WT_ERROR) return 0;
    char message[128];
    snprintf(message, sizeof message, "expected `%s`, found `%s`", wind_builtin_type_name(expected), wind_builtin_type_name(actual));
    type_error(check, range, message);
    return 0;
}

static int bind_value(const TargetCheck *check, WindRange range, TypeId expected, Expr *value, TypeId actual) {
    return (actual != WT_ERROR && wind_bind_value(check->program, value, expected, 0)) || mismatch(check, range, expected, actual);
}

static const ScalarLocal *find_local(const TargetCheck *check, const char *name) {
    for (int i = check->nlocals; i-- > 0;)
        if (!strcmp(check->locals[i].name, name)) return &check->locals[i];
    return NULL;
}

static int add_local(TargetCheck *check, const char *name, TypeId type, int scope, WindRange range) {
    if (check->nlocals == (int)(sizeof check->locals / sizeof *check->locals)) {
        type_error(check, range, "too many local variables in the freestanding function");
        return 0;
    }
    const ScalarLocal *local = find_local(check, name);
    if (local && local >= check->locals + scope) {
        char message[128];
        snprintf(message, sizeof message, "duplicate local name `%.90s`", name);
        type_error(check, range, message);
        return 0;
    }
    check->locals[check->nlocals++] = (ScalarLocal){
        .name = name, .type = type, .id = ++check->next_local,
        .depth = check->depth ? check->depth : 1
    };
    return 1;
}

static TypeId check_expr(TargetCheck *check, Expr *expr, TypeId expected);

static TypeId feature_expr(const TargetCheck *check, WindRange range, const char *message) {
    unavailable(check, range, message, NULL);
    return WT_ERROR;
}

static TypeId target_overload_leaf(void *context, const Expr *arg, int *null_literal) {
    TargetCheck *check = context;
    *null_literal = arg->kind == EX_IDENT && !strcmp(arg->as.ident, "null") &&
        !find_local(check, "null") && !find_global(check, "null");
    return *null_literal ? WT_UNKNOWN : check_expr(check, (Expr *)arg, WT_UNKNOWN);
}

static int target_member_prefix(void *context, const char *name) {
    TargetCheck *check = context;
    return find_local(check, name) || find_global(check, name);
}

static TypeId target_receiver_type(void *context, const Expr *e) {
    return check_expr(context, (Expr *)e, WT_UNKNOWN);
}

static TypeId check_call(TargetCheck *check, Expr *expr, WindRange range) {
    const Expr *callee = expr->as.call.callee;
    if (callee->kind == EX_DOT && callee->as.dot.obj->kind == EX_IDENT &&
        !strcmp(callee->as.dot.obj->as.ident, "console"))
        return feature_expr(check, range, "console requires the hosted target");
    char qualified[1024];
    int qualified_name = ast_qualified_name(callee, qualified, sizeof qualified);
    if (!qualified_name && callee->kind != EX_DOT)
        return feature_expr(check, range, "member and indirect calls are not available for the freestanding target");
    const char *name = qualified_name ? qualified : callee->as.dot.field;
    WindMemberCall member;
    WindMemberStatus status = wind_member_call(check->program, check->source, target_module(check), check->function, callee,
                                              target_member_prefix, target_receiver_type, check, &member);
    if (status == WIND_MEMBER_ERROR) return WT_ERROR;
    if (status == WIND_MEMBER_AMBIGUOUS) return type_error(check, range, "ambiguous constructor or method qualifier");
    Expr *receiver = (Expr *)member.receiver;
    if (status != WIND_MEMBER_FOUND && callee->kind == EX_IDENT && target_member_prefix(check, callee->as.ident))
        return type_error(check, range, "a variable cannot be called as a function");
    const Stmt *function = NULL;
    WindCallStatus call = (qualified_name || status == WIND_MEMBER_FOUND) ?
        wind_choose_call(check->program, target_module(check), check->function,
                         status == WIND_MEMBER_FOUND ? member.name : (WindCallableName){WT_UNKNOWN, name}, expr, target_overload_leaf,
                         check, &function) : WIND_CALL_UNKNOWN;
    if (call == WIND_CALL_BAD_ARGUMENT) return WT_ERROR;
    if (call == WIND_CALL_AMBIGUOUS || call == WIND_CALL_NO_MATCH)
        return type_error(check, range, call == WIND_CALL_AMBIGUOUS ? "ambiguous overload" : "no matching overload");
    if (status == WIND_MEMBER_FOUND) {
        const char *problem = wind_check_member_call(check->program, check->function, expr, &member, function);
        if (problem) return type_error(check, range, problem);
    }
    if (!function && callee->kind == EX_DOT) {
        char message[256];
        snprintf(message, sizeof message, "call to `%.140s` is not available for the freestanding target", name);
        return feature_expr(check, range, message);
    }
    TypeId builtin = wind_builtin_type((TypeSyntax){.spelling = name});
    TypeId conversion = !function && wind_is_fixed_integer(builtin) ? builtin : WT_UNKNOWN;
    int kind = WIND_CALL_DIRECT;
    if (!function) {
        if (conversion != WT_UNKNOWN) kind = WIND_CALL_FIXED_CAST;
        else if (!strcmp(name, "addr")) kind = WIND_CALL_ADDR;
        else if (!strcmp(name, "deref")) kind = WIND_CALL_DEREF;
        else if (!strcmp(name, "release")) kind = WIND_CALL_RELEASE;
    }
    if (!function && kind == WIND_CALL_DIRECT) {
        char message[256];
        snprintf(message, sizeof message, "`%.100s` is not a Wind function defined for the freestanding target", name);
        return feature_expr(check, range, message);
    }
    int nargs = function ? function->as.func.nparams : 1;
    if (nargs != expr->as.call.nargs) {
        char message[256];
        snprintf(message, sizeof message, "`%.100s` expects %d argument(s), got %d", name, nargs, expr->as.call.nargs);
        return type_error(check, range, message);
    }
    expr->call_plan = (WindCallPlan){.form = kind, .nargs = nargs};
    if (status == WIND_MEMBER_FOUND) wind_bind_member_call(expr, &member, function);
    else if (function) wind_bind_call(expr, function, receiver);
    WindAddressEffects effects = check->verify_addresses ? wind_address_call_effects(check->program, &expr->call_plan) :
        (WindAddressEffects){UINT64_MAX, UINT64_MAX};
    int captured_depth = 0;
    for (int i = 0; i < nargs; i++) {
        Expr *arg = expr->as.call.args[i];
        TypeId want = function ? function->as.func.params[i].resolved : WT_UNKNOWN;
        if (kind == WIND_CALL_FIXED_CAST) want = wind_cast_literal_type(arg);
        TypeId actual = check_expr(check, arg, want);
        if (actual == WT_ERROR) return WT_ERROR;
        WindRange site = at(arg->line, arg->col, 1);
        if (function && !bind_value(check, site, want, arg, actual)) return WT_ERROR;
        if (check->verify_addresses && function && function->as.func.linkage == WIND_FUNC_EXTERN &&
            arg->scalar.address_depth)
            return type_error(check, site, "cannot prove that extern call does not retain a borrowed address");
        if (kind == WIND_CALL_FIXED_CAST) {
            if (!wind_plan_fixed_cast(expr, actual))
                return type_error(check, site, "integer conversion requires an integer or `bool` operand");
            if (arg->scalar.constant)
                expr->scalar.constant = wind_fold_integer(conversion, TK_PLUS, 0, arg->scalar.value, &expr->scalar.value);
            return conversion;
        }
        if (kind == WIND_CALL_ADDR) {
            if (arg->place.read_only)
                return type_error(check, site, "cannot take a mutable address of a const variable");
            if (!arg->place.kind || !wind_is_fixed_integer(actual))
                return type_error(check, site, "`addr` requires an addressable `i32`, `u32`, or `u8` value");
            expr->scalar.address_depth = arg->scalar.place_depth;
            return wind_type_pointer(actual);
        }
        if (kind == WIND_CALL_DEREF) {
            if (!pointer(actual)) return type_error(check, site, "`deref` requires a typed pointer");
            if (arg->scalar.constant && !arg->scalar.value)
                return type_error(check, site, "cannot dereference `null`");
            expr->scalar.place_depth = arg->scalar.address_depth;
            return wind_type_pointee(actual);
        }
        if (kind == WIND_CALL_RELEASE) {
            if (actual != WT_NULL && !wind_is_reference(check->program, actual))
                return type_error(check, site, "`release` requires a class or interface reference or `null`");
            if (actual != WT_NULL) ((Program *)check->program)->freestanding_services |= WIND_FS_FREE;
            return WT_VOID;
        }
        uint64_t deps = effects.result;
        if (function && (deps == UINT64_MAX || (i < 63 && (deps & (UINT64_C(1) << i)))) &&
             carries_address(check->program, function->as.func.result_type) &&
            arg->scalar.address_depth > expr->scalar.address_depth)
            expr->scalar.address_depth = arg->scalar.address_depth;
        uint64_t capture = receiver || member.super_call ? effects.capture : 0;
        if ((capture == UINT64_MAX || (i < 63 && (capture & (UINT64_C(1) << i)))) &&
            arg->scalar.address_depth > captured_depth)
            captured_depth = arg->scalar.address_depth;
    }
    if (expr->call_plan.form == WIND_CALL_OBJECT_NEW) ((Program *)check->program)->freestanding_services |= WIND_FS_ALLOC;
    if (receiver && captured_depth) {
        if (check->verify_addresses && receiver->place.root && receiver->place.root->field.reference)
            return type_error(check, range, "method captures a borrowed address in object storage");
        if (check->verify_addresses && captured_depth > receiver->scalar.place_depth)
            return type_error(check, range, "method captures an address that would outlive its source");
        const Expr *base = receiver;
        while (!base->symbol && (base->kind == EX_DOT || base->kind == EX_GROUP))
            base = base->kind == EX_DOT ? base->as.dot.obj : base->as.group.inner;
        for (int i = 0; i < check->nlocals; i++)
            if (base->symbol == check->symbol_base + check->locals[i].id && captured_depth > check->locals[i].address_depth)
                check->locals[i].address_depth = captured_depth;
        if (captured_depth > receiver->scalar.address_depth) receiver->scalar.address_depth = captured_depth;
    }
    if (check->verify_addresses && member.super_call && captured_depth > 1)
        return type_error(check, range, "base method captures an address that would outlive its source");
    if (function && (receiver || member.super_call) && (effects.result & WIND_ADDRESS_SELF) &&
         carries_address(check->program, function->as.func.result_type)) {
        int depth = receiver ? receiver->scalar.place_depth : 1;
        if (receiver && receiver->scalar.address_depth > depth) depth = receiver->scalar.address_depth;
        if (depth > expr->scalar.address_depth) expr->scalar.address_depth = depth;
    }
    return function ? function->as.func.result_type : conversion;
}

static TypeId check_index(TargetCheck *check, Expr *expr, WindRange range) {
    Expr *base = expr->as.index.coll;
    while (base->kind == EX_GROUP) base = base->as.group.inner;
    TypeId prefix = wind_fixed_prefix(base, target_has_value, check);
    const char *name = prefix != WT_UNKNOWN ? base->as.dot.field : reference_name(base);
    char path[1024];
    if (!name && ast_qualified_name(base, path, sizeof path)) name = path;
    const Stmt *array = name && !find_local(check, name) ? find_global(check, name) : NULL;
    if (array && name == path && strchr(path, '.')) {
        path[strcspn(path, ".")] = '\0';
        if (find_local(check, path) || find_global(check, path))
            return type_error(check, range, "ambiguous global qualifier");
    }
    if (!array || array->as.decl.dtype.kind != DT_ARRAY)
        return type_error(check, range, "indexing requires a named global array");
    TypeId elem = array->scalar_type;
    if (base->kind == EX_TYPED) prefix = wind_builtin_type(base->as.typed.type);
    if (prefix != WT_UNKNOWN && !wind_typed_reference((VType){CK_ARRAY, elem, WT_UNKNOWN}, prefix))
        return type_error(check, range, "type prefix does not match the array element type");
    Expr *index = expr->as.index.idx;
    TypeId type = check_expr(check, index, WT_UNKNOWN);
    if (type == WT_ERROR) return WT_ERROR;
    WindRange site = at(index->line, index->col, 1);
    if (!scalar(type))
        return type_error(check, site, "array index must be an integer");
    if (index->scalar.constant &&
        (index->scalar.value < 0 || (uint64_t)index->scalar.value >= array->scalar_count))
        return type_error(check, site, "constant array index is out of bounds");
    base->global_slot = array;
    base->symbol = array->symbol;
    base->binding_const = array->as.decl.is_const;
    VType view = {CK_ARRAY, elem, WT_UNKNOWN};
    wind_resolve_expression(base, array->as.decl.dtype.canonical, view);
    wind_resolve_expression(expr->as.index.coll, array->as.decl.dtype.canonical, view);
    expr->scalar.place_depth = base->scalar.place_depth;
    return elem;
}

typedef struct { TargetCheck *check; Expr *aggregate; WindRange range; } TargetFieldContext;

static int target_field_value(void *context, Expr *value, TypeId want) {
    TargetFieldContext *c = context;
    if (!bind_value(c->check, c->range, want, value, check_expr(c->check, value, want))) return 0;
    if (value->scalar.address_depth > c->aggregate->scalar.address_depth)
        c->aggregate->scalar.address_depth = value->scalar.address_depth;
    return 1;
}

static TypeId target_operand(void *context, const Expr *e, TypeId expected) {
    return check_expr(context, (Expr *)e, expected);
}

static TypeId check_slot(TargetCheck *check, Expr *e, WindRange range, TypeId expected, TypeId prefix, const char *name) {
    const ScalarLocal *local = find_local(check, name);
    const Stmt *global = local ? NULL : find_global(check, name);
    if (!local && !global && e->kind == EX_IDENT && !strcmp(name, "null")) {
        if (!pointer(expected)) {
            e->null_literal = 1;
            return WT_NULL;
        }
        e->scalar.constant = 1;
        return expected;
    }
    if (!local && !global) {
        char message[128];
        snprintf(message, sizeof message, "unknown local variable `%.90s`", name);
        return type_error(check, range, message);
    }
    if (global && global->as.decl.dtype.kind == DT_ARRAY)
        return type_error(check, range, "an array must be indexed before use");
    TypeId type = local ? local->type : global->scalar_type;
    if (prefix != WT_UNKNOWN && !wind_typed_reference((VType){CK_SCALAR, type, WT_UNKNOWN}, prefix))
        return type_error(check, range, "type prefix does not match the variable declaration");
    e->global_slot = global;
    e->binding_const = local ? local->is_const : global->as.decl.is_const;
    e->symbol = local ? check->symbol_base + local->id : global->symbol;
    if (local) {
        e->scalar.self = check->function && e->symbol == check->function->as.func.self_symbol;
        e->scalar.place_depth = e->scalar.self ? 1 : local->depth;
        e->scalar.address_depth = local->address_depth;
    }
    return type;
}

static TypeId check_expression(TargetCheck *check, Expr *expr, TypeId expected) {
    WindRange range = at(expr->line, expr->col, 1);
    TypeId type;
    switch (expr->kind) {
        case EX_IDENT: case EX_TYPED: {
            TypeId prefix = expr->kind == EX_TYPED ? wind_builtin_type(expr->as.typed.type) : WT_UNKNOWN;
            if (expr->kind == EX_TYPED && !value_type(prefix))
                return feature_expr(check, range, "this type is not available for the freestanding target");
            return check_slot(check, expr, range, expected, prefix, reference_name(expr));
        }
        case EX_GROUP:
            type = check_expr(check, expr->as.group.inner, expected);
            expr->scalar = expr->as.group.inner->scalar;
            break;
        case EX_UNARY: {
            if (expr->as.unary.op != TK_MINUS)
                return feature_expr(check, range, "unary operator is not available for the freestanding target");
            type = check_expr(check, expr->as.unary.e, expected);
            if (type == WT_ERROR) return WT_ERROR;
            type = wind_unary_type(type);
            if (type == WT_ERROR) return type_error(check, range, "unary minus requires a numeric operand");
            const Expr *value = expr->as.unary.e;
            if (value->scalar.constant) {
                if (!wind_fold_integer(type, TK_MINUS, 0, value->scalar.value, &expr->scalar.value))
                    return type_error(check, range, "constant `int` arithmetic overflows");
                expr->scalar.constant = 1;
            }
            break;
        }
        case EX_BINARY: {
            TokenKind op = expr->as.binary.op;
            if (op == TK_SLASH || op == TK_MOD)
                return feature_expr(check, range, "division and remainder are not available for the freestanding target yet");
            Expr *l = expr->as.binary.l, *r = expr->as.binary.r;
            TypeId lt, rt;
            if (!wind_binary_operands(expr, expected, 1, target_operand, check, &lt, &rt)) return WT_ERROR;
            const char *problem = wind_check_binary(check->program, op, lt, rt);
            if (problem) return type_error(check, range, problem);
            type = wind_binary_type(lt, rt, op);
            if (l->scalar.constant && r->scalar.constant) {
                if (!wind_fold_integer(type, op, l->scalar.value, r->scalar.value, &expr->scalar.value))
                    return type_error(check, range, "constant `int` arithmetic overflows");
                expr->scalar.constant = 1;
            }
            break;
        }
        case EX_CALL:
            type = check_call(check, expr, range);
            break;
        case EX_FRAC:
            return feature_expr(check, range, "fractional literals are not available for the freestanding target yet");
        case EX_STR: case EX_INTERP:
            return feature_expr(check, range, "strings and interpolation require the hosted target");
        case EX_LIST: case EX_DICT:
            return feature_expr(check, range, "dynamic collections require the hosted target");
        case EX_INDEX:
            type = check_index(check, expr, range);
            break;
        case EX_DOT: {
            int static_field = wind_resolve_static(check->program, check->source, check->function, expr, target_has_value, check);
            if (static_field < 0) return type_error(check, range, static_field == -1 ? "static field is not accessible" : "ambiguous static member qualifier");
            if (static_field > 0) return expr->global_slot->scalar_type;
            TypeId prefix = wind_fixed_prefix(expr, target_has_value, check);
            if (prefix != WT_UNKNOWN) return check_slot(check, expr, range, expected, prefix, expr->as.dot.field);
            char path[1024];
            const Stmt *global = ast_qualified_name(expr, path, sizeof path) ? find_global(check, path) : NULL;
            if (global) {
                path[strcspn(path, ".")] = '\0';
                if (find_local(check, path) || find_global(check, path))
                    return type_error(check, range, "ambiguous global qualifier");
                if (global->as.decl.dtype.kind == DT_ARRAY)
                    return type_error(check, range, "an array must be indexed before use");
                expr->global_slot = global;
                expr->binding_const = global->as.decl.is_const;
                expr->symbol = global->symbol;
                type = global->scalar_type;
                break;
            }
            Expr *base = expr->as.dot.obj;
            TypeId owner = check_expr(check, base, WT_UNKNOWN);
            if (owner == WT_ERROR) return WT_ERROR;
            int field = wind_resolve_field(check->program, expr, owner, &type);
            if (!field) return feature_expr(check, range, "field access requires a structure");
            if (field < 0) return type_error(check, range, "unknown structure field");
            const WindStruct *decl = wind_nominal_by_id(check->program, expr->field.owner);
            if (!wind_member_access(check->program, check->function, decl->id, owner, decl->field_access[expr->field.slot]))
                return type_error(check, range, "field is not accessible");
            expr->scalar.place_depth = base->scalar.place_depth;
            if (carries_address(check->program, type)) expr->scalar.address_depth = base->scalar.address_depth;
            break;
        }
        default:
            return feature_expr(check, range, "expression is not supported for the freestanding target");
    }
    return type;
}

static int target_expression_form(void *context, Expr *expr, TypeId expected, TypeId *type, VType *view) {
    TargetFieldContext *c = context;
    *type = check_expression(c->check, expr, expected);
    *view = (VType){CK_SCALAR, *type, WT_UNKNOWN};
    return *type != WT_ERROR;
}

static TypeId check_expr(TargetCheck *check, Expr *expr, TypeId expected) {
    WindRange range = at(expr->line, expr->col, 1);
    TargetFieldContext field = {check, expr, range};
    WindExpressionContext context = {check->program, check->source, check->diags, range, WD_TARGET_TYPE,
        &field, target_field_value, target_expression_form};
    memset(&expr->scalar, 0, sizeof expr->scalar);
    expr->null_literal = 0;
    expr->implicit_conversion = WIND_CONVERT_NONE;
    if (!wind_check_expression(&context, expr, expected)) return WT_ERROR;
    return expr->resolved_type;
}

static int check_block(TargetCheck *check, const Block *block, int scope, int in_loop);

static int check_condition(TargetCheck *check, Expr *expr) {
    TypeId type = check_expr(check, expr, WT_UNKNOWN);
    if (type == WT_ERROR) return 0;
    const char *problem = wind_check_flow(type, 1);
    if (!problem) return 1;
    type_error(check, at(expr->line, expr->col, 1), problem);
    return 0;
}

static uint64_t local_address_depths(const TargetCheck *check) {
    uint64_t sum = 0;
    for (int i = 0; i < check->nlocals; i++) sum += (unsigned)check->locals[i].address_depth;
    return sum;
}

static int check_loop_bound(TargetCheck *check, Expr *expr) {
    TypeId type = check_expr(check, expr, WT_UNKNOWN);
    if (type == WT_ERROR) return 0;
    const char *problem = wind_check_flow(type, 0);
    if (!problem) return 1;
    type_error(check, at(expr->line, expr->col, 1), problem);
    return 0;
}

static int check_loop(TargetCheck *check, const Block *body, Expr *condition, int scope) {
    unsigned first_symbol = check->next_local;
    uint64_t before;
    do {
        before = local_address_depths(check);
        check->next_local = first_symbol;
        if ((condition && !check_condition(check, condition)) ||
            !check_block(check, body, scope, 1)) return 0;
        // Следующая итерация может увидеть адрес, присвоенный в конце тела.
    } while (local_address_depths(check) != before);
    return 1;
}

static int target_has_value(const void *ctx, const char *name) {
    const TargetCheck *check = ctx;
    return find_local(check, name) || find_global(check, name);
}

static int defer_extends(const TargetCheck *check, SymbolId id) {
    const WindDeferPlan *plan = check->defer_plan;
    for (size_t i = 0; plan && i < plan->slot_count; ++i)
        if (plan->slots[i].symbol == id) return plan->slots[i].extended;
    return 0;
}

static int check_stmt(TargetCheck *check, Stmt *stmt, int scope, int in_loop) {
    if (!wind_resolve_struct_decl(check->program, stmt, check->function, target_has_value, check, check->source, check->diags)) return 0;
    if (!check_stmt_feature(check, stmt)) return 0;
    WindRange range = at(stmt->line, stmt->col, 1);
    switch (stmt->kind) {
        case ST_FUNC:
            return unavailable(check, range, "functions must be declared at the top level", NULL);
        case ST_VAR_DECL: {
            if (stmt->as.decl.is_global)
                return unavailable(check, range, "freestanding globals must be declared at the top level", NULL);
            const DeclType *decl = &stmt->as.decl.dtype;
            if (check->function && check->function->as.func.owner_type < 0 && !strcmp(stmt->as.decl.name, "self") &&
                find_local(check, "self")) return unavailable(check, range, "cannot shadow self", NULL);
            Expr *init = stmt->as.decl.init;
            TypeId want = decl->kind == DT_INFER ? WT_UNKNOWN : decl->nominal < 0 ? decl->nominal : wind_builtin_type(decl->base);
            TypeId type = init ? check_expr(check, init, want) : want;
            if (type == WT_ERROR) return 0;
            if (!value_type(type) && !wind_is_nominal(check->program, type) &&
                !(type == WT_NULL && wind_is_reference(check->program, want))) {
                type_error(check, init ? at(init->line, init->col, 1) : range, "initializer requires an integer, `bool`, or pointer");
                return 0;
            }
            if (init && want != WT_UNKNOWN && !bind_value(check, at(init->line, init->col, 1), want, init, type)) return 0;
            if (want != WT_UNKNOWN) type = want;
            if (!add_local(check, stmt->as.decl.name, type, scope, range)) return 0;
            if (init) check->locals[check->nlocals - 1].address_depth = init->scalar.address_depth;
            check->locals[check->nlocals - 1].is_const = stmt->as.decl.is_const;
            stmt->symbol = check->symbol_base + check->next_local;
            if (init && init->scalar.address_depth > 3 && defer_extends(check, stmt->symbol)) {
                type_error(check, range, "defer.func capture would retain a shorter-lived borrowed address");
                return 0;
            }
            if (check->function->as.func.object_receiver && check->function->as.func.constructor &&
                stmt == check->function->as.func.body.items[0]) ((Stmt *)check->function)->as.func.self_symbol = stmt->symbol;
            stmt->scalar_type = type;
            return 1;
        }
        case ST_ASSIGN: {
            if (stmt->as.assign.op == TK_SLASH_EQ)
                return unavailable(check, range, "division assignment is not available for the freestanding target yet", NULL);
            TokenKind op = stmt->as.assign.op;
            if (op != TK_ASSIGN && op != TK_PLUS_EQ && op != TK_MINUS_EQ && op != TK_STAR_EQ)
                return unavailable(check, range, "assignment operator is not available for the freestanding target", NULL);
            Expr *target = stmt->as.assign.target, *value = stmt->as.assign.value;
            TypeId type = check_expr(check, target, WT_UNKNOWN);
            if (type == WT_ERROR) return 0;
            const char *problem = wind_check_store_place(target, check->function);
            if (problem) {
                type_error(check, range, problem);
                return 0;
            }
            WindRange site = at(value->line, value->col, 1);
            TypeId actual = check_expr(check, value, type);
            if (actual == WT_ERROR) return 0;
            problem = wind_check_compound(type, actual, op);
            if (problem) { type_error(check, range, problem); return 0; }
            if (!wind_bind_store(check->program, stmt, 0)) return mismatch(check, site, type, actual);
            if (carries_address(check->program, type)) {
                const Expr *base = target->place.root;
                int depth = value->scalar.address_depth;
                if (check->verify_addresses && depth && base->field.reference) {
                    type_error(check, site, "cannot store a borrowed address in object storage");
                    return 0;
                }
                if (check->verify_addresses && depth > target->scalar.place_depth) {
                    type_error(check, site, "pointer assignment would outlive a local variable");
                    return 0;
                }
                if (depth > 3 && defer_extends(check, base->symbol)) {
                    type_error(check, site, "defer.func capture would retain a shorter-lived borrowed address");
                    return 0;
                }
                for (int i = check->nlocals; i-- > 0;) {
                    ScalarLocal *local = &check->locals[i];
                    if (base->symbol != check->symbol_base + local->id) continue;
                    if (depth > local->address_depth) local->address_depth = depth;
                    break;
                }
            }
            return 1;
        }
        case ST_IF:
            for (int i = 0; i < stmt->as.iff.nclauses; i++) {
                const IfClause *clause = &stmt->as.iff.clauses[i];
                if (!check_condition(check, clause->cond) || !check_block(check, &clause->body, check->nlocals, in_loop))
                    return 0;
            }
            return !stmt->as.iff.has_else || check_block(check, &stmt->as.iff.else_b, check->nlocals, in_loop);
        case ST_WHILE:
            return check_loop(check, &stmt->as.whilel.body, stmt->as.whilel.cond, check->nlocals);
        case ST_REPEAT:
            return check_loop_bound(check, stmt->as.repeatl.count) &&
                   check_loop(check, &stmt->as.repeatl.body, NULL, check->nlocals);
        case ST_FOR: {
            if (!check_loop_bound(check, stmt->as.forr.from) || !check_loop_bound(check, stmt->as.forr.to))
                return 0;
            int first = check->nlocals;
            if (!add_local(check, stmt->as.forr.var, WT_INT, first, range)) return 0;
            stmt->symbol = check->symbol_base + check->next_local;
            int ok = check_loop(check, &stmt->as.forr.body, NULL, first);
            check->nlocals = first;
            return ok;
        }
        case ST_RETURN: {
            if (check->defer_depth) return unavailable(check, range, "return cannot leave a defer block", NULL);
            Expr *value = stmt->as.ret.value;
            TypeId type = value ? check_expr(check, value, check->result) : WT_VOID;
            if (type == WT_ERROR) return 0;
            if (value && check->result == WT_VOID) {
                type_error(check, range, "a void function cannot return an expression");
                return 0;
            }
            if (check->verify_addresses && value && carries_address(check->program, type) && value->scalar.address_depth > 1) {
                type_error(check, range, "cannot return the address of a local variable");
                return 0;
            }
            if (!wind_return_compatible(check->program, check->result, value, type)) return mismatch(check, range, check->result, type);
            return !value || wind_bind_value(check->program, value, check->result, 0);
        }
        case ST_DEFER: {
            if (stmt->as.defer.function_scope) {
                if (check->defer_depth) return unavailable(check, range, "defer.func is not allowed inside a defer block", NULL);
            }
            ++check->defer_depth;
            int ok = check_block(check, &stmt->as.defer.body, check->nlocals, 0);
            --check->defer_depth;
            return ok;
        }
        case ST_EXPR: return check_expr(check, stmt->as.expr.expr, WT_UNKNOWN) != WT_ERROR;
        case ST_BREAK: case ST_CONTINUE:
            return in_loop || unavailable(check, range, "`break` and `continue` require an enclosing loop", NULL);
        default: return unavailable(check, range, "statement is not supported for the freestanding target", NULL);
    }
}

static int check_block(TargetCheck *check, const Block *block, int scope, int in_loop) {
    int saved = check->nlocals;
    check->depth++;
    for (int i = 0; i < block->n; i++)
        if (!check_stmt(check, block->items[i], scope, in_loop)) return 0;
    check->depth--;
    check->nlocals = saved;
    return 1;
}

static int static_initializer(const TargetCheck *check, const Expr *e) {
    if (e->scalar.constant || e->null_literal) return 1;
    if (e->kind == EX_GROUP) return static_initializer(check, e->as.group.inner);
    if (e->kind == EX_STRUCT) {
        for (int i = 0; i < e->as.structure.n; i++)
            if (!static_initializer(check, e->as.structure.values[i])) return 0;
        return 1;
    }
    if (e->kind == EX_CALL && e->call_plan.form == WIND_CALL_ADDR && !e->scalar.address_depth) {
        const Expr *base = e->as.call.args[0];
        for (;;) {
            if (base->global_slot) return base->global_slot->as.decl.init || base->global_slot->as.decl.dtype.kind == DT_ARRAY;
            if (base->kind == EX_GROUP) base = base->as.group.inner;
            else if (base->kind == EX_DOT && !base->field.reference) base = base->as.dot.obj;
            else if (base->kind == EX_INDEX && base->as.index.idx->scalar.constant) base = base->as.index.coll;
            else break;
        }
        return 0;
    }
    return 0;
}

static uint64_t align_up(uint64_t size, uint64_t alignment) {
    return (size + alignment - 1) / alignment * alignment;
}

static uint64_t static_size(const Program *program, const WindTargetSpec *profile, TypeId type, uint64_t *align) {
    const WindStruct *s = wind_struct_by_id(program, type);
    if (!s) {
        *align = (type == WT_U8 ? 8 : (pointer(type) || wind_is_reference(program, type)) ? profile->pointer_bits : 32) / profile->byte_bits;
        return *align;
    }
    uint64_t size = 0;
    *align = 1;
    for (int i = 0; i < s->nfields; i++) {
        uint64_t field_align;
        uint64_t bytes = static_size(program, profile, s->fields[i].resolved, &field_align);
        size = align_up(size, field_align) + bytes;
        if (field_align > *align) *align = field_align;
    }
    return size ? align_up(size, *align) : 1;
}

static int check_global(TargetCheck *check, Stmt *stmt, const WindTargetSpec *profile,
                        uint64_t *static_bytes) {
    WindRange range = at(stmt->line, stmt->col, 6);
    const DeclType *decl = &stmt->as.decl.dtype;
    TypeId type = decl->nominal < 0 ? decl->nominal : wind_builtin_type(decl->base);
    stmt->scalar_type = type;
    uint64_t count = 1;
    uint64_t align;
    uint64_t width = static_size(check->program, profile, type, &align);
    if (decl->kind == DT_ARRAY) {
        Expr *size = decl->array_size;
        TypeId size_type = check_expr(check, size, WT_U32);
        if (size_type == WT_ERROR) return 0;
        range = at(size->line, size->col, 1);
        if (!scalar(size_type) || size_type == WT_BOOL || !size->scalar.constant || size->scalar.value <= 0) {
            type_error(check, range, "array length must be a positive integer constant");
            return 0;
        }
        count = (uint64_t)size->scalar.value;
        stmt->scalar_count = count;
        stmt->as.decl.dtype.canonical = wind_intern_type(&((Program *)check->program)->type_table,
            (WindTypeShape){.kind = WIND_TYPE_ARRAY, .element = type, .length = count});
    } else if (stmt->as.decl.init) {
        Expr *init = stmt->as.decl.init;
        TypeId actual = check_expr(check, init, type);
        WindRange site = at(init->line, init->col, 1);
        if (!bind_value(check, site, type, init, actual)) return 0;
        if (!static_initializer(check, init)) {
            type_error(check, site, "global initializer must be a constant expression");
            return 0;
        }
    }
    uint64_t start = align_up(*static_bytes, align);
    if (start > profile->max_static_bytes || count > (profile->max_static_bytes - start) / width) {
        type_error(check, range, "static data exceeds the target size limit");
        return 0;
    }
    *static_bytes = start + count * width;
    return 1;
}

static int abi_type(TypeId type) {
    return wind_is_fixed_integer(type) || pointer(type);
}

static int abi_name(const char *name) {
    static const char *const reserved[] = {
        "auto", "break", "case", "char", "const", "continue", "default", "do", "double",
        "else", "enum", "extern", "float", "for", "goto", "if", "inline", "int", "long",
        "register", "restrict", "return", "short", "signed", "sizeof", "static", "struct",
        "switch", "typedef", "union", "unsigned", "void", "volatile", "while",
        "abort", "aligned_alloc", "alloca", "calloc", "exit", "free", "malloc", "realloc",
        "bcmp", "bcopy", "bzero", "explicit_bzero", "setjmp", "longjmp", "strcpy", "strncpy", "strlen",
        "printf", "fprintf", "snprintf", "puts", "putchar",
        WIND_FS_ALLOC_SYMBOL, WIND_FS_FREE_SYMBOL
    };
    static const char *const prefixes[] = {
        "_", "mem", "wind_f_", "wind_g_", "wind_gc", "wind_str", "wind_ffi_", "wind_fs_mc_", "wgc_", "GC_"
    };
    if (!*name) return 0;
    for (const char *c = name; *c; c++)
        if (!(*c >= 'A' && *c <= 'Z') && !(*c >= 'a' && *c <= 'z') &&
            (c == name || !(*c >= '0' && *c <= '9')) && *c != '_')
            return 0;
    for (size_t i = 0; i < sizeof prefixes / sizeof *prefixes; i++)
        if (!strncmp(name, prefixes[i], strlen(prefixes[i]))) return 0;
    for (size_t i = 0; i < sizeof reserved / sizeof *reserved; i++)
        if (!strcmp(name, reserved[i])) return 0;
    return 1;
}

int wind_check_freestanding_types(Program *program, WindDiagnostics *diags, const WindTargetSpec *profile) {
    if (!wind_check_function_names(program, diags, 0)) return 0;
    unsigned before = diags->count;
    for (int i = 0; i < program->body.n; i++) {
        Stmt *stmt = program->body.items[i];
        TargetCheck check = {.program = program, .source = stmt->source, .diags = diags};
        if (stmt->kind == ST_VAR_DECL) {
            const DeclType *d = &stmt->as.decl.dtype;
            stmt->scalar_type = d->nominal < 0 ? d->nominal : wind_builtin_type(d->base);
            continue;
        }
        if (!wind_check_signature(stmt, diags, WD_TARGET_TYPE, WD_TARGET_TYPE)) continue;
        const char *name = stmt->as.func.name;
        int external = stmt->as.func.linkage != WIND_FUNC_INTERNAL;
        TypeId ret = stmt->as.func.result_type;
        if (external) {
            for (int j = 0; j < i; j++) {
                const Stmt *other = program->body.items[j];
                if (other->kind == ST_FUNC && other->as.func.linkage != WIND_FUNC_INTERNAL && !strcmp(other->as.func.name, name)) {
                    type_error(&check, stmt->as.func.name_range, "duplicate function signature or ABI name");
                    break;
                }
            }
            if (!abi_name(name)) {
                char message[192];
                snprintf(message, sizeof message, "name `%.110s` is reserved in the freestanding ABI", name);
                type_error(&check, stmt->as.func.name_range, message);
            }
            if (ret != WT_VOID && !abi_type(ret))
                type_error(&check, stmt->as.func.ret.range, "ABI return types require `i32`, `u32`, `u8`, `ptr[T]`, or `void`");
            for (int j = 0; j < stmt->as.func.nparams; j++) {
                const Param *param = &stmt->as.func.params[j];
                if (!abi_type(param->resolved))
                    type_error(&check, param->range, "ABI parameters require `i32`, `u32`, `u8`, or `ptr[T]`");
            }
            continue;
        }
        if (!value_type(ret) && ret != WT_VOID && !wind_is_nominal(program, ret)) {
            unavailable(&check, stmt->as.func.ret.range,
                        "return type is not available for the freestanding target", NULL);
            continue;
        }
        for (int j = 0; j < stmt->as.func.nparams; j++) {
            const Param *param = &stmt->as.func.params[j];
            TypeId t = param->resolved;
            if (!value_type(t) && !wind_is_nominal(program, t))
                unavailable(&check, param->range, "parameter type is not available for the freestanding target", NULL);
        }
    }
    if (diags->count != before) return 0;

    uint64_t static_bytes = 0;
    for (int arrays = 1; arrays >= 0; arrays--)
        for (int i = 0; i < program->body.n; i++) {
            Stmt *stmt = program->body.items[i];
            if (stmt->kind != ST_VAR_DECL || (stmt->as.decl.dtype.kind == DT_ARRAY) != arrays) continue;
            TargetCheck check = {.program = program, .source = stmt->source, .diags = diags};
            if (!check_global(&check, stmt, profile, &static_bytes)) return 0;
        }

    for (int verify = 0; verify < 2; verify++) {
    SymbolId symbol_base = (SymbolId)program->body.n;
    for (int i = 0; i < program->body.n; i++) {
        Stmt *stmt = program->body.items[i];
        if (stmt->kind != ST_FUNC) continue;
        TargetCheck check = {
            .program = program, .source = stmt->source, .diags = diags,
            .result = stmt->as.func.result_type, .function = stmt, .depth = 2,
            .symbol_base = symbol_base, .verify_addresses = verify
        };
        int j = 0;
        if (stmt->as.func.owner_type < 0 && !stmt->as.func.constructor && !(stmt->as.func.flags & WIND_STATIC) &&
            !add_local(&check, "self", stmt->as.func.owner_type, 0, stmt->as.func.name_range)) continue;
        if (check.nlocals) stmt->as.func.self_symbol = symbol_base + check.locals[0].id;
        if (check.nlocals && carries_address(program, stmt->as.func.owner_type)) check.locals[0].address_depth = 1;
        for (; j < stmt->as.func.nparams; j++) {
            Param *param = &stmt->as.func.params[j];
            TypeId t = param->resolved;
            if (!add_local(&check, param->name, t, 0, param->range)) break;
            param->symbol = symbol_base + check.next_local;
            if (carries_address(program, t)) check.locals[check.nlocals - 1].address_depth = 1;
        }
        if (j != stmt->as.func.nparams || stmt->as.func.linkage == WIND_FUNC_EXTERN) continue;
        WindDeferPlan plan = {0};
        if (verify) {
            wind_plan_defer(&plan, &stmt->as.func.body, stmt);
            check.defer_plan = &plan;
            for (size_t j = 0; j < plan.site_count; ++j)
                if (plan.sites[j].repeated && plan.sites[j].statement->as.defer.function_scope)
                    ((Program *)program)->freestanding_services |= WIND_FS_DEFER_ALLOC;
        }
        int ok = check_block(&check, &stmt->as.func.body, 0, 0);
        wind_defer_plan_destroy(&plan);
        if (!ok) continue;
        symbol_base += check.next_local;
    }
    if (diags->count != before) return 0;
    if (!verify) wind_summarize_addresses(program, symbol_base);
    }
    return diags->count == before;
}
