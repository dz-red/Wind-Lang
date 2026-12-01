// SPDX-License-Identifier: GPL-3.0-only

#ifndef WIND_ASTPARSE_H
#define WIND_ASTPARSE_H

#include "ast/ast.h"
#include "lexer/lexer.h"
int wind_parse(Token *toks, int count, Program *out,
               WindDiagnostics *diags, const WindSource *source, WindTargetMode target);

#endif
