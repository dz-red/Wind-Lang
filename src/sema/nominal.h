// SPDX-License-Identifier: GPL-3.0-only

#ifndef WIND_NOMINAL_H
#define WIND_NOMINAL_H
#include "ast/ast.h"

int wind_register_nominals(Program *program, WindDiagnostics *diags, int hosted);
const WindStruct *wind_struct_by_id(const Program *p, TypeId id);
const WindStruct *wind_nominal_by_id(const Program *p, TypeId id);
int wind_is_reference(const Program *p, TypeId id);
int wind_reference_distance(const Program *p, TypeId want, TypeId have);
int wind_member_access(const Program *p, const Stmt *scope, TypeId owner, TypeId receiver, WindAccess access);
const Stmt *wind_static_field(const Program *p, TypeId owner, const char *name, TypeId *declaring, WindAccess *access);
int wind_resolve_static(const Program *p, const WindSource *source, const Stmt *scope, Expr *e,
                        int (*value)(const void *, const char *), const void *context);
int wind_check_object_contracts(Program *p, WindDiagnostics *diags);
const WindStruct *wind_find_struct(const Program *p, const char *name, const WindSource *source);
const WindStruct *wind_find_struct_in(const Program *p, const char *name, const WindSource *source, const Stmt *function);
TypeId wind_find_nominal(const Program *p, const char *name, const WindSource *source, const Stmt *scope);
int wind_is_nominal(const Program *p, TypeId type);
int wind_lookup_field(const Program *p, TypeId owner, const char *name, WindFieldRef *ref, TypeId *type);
int wind_struct_field(const WindStruct *s, const char *name);
int wind_bind_struct_literal(const WindStruct *s, Expr *expr, const WindSource *source, WindDiagnostics *diags);
int wind_resolve_struct_decl(const Program *p, Stmt *stmt, const Stmt *function, int (*is_value)(const void *, const char *),
                             const void *context, const WindSource *source, WindDiagnostics *diags);

#endif
