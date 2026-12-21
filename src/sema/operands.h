// SPDX-License-Identifier: GPL-3.0-only
#ifndef WIND_OPERANDS_H
#define WIND_OPERANDS_H

#include "ast/ast.h"

typedef void (*WindOperandVisit)(const Expr *expression, void *context);

void wind_visit_operands(const Expr *expression, WindOperandVisit visit, void *context);

#endif
