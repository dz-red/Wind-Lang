// SPDX-License-Identifier: GPL-3.0-only

#ifndef WIND_LAYOUT_H
#define WIND_LAYOUT_H
#include "ast/ast.h"

void wind_emit_struct_layouts(FILE *out, const Program *p, const char *(*ctype)(TypeId), int wgc, int hosted);
void wind_emit_dispatch(FILE *out, const Program *p, const char *function_prefix, int hosted);
void wind_emit_object_call(FILE *out, const Expr *e, void (*expression)(FILE *, const Expr *),
                           const char *(*ctype)(TypeId), const char *prefix,
                            void (*allocation_site)(FILE *, const Expr *), const char *storage);
void wind_emit_struct_list_ops(FILE *out, const Program *p, int wgc);

#endif
