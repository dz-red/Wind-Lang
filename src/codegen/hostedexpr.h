// SPDX-License-Identifier: GPL-3.0-only

#ifndef WIND_CODEGEN_HOSTEDEXPR_H
#define WIND_CODEGEN_HOSTEDEXPR_H

#include "sema/hostedcheck.h"

typedef struct {
    void (*emit)(FILE *, const Expr *, WType);
    const char *(*ctype)(WType);
} HostedOperandEmitter;

const char *wind_c_binop(TokenKind op);
const char *wind_c_interp_spec(WType type);
void wind_emit_narrow_start(FILE *out, const HostedOperandEmitter *ops, WType type);
void wind_emit_hosted_unary(FILE *out, const HostedOperandEmitter *ops, const Expr *operand, WType type);
void wind_emit_hosted_binary(FILE *out, const HostedOperandEmitter *ops, const Expr *expr, HostedBinaryType type);
int wind_emit_hosted_conversion(FILE *out, const HostedOperandEmitter *ops, const Expr *call, const HostedConversion *plan);

#endif
