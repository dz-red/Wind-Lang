// SPDX-License-Identifier: GPL-3.0-only

#ifndef WIND_MODULES_H
#define WIND_MODULES_H

#include "ast/ast.h"
typedef struct WpkReader WpkReader;

int wind_load_modules(Program *prog, const WindSource *source, WindDiagnostics *diags,
                      WindTargetMode target, WpkReader *reader);
int wind_validate_package(const char *root, const char *entry, int check_imports);
int wind_validate_plan(const char *store, const char *lock);
int wind_binding_requirements(const char *root, const char *entry);
const ModuleAlias *wind_module_alias(const Program *p, unsigned owner, const char *name, size_t length);
int wind_expand_alias(const Program *p, unsigned owner, const char *name, char *out, size_t size, unsigned *target);
const Stmt *wind_find_global(const Program *p, unsigned owner, const char *name);

#endif
