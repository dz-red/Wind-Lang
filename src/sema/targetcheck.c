// SPDX-License-Identifier: GPL-3.0-only

#include <string.h>

#include "sema/targetcheck.h"
#include "common/fixedint.h"

typedef struct {
    const char *name;
    TokenKind type;
    unsigned id;
    int depth, address_depth;
} ScalarLocal;

typedef struct {
    const Program *program;
    const WindSource *source;
    WindDiagnostics *diags;
    TokenKind result;
    ScalarLocal locals[256];
    int nlocals;
    int depth;
    unsigned next_local;
} TargetCheck;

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

static TokenKind type_error(const TargetCheck *check, WindRange range, const char *message) {
    wind_diag_emit(check->diags, &(WindDiagnostic){
        .code = WD_TARGET_TYPE, .source = check->source, .primary = range, .message = message
    });
    return TK_BAD;
}

static int scalar(TokenKind type) {
    return type == TK_KW_INT || type == TK_KW_BOOL || wind_fixed_type(type);
}

static int pointer(TokenKind type) {
    return wind_pointer_pointee(type) != TK_BAD;
}

static int value_type(TokenKind type) {
    return scalar(type) || pointer(type);
}

static const char *type_name(TokenKind type) {
    switch (type) {
        case TK_KW_INT: return "int";
        case TK_KW_BOOL: return "bool";
        case TK_KW_VOID: return "void";
        default: return wind_token_kind_name(type);
    }
}

static int check_stmt_feature(const TargetCheck *check, const Stmt *stmt) {
    WindRange range = at(stmt->line, stmt->col, 1);
    switch (stmt->kind) {
        case ST_OUTPUT:
            return unavailable(check, at(stmt->line, stmt->col, 8), "terminal.paste requires the hosted target",
                               "Move terminal output to a hosted caller or use the hosted target.");
        case ST_HTTP_SERVE:
            return unavailable(check, at(stmt->line, stmt->col, 4), "http.serve requires the hosted target", NULL);
        case ST_TRY: case ST_THROW:
            return unavailable(check, range, "exceptions require the hosted target", NULL);
        case ST_LOOP:
            return unavailable(check, range, "collection loops require the hosted target", NULL);
        case ST_REPEAT: case ST_FOR:
            return unavailable(check, range, "`repeat` and `for` are not available for the freestanding target yet",
                               "Use `while` instead.");
        case ST_VAR_DECL: {
            const DeclType *type = &stmt->as.decl.dtype;
            if (type->kind == DT_LIST || type->kind == DT_DICT)
                return unavailable(check, range, "dynamic collections require the hosted target", NULL);
            if (type->kind == DT_ARRAY) {
                if (!stmt->as.decl.is_global || !wind_fixed_type(type->base))
                    return unavailable(check, range, "freestanding arrays must be global arrays of `i32`, `u32`, or `u8`", NULL);
                return 1;
            }
            if (type->kind == DT_SCALAR && type->base == TK_KW_STR)
                return unavailable(check, range, "`str` requires the hosted target", NULL);
            if (type->kind == DT_SCALAR && type->base == TK_KW_FRAC)
                return unavailable(check, range, "`frac` is not available for the freestanding target yet", NULL);
            if (type->kind != DT_INFER &&
                (type->kind != DT_SCALAR || !value_type(type->base)))
                return unavailable(check, range, "this declaration is not available for the freestanding target", NULL);
            if (stmt->as.decl.is_global && (type->kind == DT_INFER || pointer(type->base)))
                return unavailable(check, range, "freestanding globals require an explicit integer or `bool` type", NULL);
            return 1;
        }
        default: return 1;
    }
}

int wind_check_freestanding_unit(const Program *program, const WindSource *source,
                                WindDiagnostics *diags, int imported) {
    TargetCheck check = {.program = program, .source = source, .diags = diags};
    if (program->nc_imports)
        return unavailable(&check, program->c_imports[0].range, "`c.import` requires the hosted target", NULL);
    if (program->nlinks)
        return unavailable(&check, program->first_link_range, "`link` requires the hosted target", NULL);
    for (int i = 0; i < program->body.n; i++) {
        const Stmt *stmt = program->body.items[i];
        if (stmt->kind == ST_FUNC) {
            if (imported && stmt->as.func.linkage == WIND_FUNC_EXPORT)
                return unavailable(&check, at(stmt->line, stmt->col, 6),
                                   "`export func` is only available in the entry file", NULL);
            continue;
        }
        if (!check_stmt_feature(&check, stmt)) return 0;
        if (!imported && stmt->kind == ST_VAR_DECL && stmt->as.decl.is_global) continue;
        return unavailable(&check, at(stmt->line, stmt->col, 1),
                           imported ? "freestanding modules may only declare functions" :
                                      "top-level code is not available for the freestanding target",
                           "Place executable code inside a function.");
    }
    return 1;
}

static const Stmt *find_function(const Program *program, const char *name) {
    for (int i = 0; i < program->body.n; i++) {
        const Stmt *stmt = program->body.items[i];
        if (stmt->kind == ST_FUNC && !strcmp(stmt->as.func.name, name)) return stmt;
    }
    return NULL;
}

static const Stmt *find_global(const Program *program, const char *name) {
    for (int i = 0; i < program->body.n; i++) {
        const Stmt *stmt = program->body.items[i];
        if (stmt->kind == ST_VAR_DECL && !strcmp(stmt->as.decl.name, name)) return stmt;
    }
    return NULL;
}

static const char *reference_name(const Expr *expr) {
    if (expr->kind == EX_IDENT) return expr->as.ident;
    if (expr->kind == EX_TYPED) return expr->as.typed.name;
    return NULL;
}

static int compatible(TokenKind expected, TokenKind actual) {
    if (expected == actual) return 1;
    return (expected == TK_KW_INT || expected == TK_KW_BOOL) &&
           (actual == TK_KW_INT || actual == TK_KW_BOOL);
}

static int match_type(const TargetCheck *check, WindRange range, TokenKind expected, TokenKind actual) {
    if (actual == TK_BAD) return 0;
    if (compatible(expected, actual)) return 1;
    char message[128];
    snprintf(message, sizeof message, "expected `%s`, found `%s`", type_name(expected), type_name(actual));
    type_error(check, range, message);
    return 0;
}

static const ScalarLocal *find_local(const TargetCheck *check, const char *name) {
    for (int i = check->nlocals; i-- > 0;)
        if (!strcmp(check->locals[i].name, name)) return &check->locals[i];
    return NULL;
}

static int add_local(TargetCheck *check, const char *name, TokenKind type, int scope, WindRange range) {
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

static TokenKind check_expr(const TargetCheck *check, Expr *expr, TokenKind expected);

static int try_fold(TokenKind type, TokenKind op, int64_t a, int64_t b, int64_t *out) {
    switch (op) {
        case TK_EQ: *out = a == b; return 1;
        case TK_NEQ: *out = a != b; return 1;
        case TK_LT: *out = a < b; return 1;
        case TK_LE: *out = a <= b; return 1;
        case TK_GT: *out = a > b; return 1;
        case TK_GE: *out = a >= b; return 1;
        case TK_AND: *out = a && b; return 1;
        case TK_OR: *out = a || b; return 1;
        default: break;
    }
    if (!wind_fixed_type(type)) {
        int64_t value = op == TK_PLUS ? a + b : op == TK_MINUS ? a - b : a * b;
        if (value < INT32_MIN || value > INT32_MAX) return 0;
        *out = value;
        return 1;
    }
    uint64_t x = (uint64_t)a, y = (uint64_t)b;
    uint32_t bits = (uint32_t)(op == TK_PLUS ? x + y : op == TK_MINUS ? x - y : x * y);
    if (type == TK_TYPE_U8) *out = (uint8_t)bits;
    else if (type == TK_TYPE_I32 && bits > INT32_MAX) *out = (int64_t)bits - INT64_C(4294967296);
    else *out = bits;
    return 1;
}

static TokenKind feature_expr(const TargetCheck *check, WindRange range, const char *message) {
    unavailable(check, range, message, NULL);
    return TK_BAD;
}

static TokenKind check_call(const TargetCheck *check, Expr *expr, WindRange range) {
    const Expr *callee = expr->as.call.callee;
    if (callee->kind == EX_DOT && callee->as.dot.obj->kind == EX_IDENT) {
        char message[256];
        snprintf(message, sizeof message, "call to `%.70s.%.70s` is not available for the freestanding target",
                 callee->as.dot.obj->as.ident, callee->as.dot.field);
        return feature_expr(check, range, message);
    }
    if (callee->kind != EX_IDENT)
        return feature_expr(check, range, "member and indirect calls are not available for the freestanding target");
    const char *name = callee->as.ident;
    const Stmt *function = find_function(check->program, name);
    TokenKind conversion = function ? TK_BAD : wind_fixed_integer_type(name);
    ScalarCallKind kind = SCALAR_CALL;
    if (!function) {
        if (conversion != TK_BAD) kind = SCALAR_CAST;
        else if (!strcmp(name, "addr")) kind = SCALAR_ADDR;
        else if (!strcmp(name, "deref")) kind = SCALAR_DEREF;
    }
    if (!function && kind == SCALAR_CALL) {
        char message[256];
        snprintf(message, sizeof message, "`%.100s` is not a Wind function defined for the freestanding target", name);
        return feature_expr(check, range, message);
    }
    if (find_local(check, name) || find_global(check->program, name))
        return type_error(check, range, "a variable cannot be called as a function");
    int nargs = function ? function->as.func.nparams : 1;
    if (nargs != expr->as.call.nargs) {
        char message[256];
        snprintf(message, sizeof message, "`%.100s` expects %d argument(s), got %d", name, nargs, expr->as.call.nargs);
        return type_error(check, range, message);
    }
    expr->scalar.call = kind;
    for (int i = 0; i < nargs; i++) {
        Expr *arg = expr->as.call.args[i];
        TokenKind want = function ? function->as.func.params[i].type : TK_BAD;
        if (kind == SCALAR_CAST) want = wind_cast_literal_type(arg);
        TokenKind actual = check_expr(check, arg, want);
        if (actual == TK_BAD) return TK_BAD;
        WindRange site = at(arg->line, arg->col, 1);
        if (function && !match_type(check, site, want, actual)) return TK_BAD;
        if (kind == SCALAR_CAST && !scalar(actual))
            return type_error(check, site, "integer conversion requires a scalar operand");
        if (kind == SCALAR_CAST && arg->scalar.constant) {
            expr->scalar.constant = try_fold(conversion, TK_PLUS, 0, arg->scalar.value, &expr->scalar.value);
        }
        if (kind == SCALAR_ADDR) {
            if (!arg->scalar.place || !wind_fixed_type(actual))
                return type_error(check, site, "`addr` requires an addressable `i32`, `u32`, or `u8` value");
            expr->scalar.address_depth = arg->scalar.place_depth;
            return wind_pointer_type(actual);
        }
        if (kind == SCALAR_DEREF) {
            if (!pointer(actual)) return type_error(check, site, "`deref` requires a typed pointer");
            if (arg->scalar.constant && !arg->scalar.value)
                return type_error(check, site, "cannot dereference `null`");
            expr->scalar.place = 1;
            expr->scalar.place_depth = arg->scalar.address_depth;
            return wind_pointer_pointee(actual);
        }
        if (function && pointer(function->as.func.ret) && arg->scalar.address_depth > expr->scalar.address_depth)
            expr->scalar.address_depth = arg->scalar.address_depth;
    }
    expr->scalar.symbol = function ? function->scalar_symbol : 0;
    return function ? function->as.func.ret : conversion;
}

static TokenKind check_index(const TargetCheck *check, Expr *expr, WindRange range) {
    const Expr *base = expr->as.index.coll;
    const char *name = reference_name(base);
    const Stmt *array = name && !find_local(check, name) ? find_global(check->program, name) : NULL;
    if (!array || array->as.decl.dtype.kind != DT_ARRAY)
        return type_error(check, range, "indexing requires a named global array");
    TokenKind elem = array->as.decl.dtype.base;
    if (base->kind == EX_TYPED && base->as.typed.type != elem)
        return type_error(check, range, "type prefix does not match the array element type");
    Expr *index = expr->as.index.idx;
    TokenKind type = check_expr(check, index, TK_BAD);
    if (type == TK_BAD) return TK_BAD;
    WindRange site = at(index->line, index->col, 1);
    if (!scalar(type) || type == TK_KW_BOOL)
        return type_error(check, site, "array index must be an integer");
    if (index->scalar.constant &&
        (index->scalar.value < 0 || (uint64_t)index->scalar.value >= array->scalar_count))
        return type_error(check, site, "constant array index is out of bounds");
    expr->scalar.symbol = array->scalar_symbol;
    expr->scalar.global = expr->scalar.place = 1;
    return elem;
}

static int contextual(const Expr *expr) {
    const Expr *digits;
    int negative;
    if (wind_integer_literal(expr, &digits, &negative)) return 1;
    while (expr->kind == EX_GROUP) expr = expr->as.group.inner;
    return expr->kind == EX_IDENT && !strcmp(expr->as.ident, "null");
}

static TokenKind check_expr(const TargetCheck *check, Expr *expr, TokenKind expected) {
    memset(&expr->scalar, 0, sizeof expr->scalar);
    WindRange range = at(expr->line, expr->col, 1);
    const Expr *digits;
    int negative;
    if (wind_integer_literal(expr, &digits, &negative)) {
        TokenKind type = wind_fixed_type(expected) ? expected : TK_KW_INT;
        if (!wind_integer_value(type, digits, negative, &expr->scalar.value)) {
            char message[128];
            snprintf(message, sizeof message, "integer literal does not fit in `%s`", type_name(type));
            return type_error(check, range, message);
        }
        expr->scalar.constant = 1;
        return expr->scalar.type = type;
    }
    TokenKind type;
    switch (expr->kind) {
        case EX_INT:
            expr->scalar.constant = 1;
            expr->scalar.value = expr->as.ival;
            type = TK_KW_BOOL;
            break;
        case EX_IDENT: case EX_TYPED: {
            const char *name = reference_name(expr);
            if (expr->kind == EX_TYPED && !value_type(expr->as.typed.type))
                return feature_expr(check, range, "this type is not available for the freestanding target");
            const ScalarLocal *local = find_local(check, name);
            const Stmt *global = !local ? find_global(check->program, name) : NULL;
            if (!local && !global && expr->kind == EX_IDENT && !strcmp(name, "null")) {
                if (!pointer(expected)) return type_error(check, range, "`null` requires a pointer type in context");
                expr->scalar.constant = 1;
                expr->scalar.value = 0;
                type = expected;
                break;
            }
            if (!local && !global) {
                char message[128];
                snprintf(message, sizeof message, "unknown local variable `%.90s`", name);
                return type_error(check, range, message);
            }
            if (global && global->as.decl.dtype.kind == DT_ARRAY)
                return type_error(check, range, "an array must be indexed before use");
            type = local ? local->type : global->as.decl.dtype.base;
            if (expr->kind == EX_TYPED && expr->as.typed.type != type)
                return type_error(check, range, "type prefix does not match the variable declaration");
            expr->scalar.place = 1;
            expr->scalar.global = global != NULL;
            expr->scalar.symbol = local ? local->id : global->scalar_symbol;
            if (local) {
                expr->scalar.place_depth = local->depth;
                expr->scalar.address_depth = local->address_depth;
            }
            break;
        }
        case EX_GROUP:
            type = check_expr(check, expr->as.group.inner, expected);
            expr->scalar = expr->as.group.inner->scalar;
            break;
        case EX_UNARY: {
            if (expr->as.unary.op != TK_MINUS)
                return feature_expr(check, range, "unary operator is not available for the freestanding target");
            type = check_expr(check, expr->as.unary.e, expected);
            if (type == TK_BAD) return TK_BAD;
            if (!scalar(type)) return type_error(check, range, "unary minus requires a scalar operand");
            if (type == TK_KW_BOOL) type = TK_KW_INT;
            const Expr *value = expr->as.unary.e;
            if (value->scalar.constant) {
                if (!try_fold(type, TK_MINUS, 0, value->scalar.value, &expr->scalar.value))
                    return type_error(check, range, "constant `int` arithmetic overflows");
                expr->scalar.constant = 1;
            }
            break;
        }
        case EX_BINARY: {
            TokenKind op = expr->as.binary.op;
            int arithmetic = op == TK_PLUS || op == TK_MINUS || op == TK_STAR;
            int logical = op == TK_AND || op == TK_OR;
            if (op == TK_SLASH || op == TK_MOD)
                return feature_expr(check, range, "division and remainder are not available for the freestanding target yet");
            if (!arithmetic && !logical && op != TK_EQ && op != TK_NEQ && op != TK_LT &&
                op != TK_GT && op != TK_LE && op != TK_GE)
                return feature_expr(check, range, "binary operator is not available for the freestanding target");
            Expr *l = expr->as.binary.l, *r = expr->as.binary.r;
            TokenKind lt, rt, context = arithmetic ? expected : TK_BAD;
            if (!logical && contextual(l) && !contextual(r)) {
                rt = check_expr(check, r, context);
                if (rt == TK_BAD) return TK_BAD;
                lt = check_expr(check, l, rt);
            } else {
                lt = check_expr(check, l, context);
                if (lt == TK_BAD) return TK_BAD;
                rt = check_expr(check, r, logical ? TK_BAD : lt);
            }
            if (lt == TK_BAD || rt == TK_BAD) return TK_BAD;
            if (pointer(lt) || pointer(rt)) {
                if (op != TK_EQ && op != TK_NEQ)
                    return type_error(check, range, "pointers only support equality and inequality");
                if (!match_type(check, range, lt, rt)) return TK_BAD;
                type = TK_KW_BOOL;
                break;
            }
            if (!scalar(lt) || !scalar(rt)) return type_error(check, range, "binary operator requires scalar operands");
            if (!logical && !match_type(check, range, lt, rt)) return TK_BAD;
            type = arithmetic ? (wind_fixed_type(lt) ? lt : TK_KW_INT) : TK_KW_BOOL;
            if (l->scalar.constant && r->scalar.constant) {
                if (!try_fold(type, op, l->scalar.value, r->scalar.value, &expr->scalar.value))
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
        case EX_DOT:
            return feature_expr(check, range, "field access is not available for the freestanding target yet");
        default:
            return feature_expr(check, range, "expression is not supported for the freestanding target");
    }
    return expr->scalar.type = type;
}

static int check_block(TargetCheck *check, const Block *block, int scope, int in_loop);

static int check_condition(const TargetCheck *check, Expr *expr) {
    TokenKind type = check_expr(check, expr, TK_BAD);
    if (type == TK_BAD) return 0;
    if (value_type(type)) return 1;
    type_error(check, at(expr->line, expr->col, 1), "condition requires an integer, `bool`, or pointer");
    return 0;
}

static uint64_t local_address_depths(const TargetCheck *check) {
    uint64_t sum = 0;
    for (int i = 0; i < check->nlocals; i++) sum += (unsigned)check->locals[i].address_depth;
    return sum;
}

static int check_while(TargetCheck *check, const Stmt *stmt) {
    unsigned first_symbol = check->next_local;
    uint64_t before;
    do {
        before = local_address_depths(check);
        check->next_local = first_symbol;
        if (!check_condition(check, stmt->as.whilel.cond) ||
            !check_block(check, &stmt->as.whilel.body, check->nlocals, 1)) return 0;
        // Следующая итерация может увидеть адрес, присвоенный в конце тела.
    } while (local_address_depths(check) != before);
    return 1;
}

static int check_stmt(TargetCheck *check, Stmt *stmt, int scope, int in_loop) {
    if (!check_stmt_feature(check, stmt)) return 0;
    WindRange range = at(stmt->line, stmt->col, 1);
    switch (stmt->kind) {
        case ST_FUNC:
            return unavailable(check, range, "functions must be declared at the top level", NULL);
        case ST_VAR_DECL: {
            if (stmt->as.decl.is_global)
                return unavailable(check, range, "freestanding globals must be declared at the top level", NULL);
            const DeclType *decl = &stmt->as.decl.dtype;
            Expr *init = stmt->as.decl.init;
            if (!init) {
                type_error(check, range, "a freestanding local declaration requires an initializer");
                return 0;
            }
            TokenKind want = decl->kind == DT_INFER ? TK_BAD : decl->base;
            TokenKind type = check_expr(check, init, want);
            if (type == TK_BAD) return 0;
            if (!value_type(type)) {
                type_error(check, at(init->line, init->col, 1), "initializer requires an integer, `bool`, or pointer");
                return 0;
            }
            if (want != TK_BAD && !match_type(check, at(init->line, init->col, 1), want, type)) return 0;
            if (want != TK_BAD) type = want;
            if (!add_local(check, stmt->as.decl.name, type, scope, range)) return 0;
            check->locals[check->nlocals - 1].address_depth = init->scalar.address_depth;
            stmt->scalar_symbol = check->next_local;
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
            TokenKind type = check_expr(check, target, TK_BAD);
            if (type == TK_BAD) return 0;
            if (!target->scalar.place) {
                type_error(check, range, "assignment requires an addressable place");
                return 0;
            }
            if (pointer(type) && op != TK_ASSIGN) {
                type_error(check, range, "compound assignment is not available for pointers");
                return 0;
            }
            WindRange site = at(value->line, value->col, 1);
            if (!match_type(check, site, type, check_expr(check, value, type))) return 0;
            if (pointer(type)) {
                int depth = value->scalar.address_depth;
                if (depth > target->scalar.place_depth) {
                    type_error(check, site, "pointer assignment would outlive a local variable");
                    return 0;
                }
                for (int i = check->nlocals; i-- > 0;) {
                    ScalarLocal *local = &check->locals[i];
                    if (local->id != target->scalar.symbol) continue;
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
            return check_while(check, stmt);
        case ST_RETURN: {
            Expr *value = stmt->as.ret.value;
            TokenKind type = value ? check_expr(check, value, check->result) : TK_KW_VOID;
            if (type == TK_BAD) return 0;
            if (value && check->result == TK_KW_VOID && type == TK_KW_VOID) {
                type_error(check, range, "a void function cannot return an expression");
                return 0;
            }
            if (value && pointer(type) && value->scalar.address_depth != 0) {
                type_error(check, range, "cannot return the address of a local variable");
                return 0;
            }
            return match_type(check, range, check->result, type);
        }
        case ST_EXPR: return check_expr(check, stmt->as.expr.expr, TK_BAD) != TK_BAD;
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

static int check_global(const TargetCheck *check, Stmt *stmt, const WindTargetSpec *profile,
                        uint64_t *static_bytes) {
    WindRange range = at(stmt->line, stmt->col, 6);
    const DeclType *decl = &stmt->as.decl.dtype;
    TokenKind type = decl->base;
    stmt->scalar_type = type;
    uint64_t count = 1;
    uint64_t width = (type == TK_TYPE_U8 ? 8 : type == TK_KW_INT || type == TK_KW_BOOL ? profile->int_bits : 32)
                     / profile->byte_bits;
    if (decl->kind == DT_ARRAY) {
        Expr *size = decl->array_size;
        TokenKind size_type = check_expr(check, size, TK_TYPE_U32);
        if (size_type == TK_BAD) return 0;
        range = at(size->line, size->col, 1);
        if (!scalar(size_type) || size_type == TK_KW_BOOL || !size->scalar.constant || size->scalar.value <= 0) {
            type_error(check, range, "array length must be a positive integer constant");
            return 0;
        }
        count = (uint64_t)size->scalar.value;
        stmt->scalar_count = count;
    } else if (stmt->as.decl.init) {
        Expr *init = stmt->as.decl.init;
        TokenKind actual = check_expr(check, init, type);
        WindRange site = at(init->line, init->col, 1);
        if (!match_type(check, site, type, actual)) return 0;
        if (!init->scalar.constant) {
            type_error(check, site, "global initializer must be a constant expression");
            return 0;
        }
    }
    if (count > (profile->max_static_bytes - *static_bytes) / width) {
        type_error(check, range, "static data exceeds the target size limit");
        return 0;
    }
    *static_bytes += count * width;
    return 1;
}

static int abi_type(TokenKind type) {
    return wind_fixed_type(type) || pointer(type);
}

static int abi_name(const char *name) {
    static const char *const reserved[] = {
        "auto", "break", "case", "char", "const", "continue", "default", "do", "double",
        "else", "enum", "extern", "float", "for", "goto", "if", "inline", "int", "long",
        "register", "restrict", "return", "short", "signed", "sizeof", "static", "struct",
        "switch", "typedef", "union", "unsigned", "void", "volatile", "while",
        "abort", "aligned_alloc", "alloca", "calloc", "exit", "free", "malloc", "realloc",
        "bcmp", "bcopy", "bzero", "explicit_bzero", "setjmp", "longjmp", "strcpy", "strncpy", "strlen",
        "printf", "fprintf", "snprintf", "puts", "putchar"
    };
    static const char *const prefixes[] = {
        "_", "mem", "wind_f_", "wind_g_", "wind_gc", "wind_str", "wind_ffi_", "wgc_", "GC_"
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
    unsigned before = diags->count;
    for (int i = 0; i < program->body.n; i++) {
        Stmt *stmt = program->body.items[i];
        TargetCheck check = {.program = program, .source = stmt->source, .diags = diags};
        stmt->scalar_symbol = (unsigned)i + 1;
        if (stmt->kind == ST_VAR_DECL) {
            const char *name = stmt->as.decl.name;
            if (find_global(program, name) != stmt || find_function(program, name))
                type_error(&check, at(stmt->line, stmt->col, 6), "duplicate global name");
            continue;
        }
        const char *name = stmt->as.func.name;
        if (find_function(program, name) != stmt) {
            type_error(&check, stmt->as.func.name_range, "duplicate function name");
            continue;
        }
        int external = stmt->as.func.linkage != WIND_FUNC_INTERNAL;
        TokenKind ret = stmt->as.func.ret;
        if (external) {
            if (!abi_name(name)) {
                char message[192];
                snprintf(message, sizeof message, "name `%.110s` is reserved in the freestanding ABI", name);
                type_error(&check, stmt->as.func.name_range, message);
            }
            if (ret != TK_KW_VOID && !abi_type(ret))
                type_error(&check, stmt->as.func.type_range, "ABI return types require `i32`, `u32`, `u8`, `ptr[T]`, or `void`");
            for (int j = 0; j < stmt->as.func.nparams; j++) {
                const Param *param = &stmt->as.func.params[j];
                if (!abi_type(param->type))
                    type_error(&check, param->range, "ABI parameters require `i32`, `u32`, `u8`, or `ptr[T]`");
            }
            continue;
        }
        if (!value_type(ret) && ret != TK_KW_VOID) {
            unavailable(&check, stmt->as.func.type_range,
                        "return type is not available for the freestanding target", NULL);
            continue;
        }
        for (int j = 0; j < stmt->as.func.nparams; j++) {
            const Param *param = &stmt->as.func.params[j];
            if (!value_type(param->type))
                unavailable(&check, param->range, "parameter type is not available for the freestanding target", NULL);
        }
    }
    if (diags->count != before) return 0;

    uint64_t static_bytes = 0;
    for (int i = 0; i < program->body.n; i++) {
        Stmt *stmt = program->body.items[i];
        if (stmt->kind != ST_VAR_DECL) continue;
        TargetCheck check = {.program = program, .source = stmt->source, .diags = diags};
        if (!check_global(&check, stmt, profile, &static_bytes)) return 0;
    }

    for (int i = 0; i < program->body.n; i++) {
        Stmt *stmt = program->body.items[i];
        if (stmt->kind != ST_FUNC) continue;
        TargetCheck check = {
            .program = program, .source = stmt->source, .diags = diags,
            .result = stmt->as.func.ret
        };
        int j = 0;
        for (; j < stmt->as.func.nparams; j++) {
            const Param *param = &stmt->as.func.params[j];
            if (!add_local(&check, param->name, param->type, 0, param->range)) break;
        }
        if (j != stmt->as.func.nparams || stmt->as.func.linkage == WIND_FUNC_EXTERN ||
            !check_block(&check, &stmt->as.func.body, 0, 0)) continue;
        if (check.result != TK_KW_VOID && !ast_block_returns(&stmt->as.func.body))
            type_error(&check, stmt->as.func.type_range, "not all paths return a value");
    }
    return diags->count == before;
}
