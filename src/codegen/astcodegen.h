// SPDX-License-Identifier: GPL-3.0-only

#ifndef WIND_ASTCODEGEN_H
#define WIND_ASTCODEGEN_H

#include <stdio.h>
#include "sema/hostedcheck.h"
/* Только после успешной семантической проверки Hosted. */
typedef struct { int level, json, strict; const char *output; } WindMemcheckOptions;
int wind_codegen(const Program *program, const HostedAnalysis *analysis, FILE *out,
                 WindDiagnostics *diags, int gc_strings, WindMemcheckOptions memcheck);

#endif
