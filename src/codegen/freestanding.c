// SPDX-License-Identifier: GPL-3.0-only

#include <inttypes.h>
#include <stdlib.h>

#include "codegen/freestanding.h"
#include "common/fixedint.h"

static const char *scalar_c_type(TokenKind type) {
    switch (type) {
        case TK_KW_INT: case TK_KW_BOOL: return "int";
        case TK_KW_VOID: return "void";
        case TK_TYPE_I32: return "wind_i32";
        case TK_TYPE_U32: return "wind_u32";
        case TK_TYPE_U8: return "wind_u8";
        case TK_TYPE_PTR_I32: return "wind_i32 *";
        case TK_TYPE_PTR_U32: return "wind_u32 *";
        case TK_TYPE_PTR_U8: return "wind_u8 *";
        default: abort();
    }
}

static const char *c_op(TokenKind op) {
    switch (op) {
        case TK_PLUS: case TK_PLUS_EQ: return "+";
        case TK_MINUS: case TK_MINUS_EQ: return "-";
        case TK_STAR: case TK_STAR_EQ: return "*";
        case TK_EQ: return "==";
        case TK_NEQ: return "!=";
        case TK_LT: return "<";
        case TK_LE: return "<=";
        case TK_GT: return ">";
        case TK_GE: return ">=";
        case TK_AND: return "&&";
        case TK_OR: return "||";
        default: abort();
    }
}

static int wraps(TokenKind type) {
    return wind_fixed_type(type);
}

static void narrow_start(FILE *out, TokenKind type) {
    if (type == TK_TYPE_I32) fputs("_wind_signed32((wind_u32)(", out);
    else fprintf(out, "((%s)(", scalar_c_type(type));
}

static void emit_operation(FILE *out, TokenKind type, TokenKind op, const char *left, const char *right) {
    if (wraps(type)) {
        narrow_start(out, type);
        fprintf(out, "(wind_u32)%s %s (wind_u32)%s))", left, c_op(op), right);
    } else if (op == TK_PLUS || op == TK_MINUS || op == TK_STAR ||
               op == TK_PLUS_EQ || op == TK_MINUS_EQ || op == TK_STAR_EQ) {
        fprintf(out, "_wind_int('%c', %s, %s)", *c_op(op), left, right);
    } else {
        fprintf(out, "(%s %s %s)", left, c_op(op), right);
    }
}

static void emit_expr(FILE *out, const Expr *expr) {
    if (expr->scalar.constant) {
        fprintf(out, "((%s)(%" PRId64 "LL))", scalar_c_type(expr->scalar.type), expr->scalar.value);
        return;
    }
    switch (expr->kind) {
        case EX_IDENT: case EX_TYPED:
            fprintf(out, "wind_%c_%u", expr->scalar.global ? 'g' : 'v', expr->scalar.symbol);
            break;
        case EX_INDEX:
            fprintf(out, "wind_g_%u[", expr->scalar.symbol);
            emit_expr(out, expr->as.index.idx);
            fputc(']', out);
            break;
        case EX_GROUP:
            fputc('(', out);
            emit_expr(out, expr->as.group.inner);
            fputc(')', out);
            break;
        case EX_UNARY:
            if (wraps(expr->scalar.type)) {
                narrow_start(out, expr->scalar.type);
                fputs("0U - (wind_u32)(", out);
                emit_expr(out, expr->as.unary.e);
                fputs(")))", out);
            } else {
                fputs("_wind_int('-', 0, ", out);
                emit_expr(out, expr->as.unary.e);
                fputc(')', out);
            }
            break;
        case EX_BINARY: {
            const Expr *l = expr->as.binary.l, *r = expr->as.binary.r;
            TokenKind op = expr->as.binary.op;
            if (op == TK_AND || op == TK_OR) {
                fputc('(', out);
                emit_expr(out, l);
                fprintf(out, " %s ", c_op(op));
                emit_expr(out, r);
                fputc(')', out);
            } else {
                fprintf(out, "({ %s wind_l = ", scalar_c_type(l->scalar.type));
                emit_expr(out, l);
                fprintf(out, "; %s wind_r = ", scalar_c_type(r->scalar.type));
                emit_expr(out, r);
                fputs("; ", out);
                emit_operation(out, expr->scalar.type, op, "wind_l", "wind_r");
                fputs("; })", out);
            }
            break;
        }
        case EX_CALL:
            if (expr->scalar.call == SCALAR_ADDR || expr->scalar.call == SCALAR_DEREF) {
                fputs(expr->scalar.call == SCALAR_ADDR ? "(&(" : "(*(", out);
                emit_expr(out, expr->as.call.args[0]);
                fputs("))", out);
                break;
            }
            if (expr->scalar.call == SCALAR_CAST) {
                narrow_start(out, expr->scalar.type);
                emit_expr(out, expr->as.call.args[0]);
                fputs("))", out);
                break;
            }
            fputs("({ ", out);
            for (int i = 0; i < expr->as.call.nargs; i++) {
                const Expr *arg = expr->as.call.args[i];
                fprintf(out, "%s wind_arg_%d = ", scalar_c_type(arg->scalar.type), i);
                emit_expr(out, arg);
                fputs("; ", out);
            }
            fprintf(out, "wind_f_%u(", expr->scalar.symbol);
            for (int i = 0; i < expr->as.call.nargs; i++) fprintf(out, "%swind_arg_%d", i ? ", " : "", i);
            fputs("); })", out);
            break;
        default: abort();
    }
}

static void indent(FILE *out, int depth) {
    for (int i = 0; i < depth; i++) fputs("    ", out);
}

static void emit_block(FILE *out, const Block *block, int depth);

static void emit_stmt(FILE *out, const Stmt *stmt, int depth) {
    indent(out, depth);
    switch (stmt->kind) {
        case ST_VAR_DECL:
            fprintf(out, "%s __attribute__((unused)) wind_v_%u = ",
                    scalar_c_type(stmt->scalar_type), stmt->scalar_symbol);
            emit_expr(out, stmt->as.decl.init);
            fputs(";\n", out);
            break;
        case ST_ASSIGN: {
            const Expr *target = stmt->as.assign.target;
            TokenKind op = stmt->as.assign.op;
            const char *type = scalar_c_type(target->scalar.type);
            fprintf(out, "{ %s *wind_dst = &(", type);
            emit_expr(out, target);
            fputs("); ", out);
            if (op != TK_ASSIGN) fprintf(out, "%s wind_old = *wind_dst; ", type);
            fprintf(out, "%s wind_rhs = ", type);
            emit_expr(out, stmt->as.assign.value);
            fputs("; *wind_dst = ", out);
            if (op == TK_ASSIGN) fputs("wind_rhs", out);
            else emit_operation(out, target->scalar.type, op, "wind_old", "wind_rhs");
            fputs("; }\n", out);
            break;
        }
        case ST_IF:
            for (int i = 0; i < stmt->as.iff.nclauses; i++) {
                const IfClause *clause = &stmt->as.iff.clauses[i];
                fputs(i ? " else if (" : "if (", out);
                emit_expr(out, clause->cond);
                fputs(") ", out);
                emit_block(out, &clause->body, depth);
            }
            if (stmt->as.iff.has_else) {
                fputs(" else ", out);
                emit_block(out, &stmt->as.iff.else_b, depth);
            }
            fputc('\n', out);
            break;
        case ST_WHILE:
            fputs("while (", out);
            emit_expr(out, stmt->as.whilel.cond);
            fputs(") ", out);
            emit_block(out, &stmt->as.whilel.body, depth);
            fputc('\n', out);
            break;
        case ST_RETURN:
            fputs("return", out);
            if (stmt->as.ret.value) {
                fputc(' ', out);
                emit_expr(out, stmt->as.ret.value);
            }
            fputs(";\n", out);
            break;
        case ST_EXPR:
            fputs("(void)(", out);
            emit_expr(out, stmt->as.expr.expr);
            fputs(");\n", out);
            break;
        case ST_BREAK: fputs("break;\n", out); break;
        case ST_CONTINUE: fputs("continue;\n", out); break;
        default: abort();
    }
}

static void emit_block(FILE *out, const Block *block, int depth) {
    fputs("{\n", out);
    for (int i = 0; i < block->n; i++) emit_stmt(out, block->items[i], depth + 1);
    indent(out, depth);
    fputc('}', out);
}

static void emit_signature(FILE *out, const Stmt *stmt) {
    WindFuncLinkage linkage = stmt->as.func.linkage;
    const char *prefix = linkage == WIND_FUNC_INTERNAL ? "static __attribute__((unused)) " :
                         linkage == WIND_FUNC_EXTERN ? "extern " : "";
    fprintf(out, "%s%s wind_f_%u(", prefix,
            scalar_c_type(stmt->as.func.ret), stmt->scalar_symbol);
    if (!stmt->as.func.nparams) fputs("void", out);
    for (int j = 0; j < stmt->as.func.nparams; j++)
        fprintf(out, "%s%s __attribute__((unused)) wind_v_%u", j ? ", " : "",
                scalar_c_type(stmt->as.func.params[j].type), (unsigned)j + 1);
    fputc(')', out);
}

static void emit_global(FILE *out, const Stmt *stmt) {
    fprintf(out, "static __attribute__((unused)) %s wind_g_%u",
            scalar_c_type(stmt->scalar_type), stmt->scalar_symbol);
    if (stmt->as.decl.dtype.kind == DT_ARRAY)
        fprintf(out, "[%" PRIu64 "]", stmt->scalar_count);
    else if (stmt->as.decl.init) {
        fputs(" = ", out);
        emit_expr(out, stmt->as.decl.init);
    }
    fputs(";\n", out);
}

static void emit_source_line(FILE *out, const Stmt *stmt) {
    if (!stmt->source || stmt->line <= 0) return;
    fprintf(out, "#line %d \"", stmt->line);
    for (const unsigned char *p = (const unsigned char *)stmt->source->path; *p; p++) {
        if (*p == '\\' || *p == '"') fprintf(out, "\\%c", *p);
        else if (*p < ' ' || *p == 127) fprintf(out, "\\%03o", (unsigned)*p);
        else fputc(*p, out);
    }
    fputs("\"\n", out);
}

int wind_emit_freestanding_c(FILE *out, const Program *program, const WindTargetSpec *profile) {
    fprintf(out, "/* Wind Freestanding: %s */\n", profile->name);
    fputs("/* Includes Wind support code licensed GPL-3.0-only, without an output exception. */\n", out);
    fputs("#if !defined(__x86_64__) || !defined(__ELF__)\n"
          "#error This Wind source requires the x86_64 ELF target\n"
          "#endif\n"
          "typedef __INT32_TYPE__ wind_i32;\n"
          "typedef __UINT32_TYPE__ wind_u32;\n"
          "typedef __UINT8_TYPE__ wind_u8;\n", out);
    fprintf(out, "_Static_assert(__CHAR_BIT__ == %u && sizeof(int) * __CHAR_BIT__ == %u && "
                 "sizeof(void *) * __CHAR_BIT__ == %u && __BYTE_ORDER__ == __ORDER_LITTLE_ENDIAN__, "
                 "\"Wind target model does not match GCC\");\n",
            profile->byte_bits, profile->int_bits, profile->pointer_bits);
    fputs("_Static_assert(sizeof(wind_i32) * __CHAR_BIT__ == 32 && (wind_i32)-1 < 0 && "
          "sizeof(wind_u32) * __CHAR_BIT__ == 32 && (wind_u32)-1 > 0 && "
          "sizeof(wind_u8) * __CHAR_BIT__ == 8 && (wind_u8)-1 > 0, "
          "\"Wind ABI integer types do not match GCC\");\n", out);
    wind_emit_signed32(out, "wind_i32", "wind_u32");
    wind_emit_checked_int(out, 0);
    for (int i = 0; i < program->body.n; i++) {
        const Stmt *stmt = program->body.items[i];
        emit_source_line(out, stmt);
        if (stmt->kind == ST_VAR_DECL) emit_global(out, stmt);
        else {
            emit_signature(out, stmt);
            if (stmt->as.func.linkage != WIND_FUNC_INTERNAL)
                fprintf(out, " __asm__(\"%s\")", stmt->as.func.name);
            fputs(";\n", out);
        }
    }
    for (int i = 0; i < program->body.n; i++) {
        const Stmt *stmt = program->body.items[i];
        if (stmt->kind != ST_FUNC || stmt->as.func.linkage == WIND_FUNC_EXTERN) continue;
        emit_source_line(out, stmt);
        emit_signature(out, stmt);
        fputc(' ', out);
        emit_block(out, &stmt->as.func.body, 0);
        fputs("\n\n", out);
    }
    return fflush(out) == 0 && !ferror(out);
}
