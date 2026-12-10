// SPDX-License-Identifier: GPL-3.0-only

#ifndef WIND_SIGNATURE_H
#define WIND_SIGNATURE_H

#include "ast/ast.h"

typedef enum { WIND_CALL_SELECTED, WIND_CALL_UNKNOWN, WIND_CALL_NO_MATCH, WIND_CALL_AMBIGUOUS, WIND_CALL_BAD_ARGUMENT } WindCallStatus;
typedef struct { TypeId owner; const char *name; int static_member; } WindCallableName;
int wind_function_family(const Program *program, unsigned module, const Stmt *scope, const char *name,
                         const Stmt **result, int capacity);
WindCallStatus wind_choose_call(const Program *program, unsigned module, const Stmt *scope, WindCallableName name, const Expr *call,
                                TypeId (*infer)(void *, const Expr *, int *), void *context,
                                const Stmt **result);
int wind_check_function_names(const Program *program, WindDiagnostics *diags, int hosted);
int wind_check_signature(const Stmt *function, WindDiagnostics *diags, WindDiagCode type_code,
                         WindDiagCode return_code);

static inline int wind_same_parameters(const Stmt *a, const Stmt *b) {
    if (a->as.func.nparams != b->as.func.nparams) return 0;
    for (int i = 0; i < a->as.func.nparams; i++) {
        TypeId type = a->as.func.params[i].resolved;
        if (type == WT_UNKNOWN || type != b->as.func.params[i].resolved) return 0;
    }
    return 1;
}

#endif
