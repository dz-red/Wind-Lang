// SPDX-License-Identifier: GPL-3.0-only

#include <stdarg.h>
#include <stdlib.h>
#include <string.h>

#include "common/fixedint.h"
#include "common/typebridge.h"
#include "../../runtime/hosted_numeric.h"
#include "sema/hostedcheck.h"
#include "sema/expression.h"

int hosted_check_error(const HostedTypeQuery *q, const char *format, ...) {
    char message[256];
    va_list args;
    va_start(args, format);
    vsnprintf(message, sizeof message, format, args);
    va_end(args);
    wind_diag_emit(q->diags, &(WindDiagnostic){
        .code = WD_CODEGEN, .source = q->source, .primary = hosted_type_range(q), .message = message
    });
    return 0;
}

#define check_error hosted_check_error

static int type_mismatch(const HostedTypeQuery *q, WType want, WType have) {
    return check_error(q, "expected `%s`, found `%s`",
                       hosted_type_name(q->types, want), hosted_type_name(q->types, have));
}

int hosted_check_plain_value(const HostedTypeQuery *q, WType type, const char *context) {
    if (type >= WT_C_RESOURCE_BASE) return check_error(q, "C handles cannot be used %s", context);
    if (type >= WT_C_RECORD_BASE) return check_error(q, "C record values cannot be used %s", context);
    return 1;
}

#define check_non_binding_value hosted_check_plain_value

static int binding_error(const HostedTypeQuery *q, const Expr *expr, const char *message) {
    WindRange range = q->interpolation.line ? q->interpolation :
        (WindRange){.line = expr->line, .col = expr->col};
    wind_diag_emit(q->diags, &(WindDiagnostic){
        .code = WD_NATIVE_CALL, .source = q->source, .primary = range, .message = message
    });
    return 0;
}

static int callback_index(const HostedNames *names, const Expr *arg,
                          const WindCCallback *signature) {
    if (arg->kind != EX_IDENT || hosted_names_value(names, arg->as.ident).elem != WT_UNKNOWN) return -1;
    const Stmt *family[MAX_HOSTED_SYMBOLS];
    int count = hosted_names_family(names, arg->as.ident, family);
    for (int i = 0; i < count; i++) {
        const Stmt *s = family[i];
        if (wind_abi_type_token(wind_builtin_type(s->as.func.ret)) != signature->result || s->as.func.nparams != signature->nargs) continue;
        int j = 0;
        while (j < signature->nargs && wind_abi_type_token(wind_builtin_type(s->as.func.params[j].type)) == signature->args[j]) j++;
        if (j == signature->nargs) {
            ((Expr *)arg)->call_plan.target = s;
            return hosted_names_function_index(names, s);
        }
    }
    return -1;
}

int hosted_check_binding_call(const HostedTypeQuery *q, const HostedNames *names,
                              const Expr *call, const WindCFunction *binding, int in_try, HostedBindingPlan *plan) {
    const Expr *callee = call->as.call.callee;
    char name[160], message[256];
    if (callee->kind == EX_DOT) snprintf(name, sizeof name, "%.70s.%.70s", callee->as.dot.obj->as.ident, binding->name);
    else snprintf(name, sizeof name, "%.150s", callee->as.ident);
    *plan = (HostedBindingPlan){0};
    plan->result_type = hosted_c_result_type(q, binding);
    if (plan->result_type == WT_ERROR) return 0;
    int nargs = 0;
    for (int i = 0; i < binding->nargs; i++) {
        plan->callback[i] = -1;
        if (binding->buffer_lengths[i]) plan->source_buffers[binding->buffer_lengths[i] - 1] |= 1u << i;
    }
    for (int i = 0; i < binding->nargs; i++) {
        TokenKind kind = binding->args[i];
        plan->arg_index[i] = plan->source_buffers[i] || kind == TK_C_RESOURCE_OUT || kind == TK_C_NULL_CSTR_OUT
                                 ? -1 : nargs++;
    }
    if (call->as.call.nargs != nargs) {
        if (!nargs) snprintf(message, sizeof message, "`%s()` expects no arguments", name);
        else snprintf(message, sizeof message, "`%s()` expects %d argument(s), got %d", name, nargs, call->as.call.nargs);
        return binding_error(q, callee, message);
    }
    for (int i = 0; i < binding->nargs; i++) {
        int n = plan->arg_index[i];
        if (n < 0) continue;
        const Expr *arg = call->as.call.args[n];
        if (binding->args[i] == TK_C_CALLBACK) {
            plan->callback[i] = callback_index(names, arg, &binding->callbacks[i]);
            if (plan->callback[i] < 0)
                return binding_error(q, arg, "C callback requires a named Wind function with the exact signature");
            plan->has_callback = 1;
            continue;
        }
        TokenKind elem = wind_c_buffer_element(binding->args[i]);
        int bytes = wind_c_byte_buffer(binding->args[i]);
        if (bytes || elem != TK_BAD) {
            const char *var = arg->kind == EX_IDENT ? arg->as.ident :
                arg->kind == EX_TYPED ? arg->as.typed.name : NULL;
            VType v = hosted_collection_type(q, arg);
            if (v.elem == WT_ERROR) return 0;
            if (bytes && (v.ck != CK_ARRAY || (v.elem != WT_INT && v.elem != WT_FRAC)))
                return binding_error(q, arg, "C byte buffer requires a named `int` or `frac` array");
            if (!bytes && (v.ck != CK_ARRAY || v.elem != hosted_base_type(elem)))
                return binding_error(q, arg, "C buffer requires a named array of the matching element type");
            if (in_try && var && hosted_names_local(names, var))
                return binding_error(q, arg, "local arrays in a function with `try` cannot be borrowed by C");
            continue;
        }
        WType expected = hosted_c_value_type(q, binding->args[i], binding->arg_records[i], binding->arg_resources[i]);
        if (expected == WT_ERROR) return 0;
        plan->arg_types[i] = expected;
        WType actual = hosted_expr_type(q, arg, wind_is_fixed_integer(expected) ? expected : WT_UNKNOWN);
        if (actual == WT_ERROR) return 0;
        if (binding->arg_resources[i]) plan->has_resources = 1;
        if (expected != actual) {
            snprintf(message, sizeof message, "argument %d of `%s()` expects `%s`, found `%s`",
                     n + 1, name, hosted_type_name(q->types, expected), hosted_type_name(q->types, actual));
            return binding_error(q, arg, message);
        }
    }
    return 1;
}

int hosted_printable(WType type) {
    return type == WT_STR || type == WT_FRAC || hosted_is_integer(type);
}

static int one_typo(const char *a, const char *b) {
    while (*a && *a == *b) { a++; b++; }
    if (!*a && !*b) return 0;
    if (*a && !strcmp(a + 1, b)) return 1;
    if (*b && !strcmp(a, b + 1)) return 1;
    if (!*a || !*b) return 0;
    return !strcmp(a + 1, b + 1) || (a[0] == b[1] && a[1] == b[0] && !strcmp(a + 2, b + 2));
}

int hosted_check_interpolation(const HostedTypeQuery *q, const HostedNames *names, const Expr *expr, WType type) {
    if (type == WT_ERROR) return 0;
    if (hosted_printable(type)) return 1;
    char message[256], title[256], note[256], suggestions[384];
    WindDiagnostic diag = {
        .code = WD_INTERPOLATION, .source = q->source, .primary = q->interpolation, .message = message,
        .suggestions = "Check the names and types in the expression. For example, with `str.title = \"Wind\"`,\n"
                       "  write `console.print(\"=== ${title} ===\")`."
    };
    if (type == WT_UNKNOWN)
        snprintf(message, sizeof message, "cannot determine the type of this interpolation expression");
    else
        snprintf(message, sizeof message, "cannot interpolate a value of type `%s`", hosted_type_name(q->types, type));
    if (expr->kind == EX_DOT && expr->as.dot.obj->kind == EX_IDENT) {
        const char *prefix = expr->as.dot.obj->as.ident, *name = expr->as.dot.field;
        VType v = hosted_names_value(names, name);
        const char *expected = hosted_type_name(q->types, v.elem);
        if (v.ck == CK_SCALAR && hosted_names_value(names, prefix).elem == WT_UNKNOWN &&
            hosted_printable(v.elem) && one_typo(prefix, expected)) {
            snprintf(message, sizeof message, "unknown type prefix `%.80s` for `%.120s`", prefix, name);
            snprintf(title, sizeof title, "unknown type prefix `%.80s`", prefix);
            snprintf(note, sizeof note, "`%.120s` is declared as `%s`", name, expected);
            snprintf(suggestions, sizeof suggestions, "Use `${%s.%.120s}` or `${%.120s}`.", expected, name, name);
            diag.title = title;
            diag.note = note;
            diag.suggestions = suggestions;
        }
    }
    wind_diag_emit(q->diags, &diag);
    return 0;
}

static int array_constant(const HostedTypeQuery *q, const Expr *e, int64_t *result) {
    HostedLiteral literal = hosted_integer_literal(q, e, WT_UNKNOWN);
    if (literal.kind == HOSTED_LITERAL_ERROR) return 0;
    if (literal.kind == HOSTED_LITERAL_INT) { *result = literal.value; return 1; }
    if (e->kind == EX_GROUP) return array_constant(q, e->as.group.inner, result);
    int64_t a, b;
    if (e->kind == EX_UNARY) {
        if (!array_constant(q, e->as.unary.e, &a)) return 0;
        return wind_fold_integer(WT_INT, TK_MINUS, 0, a, result) || check_error(q, "integer overflow in array size");
    }
    if (e->kind == EX_BINARY) {
        TokenKind op = e->as.binary.op;
        if (!array_constant(q, e->as.binary.l, &a)) return 0;
        if ((op == TK_AND && !a) || (op == TK_OR && a)) { *result = !!a; return 1; }
        if (!array_constant(q, e->as.binary.r, &b)) return 0;
        switch (op) {
            case TK_PLUS: case TK_MINUS: case TK_STAR:
            case TK_SLASH: case TK_MOD:
            case TK_EQ: case TK_NEQ: case TK_LT: case TK_GT: case TK_LE: case TK_GE:
            case TK_AND: case TK_OR:
                if ((op == TK_SLASH || op == TK_MOD) && !b) return check_error(q, "integer division by zero in array size");
                return wind_fold_integer(WT_INT, op, a, b, result) || check_error(q, "integer overflow in array size");
            default: return check_error(q, "array size requires a constant integer expression");
        }
    }
    return check_error(q, "array size requires a constant integer expression");
}

int hosted_array_size(const HostedTypeQuery *q, const Expr *expr, int64_t *size) {
    return array_constant(q, expr, size) && (*size > 0 || check_error(q, "array size must be positive"));
}

int hosted_block_has_try(const Block *block) {
    for (int i = 0; i < block->n; i++) {
        const Stmt *s = block->items[i];
        switch (s->kind) {
            case ST_TRY: return 1;
            case ST_DEFER: if (hosted_block_has_try(&s->as.defer.body)) return 1; break;
            case ST_IF:
                for (int j = 0; j < s->as.iff.nclauses; j++)
                    if (hosted_block_has_try(&s->as.iff.clauses[j].body)) return 1;
                if (s->as.iff.has_else && hosted_block_has_try(&s->as.iff.else_b)) return 1;
                break;
            case ST_WHILE: if (hosted_block_has_try(&s->as.whilel.body)) return 1; break;
            case ST_REPEAT: if (hosted_block_has_try(&s->as.repeatl.body)) return 1; break;
            case ST_FOR: if (hosted_block_has_try(&s->as.forr.body)) return 1; break;
            case ST_LOCK: case ST_LOOP: if (hosted_block_has_try(&s->as.loopl.body)) return 1; break;
            default: break;
        }
    }
    return 0;
}

static VType declared_type(HostedTypes *types, const DeclType *d) {
    if (d->nominal < 0 && d->kind == DT_SCALAR) return vt_scalar(d->nominal);
    switch (d->kind) {
        case DT_ARRAY: return (VType){CK_ARRAY, wind_builtin_type(d->base), WT_UNKNOWN};
        case DT_LIST: {
            TypeId elem = d->nominal < 0 ? d->nominal : wind_builtin_type(d->base);
            for (unsigned i = 1; i < d->list_depth; i++) {
                if (elem == WT_ERROR) break;
                elem = hosted_type_id(types, (VType){CK_LIST, elem, WT_UNKNOWN});
            }
            return (VType){CK_LIST, elem, WT_UNKNOWN};
        }
        case DT_DICT: return (VType){CK_DICT, wind_builtin_type(d->val), wind_builtin_type(d->key)};
        default: return vt_scalar(wind_builtin_type(d->base));
    }
}

static int valid_declared_type(VType v) {
    return v.elem != WT_UNKNOWN && v.elem != WT_VOID && v.elem != WT_ERROR && v.elem != WT_NULL &&
           (v.ck != CK_DICT || (v.key != WT_UNKNOWN && v.key != WT_VOID));
}

int hosted_register_globals(HostedTypes *types, HostedNames *names, const Program *program, WindDiagnostics *diags) {
    for (int i = 0; i < program->nglobals; i++) {
        const Stmt *s = program->globals[i];
        HostedTypeQuery q = {types, diags, s->source, {.line = s->line, .col = s->col}, {0}};
        const DeclType *d = &s->as.decl.dtype;
        VType type = declared_type(types, d);
        if (type.ck == CK_LIST || type.ck == CK_DICT) (void)hosted_type_id(types, type);
        if (d->kind != DT_INFER && !valid_declared_type(type))
            return check_error(&q, "unknown type of global '%s'", s->as.decl.name);
        if (!hosted_names_add_global(names, s, type))
            return check_error(&q, "too many variables");
    }
    for (int i = 0; i < program->nglobals; i++) {
        const Stmt *s = program->globals[i];
        HostedTypeQuery q = {types, diags, s->source, {.line = s->line, .col = s->col}, {0}};
        HostedSymbol *binding = hosted_names_global(names, s);
        hosted_names_set_module(names, s->module);
        if (s->as.decl.dtype.kind == DT_INFER) {
            VType type = hosted_type_view(types, hosted_expr_type(&q, s->as.decl.init, WT_UNKNOWN));
            if (type.elem == WT_ERROR) return 0;
            if (!valid_declared_type(type)) return check_error(&q, "cannot infer type of global '%s'", s->as.decl.name);
            binding->value = type;
        } else if (binding->value.ck == CK_SCALAR && program->nnative && s->as.decl.init) {
            WType actual = hosted_expr_type(&q, s->as.decl.init, binding->value.elem);
            if (actual == WT_ERROR || !check_non_binding_value(&q, actual, "in a scalar declaration; use var")) return 0;
        }
    }
    hosted_names_set_module(names, 0);
    return 1;
}

int hosted_normalize_member_decl(const HostedTypeQuery *q, const HostedNames *names, Stmt *s) {
    const DeclType *dt = &s->as.decl.dtype;
    if (s->as.decl.is_global || s->as.decl.is_const || dt->kind != DT_SCALAR || !hosted_is_fixed(wind_builtin_type(dt->base))) return 0;
    const char *prefix = dt->base.spelling;
    VType receiver = hosted_names_value(names, prefix);
    if (!(receiver.ck == CK_SCALAR && hosted_record_type(q->types, receiver.elem)) &&
        (s->as.decl.init || strcmp(s->as.decl.name, "len") ||
         !(receiver.ck == CK_LIST || receiver.ck == CK_DICT || (receiver.ck == CK_SCALAR && receiver.elem == WT_STR))))
        return 0;
    char *name = malloc(strlen(prefix) + 1);
    if (!name) { perror("allocate member receiver"); exit(1); }
    Expr *owner = ast_ident(strcpy(name, prefix), s->line, s->col);
    Expr *member = ast_dot(owner, s->as.decl.name, s->line, s->col);
    Expr *rhs = s->as.decl.init;
    memset(&s->as, 0, sizeof s->as);
    s->kind = rhs ? ST_ASSIGN : ST_EXPR;
    if (rhs) {
        s->as.assign.target = member;
        s->as.assign.value = rhs;
        s->as.assign.op = TK_ASSIGN;
    } else s->as.expr.expr = member;
    return 1;
}

int hosted_local_decl_type(const HostedTypeQuery *q, const HostedNames *names, const Stmt *s,
                            int check_bindings, VType *type) {
    if (s->as.decl.is_global) return check_error(q, "global declarations must be at the top level");
    const DeclType *d = &s->as.decl.dtype;
    const char *name = s->as.decl.name;
    if (hosted_names_current(names, name)) return check_error(q, "variable '%s' is already declared in this scope", name);
    *type = declared_type(q->types, d);
    if (type->ck == CK_LIST || type->ck == CK_DICT) (void)hosted_type_id(q->types, *type);
    if (d->kind == DT_ARRAY) {
        if (!valid_declared_type(*type)) return check_error(q, "unknown array type '%s'", name);
    } else if (d->kind == DT_LIST || d->kind == DT_DICT) {
        if (!valid_declared_type(*type))
            return check_error(q, "unknown collection type '%s'", name);
    } else {
        if (d->kind == DT_INFER) *type = hosted_type_view(q->types, hosted_expr_type(q, s->as.decl.init, WT_UNKNOWN));
        else if (check_bindings) {
            WType actual = hosted_expr_type(q, s->as.decl.init, type->elem);
            if (actual == WT_ERROR || !check_non_binding_value(q, actual, "in a scalar declaration; use var")) return 0;
        }
        if (type->elem == WT_ERROR) return 0;
        if (type->elem == WT_VOID || type->elem == WT_UNKNOWN || type->elem == WT_NULL)
            return check_error(q, "cannot infer type of variable '%s'", name);
    }
    return 1;
}

static int check_scalar(const HostedTypeQuery *q, const Expr *expr) {
    while (expr->kind == EX_GROUP) expr = expr->as.group.inner;
    if (expr->kind == EX_LIST || expr->kind == EX_DICT)
        return check_error(q, "expected a scalar value, found a collection");
    VType value = hosted_collection_type(q, expr);
    if (value.elem == WT_ERROR) return 0;
    if (value.ck != CK_SCALAR)
        return check_error(q, "expected a scalar value, found a collection");
    return 1;
}

int hosted_check_fixed_match(const HostedTypeQuery *q, WType want, WType have) {
    return hosted_fixed_match(want, have) || type_mismatch(q, want, have);
}

int hosted_check_collection_value(const HostedTypeQuery *q, WType want, WType have, const char *role) {
    if (!strcmp(role, "list element") && !check_non_binding_value(q, have, "as list elements"))
        return 0;
    return wind_value_compatible(hosted_types_program(q->types), want, have) ||
           check_error(q, "%s: expected `%s`, found `%s`", role,
                       hosted_type_name(q->types, want), hosted_type_name(q->types, have));
}

int hosted_check_dictionary_value(const HostedTypeQuery *q, WType want, const Expr *expr, const char *role) {
    WType have = hosted_expr_type(q, expr, WT_UNKNOWN);
    return have != WT_ERROR && check_non_binding_value(q, have, "as dictionary keys or values") &&
           hosted_check_collection_value(q, want, have, role);
}

int hosted_check_index(const HostedTypeQuery *q, const Expr *index, CKind kind) {
    WType type = hosted_expr_type(q, index, WT_UNKNOWN);
    if (type == WT_ERROR) return 0;
    return (kind == CK_ARRAY ? hosted_is_integer(type) : hosted_is_legacy_int(type)) ||
           check_error(q, "collection index: expected an integer, found `%s`", hosted_type_name(q->types, type));
}

int hosted_check_unary(const HostedTypeQuery *q, const Expr *arg, WType operand) {
    if (!check_non_binding_value(q, operand, "with operators") || !check_scalar(q, arg)) return 0;
    return wind_unary_type(operand) != WT_ERROR ||
           check_error(q, "unary minus requires a numeric operand");
}

int hosted_check_binary(const HostedTypeQuery *q, const Program *p, const Expr *expr, HostedBinaryType type) {
    WType left = type.left, right = type.right;
    TokenKind op = expr->as.binary.op;
    if (!check_non_binding_value(q, left, "with operators") ||
        !check_non_binding_value(q, right, "with operators") ||
        !check_scalar(q, expr->as.binary.l) || !check_scalar(q, expr->as.binary.r))
        return 0;
    if (!wind_fixed_match(left, right) && op != TK_SLASH && op != TK_MOD && op != TK_AND && op != TK_OR)
        return type_mismatch(q, left, right);
    const char *problem = wind_check_binary(p, op, left, right);
    return !problem || check_error(q, "%s", problem);
}

/* Только арифметика литералов; вызовы и переменные проверяются в рантайме. */
static int constant_number(const Expr *expr, double *value, int *fractional) {
    if (expr->kind == EX_GROUP) return constant_number(expr->as.group.inner, value, fractional);
    if (expr->kind == EX_FRAC) {
        *value = expr->as.fval; *fractional = 1; return 1;
    }
    if (expr->kind == EX_INT) {
        int64_t integer;
        if (expr->integer.is_bool) integer = expr->as.ival;
        else if (!wind_integer_value(WT_INT, expr, 0, &integer)) return 0;
        *value = (double)integer; *fractional = 0; return 1;
    }
    if (expr->kind == EX_UNARY && expr->as.unary.op == TK_MINUS) {
        const Expr *operand = expr->as.unary.e;
        while (operand->kind == EX_GROUP) operand = operand->as.group.inner;
        if (operand->kind == EX_INT && !operand->integer.is_bool) {
            int64_t integer;
            if (!wind_integer_value(WT_INT, operand, 1, &integer)) return 0;
            *value = (double)integer; *fractional = 0; return 1;
        }
        if (!constant_number(operand, value, fractional)) return 0;
        *value = -*value;
        return *fractional || (*value >= INT32_MIN && *value <= INT32_MAX);
    }
    if (expr->kind != EX_BINARY) return 0;
    double left, right;
    int lf, rf;
    if (!constant_number(expr->as.binary.l, &left, &lf) ||
        !constant_number(expr->as.binary.r, &right, &rf)) return 0;
    *fractional = lf || rf;
    switch (expr->as.binary.op) {
        case TK_PLUS: *value = left + right; break;
        case TK_MINUS: *value = left - right; break;
        case TK_STAR: *value = left * right; break;
        case TK_SLASH:
            if (right == 0.0) return 0;
            *value = *fractional ? left / right : (double)((int64_t)left / (int64_t)right);
            break;
        case TK_MOD:
            if (*fractional || right == 0.0 || (left == INT32_MIN && right == -1.0)) return 0;
            *value = (double)((int64_t)left % (int64_t)right);
            break;
        default: return 0;
    }
    return *fractional || (*value >= INT32_MIN && *value <= INT32_MAX);
}

static int check_int_conversion(const HostedTypeQuery *q, const Expr *expr, WType have) {
    int32_t result;
    if (have == WT_FRAC) {
        double value;
        int fractional;
        if (constant_number(expr, &value, &fractional) && !wind_frac_to_int32(value, &result))
            return check_error(q, "frac to int conversion out of range");
    } else if (have == WT_STR) {
        while (expr->kind == EX_GROUP) expr = expr->as.group.inner;
        if (expr->kind == EX_STR && !wind_parse_int32(expr->as.sval, &result))
            return check_error(q, "invalid or out-of-range integer string");
    }
    return 1;
}

int hosted_check_conversion(const HostedTypeQuery *q, const Expr *call, WType target,
                            HostedConversion *plan) {
    const Expr *callee = call->as.call.callee;
    const Expr *expr;
    if (callee->kind == EX_DOT) {
        if (call->as.call.nargs != 0)
            return check_error(q, "`.%.150s` expects no arguments", callee->as.dot.field);
        expr = callee->as.dot.obj;
    } else {
        if (call->as.call.nargs != 1)
            return check_error(q, "`%.150s` expects exactly one argument", callee->as.ident);
        expr = call->as.call.args[0];
    }
    WType expected = hosted_is_fixed(target) ? wind_cast_literal_type(expr) : WT_UNKNOWN;
    WType have = hosted_expr_type(q, expr, expected);
    if (have == WT_ERROR || !check_scalar(q, expr)) return 0;
    if (hosted_is_fixed(target)) {
        if (!hosted_is_integer(have))
            return check_error(q, "integer conversion requires an integer or `bool` operand");
    } else if (!check_non_binding_value(q, have, "as arguments to non-binding functions")) {
        return 0;
    } else if (target == WT_STR) {
        if (have != WT_STR && !wind_is_numeric(have))
            return check_error(q, "str(): cannot determine argument type");
    } else if (!wind_is_numeric(have) && have != WT_STR && have != WT_UNKNOWN) {
        return check_error(q, "cannot convert `%s` to `%s`",
                           hosted_type_name(q->types, have), hosted_type_name(q->types, target));
    }
    if (target == WT_INT && !check_int_conversion(q, expr, have)) return 0;
    *plan = (HostedConversion){have, expected, target};
    return 1;
}

int hosted_check_store_conversion(const HostedTypeQuery *q, const Expr *expr) {
    return expr->implicit_conversion != WIND_CONVERT_FRAC_TO_INT || check_int_conversion(q, expr, WT_FRAC);
}

int wind_check_hosted_call(const HostedTypeQuery *q, const Stmt *func, int nargs) {
    int expected = func->as.func.nparams;
    if (nargs == expected) return 1;
    return check_error(q, "`%s` expects %d argument(s), got %d", func->as.func.name, expected, nargs);
}

int wind_check_hosted_argument(const HostedTypeQuery *q, const Stmt *func, int index, Expr *arg) {
    WType want = func->as.func.params[index].resolved, have = arg->resolved_type;
    if (want >= WT_C_RESOURCE_BASE && want == have && arg->ownership == WIND_UNIQUE &&
        func->as.func.params[index].type.ownership == WIND_UNIQUE) return 1;
    if (!check_non_binding_value(q, have, "as arguments to non-binding functions")) return 0;
    if (!wind_bind_value(hosted_types_program(q->types), arg, want, 0)) {
        return check_error(q, "argument %d of `%s`: expected `%s`, found `%s`",
                           index + 1, func->as.func.name, hosted_type_name(q->types, want),
                           hosted_type_name(q->types, have));
    }
    return 1;
}

int wind_check_hosted_return(const HostedTypeQuery *q, const Stmt *func, const Stmt *stmt) {
    WType want = func->as.func.result_type;
    Expr *value = stmt->as.ret.value;
    WType have = value ? value->resolved_type : WT_VOID;
    const Program *p = hosted_types_program(q->types);
    if (wind_return_compatible(p, want, value, have)) return !value || wind_bind_value(p, value, want, 0);

    const char *expected = hosted_type_name(q->types, want), *actual = hosted_type_name(q->types, have);
    char message[256], expected_label[48], actual_label[48], note[192];
    if (want == WT_VOID)
        snprintf(message, sizeof message, "a void function cannot return a value");
    else
        snprintf(message, sizeof message, "expected `%s`, found `%s` in function `%.140s`",
                 expected, actual, func->as.func.name);
    snprintf(expected_label, sizeof expected_label, "expected `%s`", expected);
    snprintf(actual_label, sizeof actual_label, "found `%s`", actual);
    snprintf(note, sizeof note, "function `%.120s` declares a return type of `%s`", func->as.func.name, expected);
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
    wind_diag_emit(q->diags, &(WindDiagnostic){
        .code = WD_RETURN, .source = func->source,
        .primary = stmt->as.ret.range, .secondary = func->as.func.ret.range,
        .message = message, .title = "return type mismatch",
        .label = actual_label, .secondary_label = expected_label, .note = note,
        .suggestions = suggestions
    });
    return 0;
}
