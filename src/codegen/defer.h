// SPDX-License-Identifier: GPL-3.0-only
#ifndef WIND_CODEGEN_DEFER_H
#define WIND_CODEGEN_DEFER_H

#include "sema/defer.h"

typedef struct {
    WindDeferPlan plan;
    unsigned owner;
    int hosted;
    int wgc;
    void (*body)(FILE *, const Block *, int);
    const char *(*type)(const WindDeferSlot *);
    void (*name)(char *, size_t, const WindDeferSlot *);
    void (*trace)(FILE *, const WindDeferSlot *, size_t);
    void (*site)(FILE *, const Stmt *);
} WindDeferEmitter;

void wind_emit_defer_helpers(FILE *, const WindDeferEmitter *);
void wind_emit_defer_registration(FILE *, const WindDeferEmitter *, const Stmt *);
void wind_emit_defer_function_stack(FILE *, const WindDeferEmitter *);
const WindDeferSlot *wind_defer_extended_slot(const WindDeferEmitter *, SymbolId);
int wind_emit_defer_extend(FILE *, const WindDeferEmitter *, SymbolId);
void wind_emit_defer_function_end(FILE *, const WindDeferEmitter *);
void wind_emit_defer_freestanding_support(FILE *, int allocator, int memcheck);

#endif
