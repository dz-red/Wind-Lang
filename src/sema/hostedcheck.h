// SPDX-License-Identifier: GPL-3.0-only

#ifndef WIND_HOSTEDCHECK_H
#define WIND_HOSTEDCHECK_H

#include "ast/ast.h"

int wind_check_hosted_signature(const Stmt *func, WindDiagnostics *diags);

#endif
