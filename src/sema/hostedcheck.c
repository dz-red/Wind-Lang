// SPDX-License-Identifier: GPL-3.0-only

#include <string.h>

#include "sema/hostedcheck.h"

int wind_check_hosted_signature(const Stmt *func, WindDiagnostics *diags) {
    unsigned before = diags->count;
    for (int i = 0; i < func->as.func.nparams; i++) {
        const Param *param = &func->as.func.params[i];
        for (int j = 0; j < i; j++) {
            if (strcmp(param->name, func->as.func.params[j].name)) continue;
            char message[160];
            snprintf(message, sizeof message, "duplicate parameter name `%.120s`", param->name);
            wind_diag_emit(diags, &(WindDiagnostic){
                .code = WD_CODEGEN, .source = func->source, .primary = param->range,
                .message = message
            });
            break;
        }
    }
    if (func->as.func.ret != TK_KW_VOID && !ast_block_returns(&func->as.func.body)) {
        char message[180];
        snprintf(message, sizeof message, "not all paths return a value in function `%.120s`",
                 func->as.func.name);
        wind_diag_emit(diags, &(WindDiagnostic){
            .code = WD_RETURN, .source = func->source, .primary = func->as.func.type_range,
            .message = message
        });
    }
    return before == diags->count;
}
