// SPDX-License-Identifier: GPL-3.0-only

#ifndef WIND_ASTCODEGEN_H
#define WIND_ASTCODEGEN_H

#include <stdio.h>
#include "ast/ast.h"
int wind_codegen(const Program *program, FILE *out, WindDiagnostics *diags, int gc_strings);

#endif
