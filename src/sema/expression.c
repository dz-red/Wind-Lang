// SPDX-License-Identifier: GPL-3.0-only

#include "sema/expression.h"
#include "common/fixedint.h"
#include "sema/nominal.h"
#include "sema/signature.h"
#include <string.h>

static int check_structure(const WindExpressionContext *c, Expr *e, TypeId expected) {
    const WindStruct *s = wind_struct_by_id(c->program, expected);
    if (!wind_bind_struct_literal(s, e, c->source, c->diags)) return 0;
    for (int i = 0; i < e->as.structure.n; i++)
        if (!c->check_field_value(c->context, e->as.structure.values[i], s->fields[e->as.structure.slots[i]].resolved))
            return 0;
    return 1;
}

int wind_check_expression(const WindExpressionContext *c, Expr *e, TypeId expected) {
    TypeId type = WT_ERROR;
    VType view = {CK_SCALAR, WT_ERROR, WT_UNKNOWN};
    WindLiteralStatus literal = wind_scalar_literal(e, expected, &type, &e->scalar.value);
    if (literal == WIND_LITERAL_RANGE) {
        char message[128];
        snprintf(message, sizeof message, "integer literal does not fit in `%s`", wind_builtin_type_name(type));
        wind_diag_emit(c->diags, &(WindDiagnostic){.code = c->type_code, .source = c->source,
            .primary = c->site, .message = message});
        return 0;
    }
    if (literal == WIND_LITERAL_VALUE) {
        e->scalar.constant = 1;
        view.elem = type;
    } else if (e->kind == EX_STRUCT) {
        if (!check_structure(c, e, expected)) return 0;
        type = expected;
        view.elem = expected;
    } else if (!c->check_target_form(c->context, e, expected, &type, &view)) return 0;
    wind_resolve_expression(e, type, view);
    return e->sem_checked;
}

int wind_resolve_field(const Program *program, Expr *e, TypeId owner, TypeId *type) {
    return wind_lookup_field(program, owner, e->as.dot.field, &e->field, type);
}

void wind_resolve_expression(Expr *e, TypeId type, VType view) {
    e->resolved_type = type;
    e->resolved_view = view;
    e->sem_checked = type != WT_ERROR && type != WT_UNKNOWN && view.elem != WT_ERROR;
    e->place = (WindPlace){0};
    if (!e->sem_checked) return;
    if (e->kind == EX_GROUP) e->place = e->as.group.inner->place;
    else if (e->global_slot || ((e->kind == EX_IDENT || e->kind == EX_TYPED || e->kind == EX_DOT) && e->symbol))
        e->place = (WindPlace){WIND_PLACE_SLOT, e, NULL, e->binding_const};
    else if (e->kind == EX_DOT && e->field.reference)
        e->place = (WindPlace){WIND_PLACE_FIELD, e, NULL, 0};
    else if (e->kind == EX_DOT && (e->field.owner < 0 || e->record_field) && e->as.dot.obj->place.kind)
        e->place = (WindPlace){WIND_PLACE_FIELD, e->as.dot.obj->place.root, e->as.dot.obj->place.list_slot, e->as.dot.obj->place.read_only};
    else if (e->kind == EX_INDEX) {
        CKind collection = e->as.index.coll->resolved_view.ck;
        if (collection != CK_SCALAR)
            e->place = (WindPlace){WIND_PLACE_ELEMENT, e, collection == CK_LIST ? e : NULL,
                collection == CK_ARRAY && e->as.index.coll->place.read_only};
    } else if (e->kind == EX_CALL && e->call_plan.form == WIND_CALL_DEREF)
        e->place = (WindPlace){WIND_PLACE_INDIRECT, e, NULL, 0};
}

void wind_bind_call(Expr *e, const Stmt *target, const Expr *receiver) {
    e->call_plan = (WindCallPlan){.target = target, .receiver = receiver, .nargs = e->as.call.nargs};
}

const Stmt *wind_next_call_target(const Program *p, const WindCallPlan *plan, int *cursor) {
    if (plan->form != WIND_CALL_DISPATCH) {
        if (*cursor) return NULL;
        *cursor = 1;
        return plan->target;
    }
    while (*cursor < p->nstructures) {
        const WindStruct *s = &p->structures[(*cursor)++];
        if (s->kind != WIND_NOMINAL_CLASS || s->abstract ||
            wind_reference_distance(p, plan->receiver->resolved_type, s->id) < 0) continue;
        const Stmt *implementation = s->dispatch[plan->dispatch];
        if (implementation) return implementation;
    }
    return NULL;
}

int wind_plan_fixed_cast(Expr *call, TypeId type) {
    if (!wind_is_integer(type)) return 0;
    call->call_plan = (WindCallPlan){.form = WIND_CALL_FIXED_CAST, .nargs = 1};
    return 1;
}

int wind_fold_integer(TypeId type, TokenKind op, int64_t a, int64_t b, int64_t *out) {
    switch (op) {
        case TK_EQ: *out = a == b; return 1;
        case TK_NEQ: *out = a != b; return 1;
        case TK_LT: *out = a < b; return 1;
        case TK_LE: *out = a <= b; return 1;
        case TK_GT: *out = a > b; return 1;
        case TK_GE: *out = a >= b; return 1;
        case TK_AND: *out = a && b; return 1;
        case TK_OR: *out = a || b; return 1;
        case TK_PLUS: case TK_MINUS: case TK_STAR: break;
        case TK_SLASH: case TK_MOD:
            if (!b || (a == INT32_MIN && b == -1)) return 0;
            *out = op == TK_SLASH ? a / b : a % b;
            return 1;
        default: return 0;
    }
    if (!wind_is_fixed_integer(type)) {
        int64_t v = op == TK_PLUS ? a + b : op == TK_MINUS ? a - b : a * b;
        if (v < INT32_MIN || v > INT32_MAX) return 0;
        *out = v;
        return 1;
    }
    uint64_t x = (uint64_t)a, y = (uint64_t)b;
    uint32_t bits = (uint32_t)(op == TK_PLUS ? x + y : op == TK_MINUS ? x - y : x * y);
    if (type == WT_U8) *out = (uint8_t)bits;
    else if (type == WT_I32 && bits > INT32_MAX) *out = (int64_t)bits - INT64_C(4294967296);
    else *out = bits;
    return 1;
}

int wind_constant_integer(const Expr *e, int64_t *out) {
    if (!wind_is_integer(e->resolved_type) && e->resolved_type != WT_BOOL) return 0;
    if (e->scalar.constant) { *out = e->scalar.value; return 1; }
    if (e->kind == EX_GROUP) return wind_constant_integer(e->as.group.inner, out);
    int64_t a, b;
    if (e->kind == EX_UNARY && wind_constant_integer(e->as.unary.e, &a)) {
        if (e->as.unary.op == TK_MINUS) return wind_fold_integer(e->resolved_type, TK_MINUS, 0, a, out);
    }
    if (e->kind == EX_BINARY && wind_constant_integer(e->as.binary.l, &a)) {
        TokenKind op = e->as.binary.op;
        if ((op == TK_AND && !a) || (op == TK_OR && a)) { *out = !!a; return 1; }
        if (wind_constant_integer(e->as.binary.r, &b))
            return wind_fold_integer(e->resolved_type, op, a, b, out);
    }
    if (e->kind == EX_CALL && e->call_plan.form == WIND_CALL_FIXED_CAST &&
        wind_constant_integer(e->as.call.args[0], &a))
        return wind_fold_integer(e->resolved_type, TK_PLUS, 0, a, out);
    return 0;
}

WindLiteralStatus wind_scalar_literal(const Expr *e, TypeId expected, TypeId *type, int64_t *value) {
    const Expr *digits;
    int negative;
    if (wind_integer_literal(e, &digits, &negative)) {
        *type = wind_is_fixed_integer(expected) ? expected : WT_INT;
        return wind_integer_value(*type, digits, negative, value) ? WIND_LITERAL_VALUE : WIND_LITERAL_RANGE;
    }
    if (e->kind == EX_INT && e->integer.is_bool) {
        *type = WT_BOOL;
        *value = e->as.ival;
        return WIND_LITERAL_VALUE;
    }
    return WIND_LITERAL_NONE;
}

static int legacy_integer(TypeId t) { return t == WT_INT || t == WT_BOOL; }
int wind_is_integer(TypeId t) { return legacy_integer(t) || wind_is_fixed_integer(t); }
int wind_is_numeric(TypeId t) { return wind_is_integer(t) || t == WT_FRAC; }
int wind_wrap_operator(TokenKind op) { return op == TK_PLUS || op == TK_MINUS || op == TK_STAR; }

int wind_fixed_match(TypeId want, TypeId have) {
    return want == have || (!wind_is_fixed_integer(want) && !wind_is_fixed_integer(have));
}

int wind_value_compatible(const Program *p, TypeId want, TypeId have) {
    if (want == WT_ERROR || want == WT_UNKNOWN || have == WT_ERROR || have == WT_UNKNOWN) return 0;
    return want == have || (legacy_integer(want) && legacy_integer(have)) ||
           (want == WT_FRAC && legacy_integer(have)) || (want == WT_BOOL && have == WT_FRAC) ||
           wind_reference_distance(p, want, have) >= 0;
}

int wind_bind_value(const Program *p, Expr *value, TypeId want, int scalar_store) {
    TypeId have = value->resolved_type;
    if (have == WT_VOID || (!wind_value_compatible(p, want, have) &&
        !(scalar_store && want == WT_INT && have == WT_FRAC))) return 0;
    value->implicit_conversion = want == WT_BOOL ? WIND_CONVERT_BOOL :
        want == WT_INT && have == WT_FRAC ? WIND_CONVERT_FRAC_TO_INT : WIND_CONVERT_NONE;
    return 1;
}

int wind_return_compatible(const Program *p, TypeId want, const Expr *value, TypeId have) {
    return want == WT_VOID ? !value : value && wind_value_compatible(p, want, have);
}

const char *wind_check_store_place(const Expr *target, const Stmt *function) {
    while (target->kind == EX_GROUP) target = target->as.group.inner;
    SymbolId self = function ? function->as.func.self_symbol : 0;
    if (function && function->as.func.constructor) self = function->as.func.body.items[0]->symbol;
    if (self && target->symbol == self) return "cannot assign to self";
    if (!target->place.kind) return "assignment requires an addressable place";
    if (target->place.read_only) return "cannot assign through const variable";
    return NULL;
}

const char *wind_check_compound(TypeId want, TypeId have, TokenKind op) {
    if (op == TK_ASSIGN) return NULL;
    if (!wind_is_numeric(want) || !wind_is_numeric(have)) return "compound assignment requires numeric operands";
    if (wind_is_fixed_integer(want) && op == TK_SLASH_EQ) return "division is not available for fixed-width integers";
    if (legacy_integer(want) && !legacy_integer(have)) return "integer compound assignment requires an integer value";
    return NULL;
}

int wind_bind_store(const Program *p, Stmt *s, int scalar_store) {
    TypeId want = s->as.assign.target->resolved_type;
    Expr *value = s->as.assign.value;
    if (!wind_bind_value(p, value, want, scalar_store)) return 0;
    s->as.assign.plan = (WindStorePlan){.type = want};
    if (s->as.assign.op != TK_ASSIGN && value->implicit_conversion == WIND_CONVERT_BOOL) {
        s->as.assign.plan.result_conversion = WIND_CONVERT_BOOL;
        value->implicit_conversion = WIND_CONVERT_NONE;
    }
    return 1;
}

const char *wind_check_flow(TypeId type, int condition) {
    if (condition) return type == WT_BOOL ? NULL : "condition requires `bool`";
    return type == WT_INT || wind_is_fixed_integer(type) ? NULL : "loop bound requires an integer";
}

TypeId wind_unary_type(TypeId operand) {
    return operand == WT_BOOL ? WT_INT : wind_is_numeric(operand) ? operand : WT_ERROR;
}

TypeId wind_binary_type(TypeId left, TypeId right, TokenKind op) {
    if (wind_wrap_operator(op) && wind_is_fixed_integer(left)) return left;
    switch (op) {
        case TK_EQ: case TK_NEQ: case TK_LT: case TK_GT: case TK_LE: case TK_GE:
        case TK_AND: case TK_OR: return WT_BOOL;
        default: break;
    }
    if (op == TK_PLUS && (left == WT_STR || right == WT_STR)) return WT_STR;
    return left == WT_FRAC || right == WT_FRAC ? WT_FRAC : WT_INT;
}

const char *wind_check_binary(const Program *p, TokenKind op, TypeId left, TypeId right) {
    int equal = op == TK_EQ || op == TK_NEQ;
    if (op == TK_AND || op == TK_OR)
        return left == WT_BOOL && right == WT_BOOL ? NULL : "logical operators require `bool` operands";
    if (wind_is_reference(p, left) || wind_is_reference(p, right) || left == WT_NULL || right == WT_NULL) {
        if (!equal) return "references only support equality and inequality";
        if (wind_is_reference(p, left) && wind_is_reference(p, right)) return NULL;
        return (left == WT_NULL && right == WT_NULL) || wind_reference_distance(p, left, right) >= 0 || wind_reference_distance(p, right, left) >= 0 ?
            NULL : "reference equality requires compatible types";
    }
    const WindStruct *l = wind_struct_by_id(p, left), *r = wind_struct_by_id(p, right);
    if (l || r) {
        if (l != r || !equal) return "structure equality requires the same nominal type";
        return l->equatable ? NULL : "structure has a field that does not support equality";
    }
    if (wind_type_pointee(left) != WT_UNKNOWN || wind_type_pointee(right) != WT_UNKNOWN) {
        if (!equal) return "pointers only support equality and inequality";
        return left == right ? NULL : "pointer equality requires matching pointer types";
    }
    if (wind_is_fixed_integer(left) || wind_is_fixed_integer(right)) {
        if (op == TK_SLASH || op == TK_MOD) return "division and remainder are not available for fixed-width integers";
        return left == right ? NULL : "fixed-width operands require matching types";
    }
    if (op == TK_MOD && (!legacy_integer(left) || !legacy_integer(right))) return "remainder requires integer operands";
    if (left == WT_STR || right == WT_STR) {
        if (op != TK_PLUS && !equal) return "strings only support '+', '==' and '!=' with strings";
        return left == right ? NULL : "string operators require two string operands";
    }
    if (equal && left == WT_JSON && right == WT_JSON) return NULL;
    return wind_is_numeric(left) && wind_is_numeric(right) ? NULL : "operator requires numeric operands";
}

static int contextual_operand(const Expr *e, int contextual_null) {
    const Expr *digits;
    int negative;
    if (wind_integer_literal(e, &digits, &negative)) return 1;
    while (e->kind == EX_GROUP) e = e->as.group.inner;
    return contextual_null && e->kind == EX_IDENT && !strcmp(e->as.ident, "null");
}

int wind_binary_operands(const Expr *e, TypeId expected, int contextual_null,
                         TypeId (*type)(void *, const Expr *, TypeId), void *context, TypeId *left, TypeId *right) {
    int logical = e->as.binary.op == TK_AND || e->as.binary.op == TK_OR;
    if (!wind_wrap_operator(e->as.binary.op)) expected = WT_UNKNOWN;
    if (!logical && contextual_operand(e->as.binary.l, contextual_null) && !contextual_operand(e->as.binary.r, contextual_null)) {
        *right = type(context, e->as.binary.r, expected);
        if (*right == WT_ERROR) return 0;
        *left = type(context, e->as.binary.l, *right);
    } else {
        *left = type(context, e->as.binary.l, expected);
        if (*left == WT_ERROR) return 0;
        *right = type(context, e->as.binary.r, logical ? WT_UNKNOWN : *left);
    }
    return *left != WT_ERROR && *right != WT_ERROR;
}

WindMemberStatus wind_member_call(const Program *p, const WindSource *source, unsigned module,
                                 const Stmt *scope, const Expr *callee,
                                 int (*value)(void *, const char *), TypeId (*type)(void *, const Expr *),
                                 void *context, WindMemberCall *out) {
    *out = (WindMemberCall){.name.owner = WT_UNKNOWN};
    char path[1024];
    int qualified = ast_qualified_name(callee, path, sizeof path);
    if (callee->kind == EX_DOT && scope && scope->as.func.object_receiver &&
        callee->as.dot.obj->kind == EX_IDENT && !strcmp(callee->as.dot.obj->as.ident, "super")) {
        const WindStruct *s = wind_nominal_by_id(p, scope->as.func.owner_type);
        out->super_call = 1;
        out->name = (WindCallableName){.owner = s->base, .name = strcmp(callee->as.dot.field, "constructor") ? callee->as.dot.field : NULL};
        return WIND_MEMBER_FOUND;
    }
    TypeId owner = qualified ? wind_find_nominal(p, path, source, scope) : WT_UNKNOWN;
    if (owner != WT_UNKNOWN) {
        out->name.owner = owner;
        path[strcspn(path, ".")] = '\0';
        if (value(context, path)) return WIND_MEMBER_AMBIGUOUS;
    } else if (callee->kind == EX_DOT) {
        const Expr *receiver = callee->as.dot.obj;
        if (qualified && wind_function_family(p, module, scope, path, NULL, 0)) {
            path[strcspn(path, ".")] = '\0';
            return value(context, path) ? WIND_MEMBER_AMBIGUOUS : WIND_MEMBER_NONE;
        }
        char prefix[1024];
        if (ast_qualified_name(receiver, prefix, sizeof prefix)) {
            TypeId t = wind_find_nominal(p, prefix, source, scope);
            if (wind_is_reference(p, t)) {
                prefix[strcspn(prefix, ".")] = 0;
                out->name = (WindCallableName){.owner = t, .name = callee->as.dot.field, .static_member = 1};
                return value(context, prefix) ? WIND_MEMBER_AMBIGUOUS : WIND_MEMBER_FOUND;
            }
        }
        if (receiver->kind == EX_IDENT && !value(context, receiver->as.ident)) return WIND_MEMBER_NONE;
        TypeId t = type(context, receiver);
        if (t == WT_ERROR) return WIND_MEMBER_ERROR;
        if (wind_is_nominal(p, t)) {
            out->receiver = receiver;
            out->name = (WindCallableName){t, callee->as.dot.field};
        }
    }
    return out->name.owner == WT_UNKNOWN ? WIND_MEMBER_NONE : WIND_MEMBER_FOUND;
}

const char *wind_check_member_call(const Program *p, const Stmt *scope, const Expr *call,
                                  const WindMemberCall *m, const Stmt *target) {
    if (m->super_call && m->name.owner == WT_UNKNOWN) return "super requires a base class";
    if (!target) return !m->name.name ? "type has no matching constructor" : "unknown member method";
    TypeId receiver = m->receiver ? m->receiver->resolved_type : WT_UNKNOWN;
    if (!wind_member_access(p, scope, target->as.func.owner_type, receiver, target->as.func.access))
        return "member is not accessible";
    if (target->as.func.constructor) {
        if (m->super_call) {
            if (!scope->as.func.constructor || scope->as.func.body.n < 3 ||
                scope->as.func.body.items[1]->kind != ST_EXPR || scope->as.func.body.items[1]->as.expr.expr != call)
                return "super.constructor is only allowed as the first step of a derived constructor";
        } else if (wind_nominal_by_id(p, target->as.func.owner_type)->abstract) return "cannot instantiate an abstract class";
    } else if (m->super_call && (scope->as.func.constructor || target->as.func.no_body)) {
        return "super method requires an implemented method outside construction";
    } else if (m->receiver && !target->as.func.object_receiver && !wind_mutable_receiver(m->receiver)) {
        return "structure method requires a mutable receiver";
    }
    return NULL;
}

void wind_bind_member_call(Expr *call, const WindMemberCall *m, const Stmt *target) {
    wind_bind_call(call, target, m->receiver);
    if (m->super_call) call->call_plan.form = WIND_CALL_SUPER;
    else if (target->as.func.object_receiver) {
        if (target->as.func.constructor) call->call_plan.form = WIND_CALL_OBJECT_NEW;
        else if (target->as.func.virtual_slot) {
            call->call_plan.form = WIND_CALL_DISPATCH;
            call->call_plan.dispatch = target->as.func.virtual_slot;
        } else call->call_plan.form = WIND_CALL_OBJECT;
    }
}

TypeId wind_fixed_prefix(const Expr *e, int (*is_value)(const void *, const char *), const void *context) {
    if (e->kind != EX_DOT || e->as.dot.obj->kind != EX_IDENT) return WT_UNKNOWN;
    const char *name = e->as.dot.obj->as.ident;
    TypeId t = wind_builtin_type((TypeSyntax){.spelling = name});
    return wind_is_fixed_integer(t) && !is_value(context, name) ? t : WT_UNKNOWN;
}

int wind_typed_reference(VType value, TypeId prefix) {
    return value.elem == prefix && (value.ck == CK_SCALAR || value.ck == CK_ARRAY);
}

int wind_mutable_receiver(const Expr *e) {
    return e->place.kind != WIND_PLACE_NONE && !e->place.read_only &&
           (e->place.root->kind != EX_INDEX || e->place.list_slot);
}
