// SPDX-License-Identifier: GPL-3.0-only

#ifndef WIND_TYPEBRIDGE_H
#define WIND_TYPEBRIDGE_H

#include "common/types.h"
#include "lexer/lexer.h"

TypeSyntax wind_type_syntax(TokenKind token, WindRange range);
TokenKind wind_abi_type_token(TypeId type);

#endif
