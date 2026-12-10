// SPDX-License-Identifier: GPL-3.0-only

#ifndef WIND_DEFINITE_H
#define WIND_DEFINITE_H

#include "ast/ast.h"

int wind_check_definite(const Program *program, const WindSource *source,
                        WindDiagnostics *diags, int freestanding);

#endif
