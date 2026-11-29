#ifndef WIND_FIXEDINT_H
#define WIND_FIXEDINT_H

#include "ast.h"

static inline int wind_fixed_type(TokenKind type) {
    return type == TK_TYPE_I32 || type == TK_TYPE_U32 || type == TK_TYPE_U8;
}

static inline int wind_integer_literal(const Expr *expr, const Expr **digits, int *negative) {
    *negative = 0;
    while (expr->kind == EX_GROUP || (expr->kind == EX_UNARY && expr->as.unary.op == TK_MINUS)) {
        if (expr->kind == EX_GROUP) expr = expr->as.group.inner;
        else {
            *negative = !*negative;
            expr = expr->as.unary.e;
        }
    }
    *digits = expr;
    return expr->kind == EX_INT && !expr->integer.is_bool;
}

static inline int wind_integer_value(TokenKind type, const Expr *digits, int negative, int64_t *value) {
    uint64_t max = type == TK_TYPE_U8 ? UINT8_MAX :
                   type == TK_TYPE_U32 ? UINT32_MAX : (uint64_t)INT32_MAX + negative;
    uint64_t magnitude = digits->integer.magnitude;
    if ((negative && (type == TK_TYPE_U8 || type == TK_TYPE_U32)) || digits->integer.overflow || magnitude > max)
        return 0;
    *value = negative ? -(int64_t)magnitude : (int64_t)magnitude;
    return 1;
}

static inline TokenKind wind_cast_literal_type(const Expr *expr) {
    const Expr *digits;
    int negative;
    if (!wind_integer_literal(expr, &digits, &negative)) return TK_BAD;
    return !negative && digits->integer.magnitude > INT32_MAX ? TK_TYPE_U32 : TK_TYPE_I32;
}

static inline void wind_emit_signed32(FILE *out, const char *i32, const char *u32) {
    fprintf(out, "static inline %s _wind_signed32(%s x) {\n"
                 "    return x <= 2147483647U ? (%s)x : -1 - (%s)(4294967295U - x);\n"
                 "}\n\n", i32, u32, i32, i32);
}

#endif
