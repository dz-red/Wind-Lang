// SPDX-License-Identifier: GPL-3.0-only

#ifndef WIND_EXPRESSION_H
#define WIND_EXPRESSION_H

#include "ast/ast.h"
#include "sema/signature.h"

typedef struct {
    const Program *program;
    const WindSource *source;
    WindDiagnostics *diags;
    WindRange site;
    WindDiagCode type_code;
    void *context;
    int (*check_field_value)(void *, Expr *, TypeId);
    int (*check_target_form)(void *, Expr *, TypeId, TypeId *, VType *);
} WindExpressionContext;

int wind_check_expression(const WindExpressionContext *context, Expr *e, TypeId expected);
int wind_resolve_field(const Program *program, Expr *e, TypeId owner, TypeId *type);
void wind_resolve_expression(Expr *e, TypeId type, VType view);
void wind_bind_call(Expr *e, const Stmt *target, const Expr *receiver);
const Stmt *wind_next_call_target(const Program *program, const WindCallPlan *plan, int *cursor);
TypeId wind_fixed_prefix(const Expr *e, int (*is_value)(const void *, const char *), const void *context);
int wind_typed_reference(VType value, TypeId prefix);
int wind_mutable_receiver(const Expr *receiver);
int wind_plan_fixed_cast(Expr *call, TypeId type);
int wind_fold_integer(TypeId type, TokenKind op, int64_t a, int64_t b, int64_t *out);
int wind_constant_integer(const Expr *expr, int64_t *out);
typedef enum { WIND_LITERAL_NONE, WIND_LITERAL_VALUE, WIND_LITERAL_RANGE } WindLiteralStatus;
WindLiteralStatus wind_scalar_literal(const Expr *e, TypeId expected, TypeId *type, int64_t *value);
int wind_is_integer(TypeId type);
int wind_is_numeric(TypeId type);
int wind_wrap_operator(TokenKind op);
int wind_fixed_match(TypeId want, TypeId have);
int wind_value_compatible(const Program *p, TypeId want, TypeId have);
int wind_bind_value(const Program *p, Expr *value, TypeId want, int scalar_store);
int wind_return_compatible(const Program *p, TypeId want, const Expr *value, TypeId have);
const char *wind_check_store_place(const Expr *target, const Stmt *function);
const char *wind_check_compound(TypeId want, TypeId have, TokenKind op);
int wind_bind_store(const Program *p, Stmt *assignment, int scalar_store);
const char *wind_check_flow(TypeId type, int condition);
TypeId wind_unary_type(TypeId operand);
TypeId wind_binary_type(TypeId left, TypeId right, TokenKind op);
const char *wind_check_binary(const Program *program, TokenKind op, TypeId left, TypeId right);
int wind_binary_operands(const Expr *e, TypeId expected, int contextual_null,
                         TypeId (*type)(void *, const Expr *, TypeId), void *context, TypeId *left, TypeId *right);

typedef enum { WIND_MEMBER_NONE, WIND_MEMBER_FOUND, WIND_MEMBER_ERROR, WIND_MEMBER_AMBIGUOUS } WindMemberStatus;
typedef struct {
    WindCallableName name;
    const Expr *receiver;
    int super_call;
} WindMemberCall;
const char *wind_check_member_call(const Program *p, const Stmt *scope, const Expr *call,
                                  const WindMemberCall *member, const Stmt *target);
void wind_bind_member_call(Expr *call, const WindMemberCall *member, const Stmt *target);
WindMemberStatus wind_member_call(const Program *program, const WindSource *source, unsigned module,
                                 const Stmt *scope, const Expr *callee,
                                 int (*value)(void *, const char *), TypeId (*type)(void *, const Expr *),
                                 void *context, WindMemberCall *result);

#endif
