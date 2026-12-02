// SPDX-License-Identifier: GPL-3.0-only

#ifndef WIND_HOSTEDTYPES_H
#define WIND_HOSTEDTYPES_H

#include "sema/hostednames.h"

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
    return type == WT_I32 || type == WT_U32 || type == WT_U8;
}

static inline int hosted_is_legacy_int(WType type) {
    return type == WT_INT || type == WT_BOOL;
}

static inline int hosted_is_integer(WType type) {
    return hosted_is_fixed(type) || hosted_is_legacy_int(type);
}

static inline int hosted_wrap_operator(TokenKind op) {
    return op == TK_PLUS || op == TK_MINUS || op == TK_STAR;
}

static inline int hosted_fixed_match(WType a, WType b) {
    return a == b || (!hosted_is_fixed(a) && !hosted_is_fixed(b));
}

static inline WindRange hosted_type_range(const HostedTypeQuery *q) {
    return q->interpolation.line ? q->interpolation : q->site;
}

HostedTypes *hosted_types_create(const Program *program, const HostedNames *names);
void hosted_types_destroy(HostedTypes *types);

WType hosted_expr_type(const HostedTypeQuery *q, const Expr *expr, WType expected);
HostedBinaryType hosted_binary_type(const HostedTypeQuery *q, const Expr *expr, WType expected);
HostedLiteral hosted_integer_literal(const HostedTypeQuery *q, const Expr *expr, WType expected);
VType hosted_collection_type(const HostedTypeQuery *q, const Expr *expr);
VType hosted_typed_ref(const HostedTypeQuery *q, const char *name, WType prefix);

const char *hosted_type_name(const HostedTypes *types, WType type);
WType hosted_scalar_conversion(const char *name);
WType hosted_native_return_type(const char *name);
WType hosted_c_value_type(const HostedTypeQuery *q, TokenKind kind, const WindCRecord *record,
                         const WindCResource *resource);
const WindCRecord *hosted_record_type(const HostedTypes *types, WType type);
int hosted_record_field(const HostedTypeQuery *q, const Expr *expr, WType *type);
int hosted_binding_function(const HostedTypeQuery *q, const Expr *callee, const WindCFunction **result);

#endif
