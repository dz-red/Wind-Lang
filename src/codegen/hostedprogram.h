// SPDX-License-Identifier: GPL-3.0-only

#ifndef WIND_CODEGEN_HOSTEDPROGRAM_H
#define WIND_CODEGEN_HOSTEDPROGRAM_H

#include "sema/hostedcheck.h"

typedef struct {
    const HostedAnalysis *analysis;
    int wgc;
    void (*signature)(FILE *, const Stmt *);
    void (*callbacks)(FILE *);
    const char *(*ctype)(WType);
    void (*function)(FILE *, const Stmt *);
    void (*enter_main)(FILE *, const Block *);
    void (*global_init)(FILE *, const Stmt *, VType);
    void (*statement)(FILE *, const Stmt *, int);
} HostedProgramEmitter;

int wind_emit_hosted_program(FILE *out, const Program *program, const HostedProgramEmitter *emitter);

#endif
