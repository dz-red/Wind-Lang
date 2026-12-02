// SPDX-License-Identifier: GPL-3.0-only

#ifndef WIND_CODEGEN_HOSTEDFLOW_H
#define WIND_CODEGEN_HOSTEDFLOW_H

#include "ast/ast.h"

typedef struct {
    int *serial;
    int wgc;
    const char *qualifier;
    void (*expression)(FILE *, const Expr *);
    int (*needs_temps)(const Expr *);
    void (*body)(FILE *, const Block *, int, const char *iteration_var);
} HostedFlow;

void wind_emit_hosted_flow(FILE *out, const HostedFlow *flow, const Stmt *stmt, int depth);

#endif
