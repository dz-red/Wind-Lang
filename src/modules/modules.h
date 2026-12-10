// SPDX-License-Identifier: GPL-3.0-only

#ifndef WIND_MODULES_H
#define WIND_MODULES_H

#include "ast/ast.h"

int wind_load_modules(Program *prog, const WindSource *source, WindDiagnostics *diags,
                      WindTargetMode target);
const ModuleAlias *wind_module_alias(const Program *p, unsigned owner, const char *name, size_t length);
int wind_expand_alias(const Program *p, unsigned owner, const char *name, char *out, size_t size, unsigned *target);
const Stmt *wind_find_global(const Program *p, unsigned owner, const char *name);

#endif
