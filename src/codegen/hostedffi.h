// SPDX-License-Identifier: GPL-3.0-only

#ifndef WIND_CODEGEN_HOSTEDFFI_H
#define WIND_CODEGEN_HOSTEDFFI_H

#include "sema/hostedcheck.h"

typedef struct {
    const Program *program;
    void (*expression)(FILE *, const Expr *);
    WType (*value_type)(TokenKind, const WindCRecord *, const WindCResource *);
    const char *(*ctype)(WType);
} HostedFfiEmitter;

void wind_emit_hosted_callbacks(FILE *out, const HostedFfiEmitter *ffi, int retained);
int wind_emit_hosted_c_call(FILE *out, const HostedFfiEmitter *ffi, const Expr *expr,
                          const HostedBindingCall *call);

#endif
