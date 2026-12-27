// SPDX-License-Identifier: GPL-3.0-only

#ifndef WIND_HOSTEDTYPES_H
#define WIND_HOSTEDTYPES_H

#include "sema/hostednames.h"
#include "sema/expression.h"

typedef struct HostedTypes HostedTypes;

typedef struct {
    HostedTypes *types;
    WindDiagnostics *diags;
    const WindSource *source;
    WindRange site, interpolation;
} HostedTypeQuery;

typedef struct { WType type, left, right; } HostedBinaryType;

typedef enum {
    HOSTED_LITERAL_NONE, HOSTED_LITERAL_INT, HOSTED_LITERAL_FIXED, HOSTED_LITERAL_ERROR
} HostedLiteralKind;

typedef struct { HostedLiteralKind kind; int64_t value; } HostedLiteral;

static inline int hosted_is_fixed(WType type) {
    return wind_is_fixed_integer(type);
}

static inline int hosted_is_legacy_int(WType type) {
    return type == WT_INT || type == WT_BOOL;
}

static inline int hosted_is_integer(WType type) {
    return wind_is_integer(type);
}

static inline int hosted_wrap_operator(TokenKind op) {
    return wind_wrap_operator(op);
}

static inline int hosted_fixed_match(WType a, WType b) {
    return wind_fixed_match(a, b);
}

static inline WindRange hosted_type_range(const HostedTypeQuery *q) {
    return q->interpolation.line ? q->interpolation : q->site;
}

HostedTypes *hosted_types_create(const Program *program, const HostedNames *names);
const Program *hosted_types_program(const HostedTypes *types);
void hosted_types_destroy(HostedTypes *types);

WType hosted_expr_type(const HostedTypeQuery *q, const Expr *expr, WType expected);
int hosted_resolve_call(const HostedTypeQuery *q, const Expr *call, const char *name, const Stmt **result);
int hosted_resolve_qualified_call(const HostedTypeQuery *q, const Expr *call, const Stmt **result);
int hosted_resolve_member_call(const HostedTypeQuery *q, const Expr *call, const Stmt **result, WindMemberCall *member);
HostedBinaryType hosted_binary_type(const HostedTypeQuery *q, const Expr *expr, WType expected);
HostedLiteral hosted_integer_literal(const HostedTypeQuery *q, const Expr *expr, WType expected);
VType hosted_collection_type(const HostedTypeQuery *q, const Expr *expr);
const Stmt *hosted_global_reference(const HostedTypeQuery *q, const Expr *expr);
TypeId hosted_type_id(HostedTypes *types, VType value);
VType hosted_type_view(const HostedTypes *types, TypeId id);
const WindStruct *hosted_structure(const HostedTypes *types, TypeId id);
int hosted_structure_field(const HostedTypeQuery *q, const Expr *e, TypeId *type, int *slot, TypeId *owner);
VType hosted_typed_ref(const HostedTypeQuery *q, const char *name, WType prefix);

const char *hosted_type_name(const HostedTypes *types, WType type);
WType hosted_scalar_conversion(const char *name);
WType hosted_native_return_type(const char *name);
const WindCResource *hosted_resource_type(const HostedTypes *types, TypeId type);
WType hosted_c_value_type(const HostedTypeQuery *q, TokenKind kind, const WindCRecord *record,
                         const WindCResource *resource);
WType hosted_c_result_type(const HostedTypeQuery *q, const WindCFunction *function);
const WindCRecord *hosted_record_type(const HostedTypes *types, WType type);
int hosted_record_field(const HostedTypeQuery *q, const Expr *expr, WType *type);
int hosted_binding_function(const HostedTypeQuery *q, const Expr *callee, const WindCFunction **result);

#endif
