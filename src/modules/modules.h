// SPDX-License-Identifier: GPL-3.0-only

#ifndef WIND_MODULES_H
#define WIND_MODULES_H

#include "ast/ast.h"

int wind_load_modules(Program *prog, const WindSource *source, WindDiagnostics *diags,
                      WindTargetMode target);

#endif
