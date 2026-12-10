// SPDX-License-Identifier: GPL-3.0-only

#ifndef WIND_FIXEDINT_H
#define WIND_FIXEDINT_H

#include "ast/ast.h"

static inline void wind_emit_output_notice(FILE *out) {
    fputs("/* Includes Wind support code: Copyright (c) 2026 dz-red.\n"
          " * GPL-3.0-only with the Wind Output and Runtime Exception (GPLv3 section 7).\n"
          " * See Wind-Output-and-Runtime-Exception.txt in the Wind distribution.\n"
          " * This notice applies to Wind support code, not to the user's program. */\n", out);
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

static inline int wind_integer_value(TypeId type, const Expr *digits, int negative, int64_t *value) {
    uint64_t max = type == WT_U8 ? UINT8_MAX :
                   type == WT_U32 ? UINT32_MAX : (uint64_t)INT32_MAX + negative;
    uint64_t magnitude = digits->integer.magnitude;
    if ((negative && (type == WT_U8 || type == WT_U32)) || digits->integer.overflow || magnitude > max)
        return 0;
    *value = negative ? -(int64_t)magnitude : (int64_t)magnitude;
    return 1;
}

static inline TypeId wind_cast_literal_type(const Expr *expr) {
    const Expr *digits;
    int negative;
    if (!wind_integer_literal(expr, &digits, &negative)) return WT_UNKNOWN;
    return !negative && digits->integer.magnitude > INT32_MAX ? WT_U32 : WT_I32;
}

static inline void wind_emit_signed32(FILE *out, const char *i32, const char *u32) {
    fprintf(out, "static inline %s _wind_signed32(%s x) {\n"
                 "    return x <= 2147483647U ? (%s)x : -1 - (%s)(4294967295U - x);\n"
                 "}\n\n", i32, u32, i32, i32);
}

static inline void wind_emit_checked_int(FILE *out, int hosted) {
    fputs("static inline int _wind_int(char op, int a, int b) {\n"
          "    int result;\n"
          "    switch (op) {\n"
          "    case '+': if (!__builtin_add_overflow(a, b, &result)) return result; break;\n"
          "    case '-': if (!__builtin_sub_overflow(a, b, &result)) return result; break;\n"
          "    case '*': if (!__builtin_mul_overflow(a, b, &result)) return result; break;\n", out);
    if (hosted)
        fputs("    case '/': case '%':\n"
              "        if (!b) { fputs(\"Wind: integer division by zero\\n\", stderr); exit(EXIT_FAILURE); }\n"
              "        if (a != INT32_MIN || b != -1) return op == '/' ? a / b : a % b;\n"
              "        break;\n", out);
    fputs("    }\n", out);
    fputs(hosted ? "    fputs(\"Wind: integer overflow\\n\", stderr); exit(EXIT_FAILURE);\n"
                 : "    __builtin_trap();\n", out);
    fputs("}\n\n", out);
}

static inline void wind_emit_range_bound(FILE *out, int hosted) {
    fputs("static inline __attribute__((unused)) int _wind_range_bound(long long x) {\n"
          "    if (x >= (-__INT_MAX__ - 1LL) && x <= __INT_MAX__) return (int)x;\n", out);
    fputs(hosted ? "    fputs(\"Wind: range bound does not fit in int\\n\", stderr); exit(EXIT_FAILURE);\n"
                 : "    __builtin_trap();\n", out);
    fputs("}\n\n", out);
}

#endif
