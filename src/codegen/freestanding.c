// SPDX-License-Identifier: GPL-3.0-only

#include <inttypes.h>
#include <stdlib.h>

#include "codegen/freestanding.h"
#include "codegen/layout.h"
#include "codegen/defer.h"
#include "common/fixedint.h"
#include "sema/nominal.h"

static const Program *cg_program;
static const Stmt *cg_function;

static const char *scalar_c_type(TypeId type) {
    if (type == WT_NULL || wind_is_reference(cg_program, type)) return "void *";
    if (type < 0) {
        static char name[48];
        snprintf(name, sizeof name, "struct wind$struct%d", -1 - (int)type);
        return name;
    }
    switch (type) {
        case WT_INT: case WT_BOOL: return "int";
        case WT_VOID: return "void";
        case WT_I32: return "wind_i32";
        case WT_U32: return "wind_u32";
        case WT_U8: return "wind_u8";
        case WT_PTR_I32: return "wind_i32 *";
        case WT_PTR_U32: return "wind_u32 *";
        case WT_PTR_U8: return "wind_u8 *";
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

static int wraps(TypeId type) {
    return wind_is_fixed_integer(type);
}

static void narrow_start(FILE *out, TypeId type) {
    if (type == WT_I32) fputs("_wind_signed32((wind_u32)(", out);
    else fprintf(out, "((%s)(", scalar_c_type(type));
}

static void emit_operation(FILE *out, TypeId type, TokenKind op, const char *left, const char *right) {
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

static void emit_expr(FILE *out, const Expr *expr);

static void mc_string(FILE *out, const char *text) {
    if (!text) { fputs("0", out); return; }
    fputc('"', out);
    const unsigned char *p = (const unsigned char *)text;
    while (*p) {
        unsigned char c = *p++;
        if (c < 128) { fprintf(out, "\\%03o", (unsigned)c); continue; }
        unsigned n = c >= 0xc2 && c <= 0xdf ? 1 : c >= 0xe0 && c <= 0xef ? 2 : c >= 0xf0 && c <= 0xf4 ? 3 : 0;
        if ((c == 0xe0 && *p < 0xa0) || (c == 0xed && *p > 0x9f) ||
            (c == 0xf0 && *p < 0x90) || (c == 0xf4 && *p > 0x8f)) n = 0;
        unsigned i = 0;
        while (i < n && (p[i] & 0xc0) == 0x80) ++i;
        if (!n || i != n) fputs("\\357\\277\\275", out);
        else {
            fprintf(out, "\\%03o", (unsigned)c);
            for (i = 0; i < n; ++i) fprintf(out, "\\%03o", (unsigned)*p++);
        }
    }
    fputc('"', out);
}

static void mc_site(FILE *out, const WindSource *source, int line, int col) {
    if (!source && cg_function) source = cg_function->source;
    /* Строковые литералы Clang иначе попадают в секцию слияния .rodata.str1.1. */
    const char *file = source ? source->path : NULL;
    const char *func = cg_function ? cg_function->as.func.name : NULL;
    fputs("({ ", out);
    if (file) {
        fputs("static const char wind$file[] __attribute__((section(\".rodata\"), aligned(1))) = ", out);
        mc_string(out, file);
        fputs("; ", out);
    }
    if (func) {
        fputs("static const char wind$func[] __attribute__((section(\".rodata\"), aligned(1))) = ", out);
        mc_string(out, func);
        fputs("; ", out);
    }
    fprintf(out, "WIND_FS_MC_SITE(%s, %s, %d, %d); })", file ? "wind$file" : "0",
            func ? "wind$func" : "0", line > 0 ? line : 0, col > 0 ? col : 0);
}

static void mc_expr(FILE *out, const Expr *e) { mc_site(out, NULL, e->line, e->col); }
static void mc_stmt(FILE *out, const Stmt *s) { mc_site(out, s->source, s->line, s->col); }

static void emit_raw_expr(FILE *out, const Expr *expr) {
    if (expr->null_literal) { fputs("((void *)0)", out); return; }
    if (expr->global_slot) {
        fprintf(out, "wind_g_%u", expr->global_slot->symbol);
        return;
    }
    if (expr->scalar.constant) {
        fprintf(out, "((%s)(%" PRId64 "LL))", scalar_c_type(expr->resolved_type), expr->scalar.value);
        return;
    }
    switch (expr->kind) {
        case EX_STRUCT:
            fprintf(out, "({ %s wind$value = {0}; ", scalar_c_type(expr->resolved_type));
            for (int i = 0; i < expr->as.structure.n; i++) {
                fprintf(out, "wind$value.wind$field%d = ", expr->as.structure.slots[i]);
                emit_expr(out, expr->as.structure.values[i]);
                fputs("; ", out);
            }
            fputs("wind$value; })", out);
            break;
        case EX_DOT:
            if (expr->symbol) {
                fprintf(out, "wind_v_%u", expr->symbol);
                break;
            }
            if (expr->field.reference) {
                const WindStruct *s = wind_nominal_by_id(cg_program, expr->field.owner);
                fprintf(out, "((%s *)wind$nonnull(", s->c_name);
                emit_expr(out, expr->as.dot.obj);
                fprintf(out, "))->wind$field%d", expr->field.slot);
                break;
            }
            fputc('(', out);
            emit_expr(out, expr->as.dot.obj);
            fprintf(out, ").wind$field%d", expr->field.slot);
            break;
        case EX_IDENT: case EX_TYPED:
            if (cg_function && expr->symbol && expr->symbol == cg_function->as.func.self_symbol)
                fputs(cg_function->as.func.object_receiver ? "wind$self" : "(*wind_self)", out);
            else fprintf(out, "wind_v_%u", expr->symbol);
            break;
        case EX_INDEX:
            emit_expr(out, expr->as.index.coll);
            fputc('[', out);
            emit_expr(out, expr->as.index.idx);
            fputc(']', out);
            break;
        case EX_GROUP:
            fputc('(', out);
            emit_expr(out, expr->as.group.inner);
            fputc(')', out);
            break;
        case EX_UNARY:
            if (wraps(expr->resolved_type)) {
                narrow_start(out, expr->resolved_type);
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
                fprintf(out, "({ %s wind_l = ", scalar_c_type(l->resolved_type));
                emit_expr(out, l);
                fprintf(out, "; %s wind_r = ", scalar_c_type(r->resolved_type));
                emit_expr(out, r);
                fputs("; ", out);
                if (wind_struct_by_id(cg_program, l->resolved_type))
                    fprintf(out, "%swind$equal%d(wind_l, wind_r)", op == TK_NEQ ? "!" : "", -1 - (int)l->resolved_type);
                else emit_operation(out, expr->resolved_type, op, "wind_l", "wind_r");
                fputs("; })", out);
            }
            break;
        }
        case EX_CALL:
            if (expr->call_plan.form == WIND_CALL_OBJECT || expr->call_plan.form == WIND_CALL_SUPER ||
                expr->call_plan.form == WIND_CALL_DISPATCH || expr->call_plan.form == WIND_CALL_OBJECT_NEW) {
                 wind_emit_object_call(out, expr, emit_expr, scalar_c_type, "wind_f_",
                                        cg_program->freestanding_memcheck ? mc_expr : NULL, NULL);
                break;
            }
            if (expr->call_plan.form == WIND_CALL_RELEASE) {
                const Expr *arg = expr->as.call.args[0];
                fputs(arg->resolved_type == WT_NULL ? "(void)(" : "wind$release(", out);
                 emit_expr(out, arg);
                 if (cg_program->freestanding_memcheck && arg->resolved_type != WT_NULL) {
                     fputs(", ", out);
                     mc_expr(out, expr);
                 }
                fputc(')', out);
                break;
            }
            if (expr->call_plan.form == WIND_CALL_ADDR || expr->call_plan.form == WIND_CALL_DEREF) {
                fputs(expr->call_plan.form == WIND_CALL_ADDR ? "(&(" : "(*({ __auto_type wind$p = ", out);
                emit_expr(out, expr->as.call.args[0]);
                fputs(expr->call_plan.form == WIND_CALL_ADDR ? "))" : "; if (!wind$p) __builtin_trap(); wind$p; }))", out);
                break;
            }
            if (expr->call_plan.form == WIND_CALL_FIXED_CAST) {
                narrow_start(out, expr->resolved_type);
                emit_expr(out, expr->as.call.args[0]);
                fputs("))", out);
                break;
            }
            fputs("({ ", out);
            int method = expr->call_plan.receiver != NULL;
            if (method) {
                fputs("__auto_type wind_receiver = &(", out);
                emit_expr(out, expr->call_plan.receiver);
                fputs("); ", out);
            }
            for (int i = 0; i < expr->call_plan.nargs; i++) {
                const Expr *arg = expr->as.call.args[i];
                fprintf(out, "%s wind_arg_%d = ", scalar_c_type(expr->call_plan.target->as.func.params[i].resolved), i);
                emit_expr(out, arg);
                fputs("; ", out);
            }
            fprintf(out, "wind_f_%u(", expr->call_plan.target->symbol);
            if (method) fputs("wind_receiver", out);
            for (int i = 0; i < expr->call_plan.nargs; i++) fprintf(out, "%swind_arg_%d", i || method ? ", " : "", i);
            fputs("); })", out);
            break;
        default: abort();
    }
}

static void emit_expr(FILE *out, const Expr *expr) {
    if (expr->implicit_conversion == WIND_CONVERT_BOOL) fputs("((", out);
    emit_raw_expr(out, expr);
    if (expr->implicit_conversion == WIND_CONVERT_BOOL) fputs(") != 0)", out);
}

static void indent(FILE *out, int depth) {
    for (int i = 0; i < depth; i++) fputs("    ", out);
}

static void emit_block(FILE *out, const Block *block, int depth);
static WindDeferEmitter cg_defer;

static void emit_stmt(FILE *out, const Stmt *stmt, int depth) {
    indent(out, depth);
    switch (stmt->kind) {
        case ST_VAR_DECL:
            if (cg_function && cg_function->as.func.object_receiver && cg_function->as.func.constructor &&
                stmt == cg_function->as.func.body.items[0]) { fputs("\n", out); break; }
            fprintf(out, "%s __attribute__((unused)) wind_v_%u", scalar_c_type(stmt->scalar_type), stmt->symbol);
            if (stmt->as.decl.init) {
                fputs(" = ", out);
                emit_expr(out, stmt->as.decl.init);
            } else if (wind_defer_extended_slot(&cg_defer, stmt->symbol)) fputs(" = {0}", out);
            fputs(";\n", out);
            wind_emit_defer_extend(out, &cg_defer, stmt->symbol);
            break;
        case ST_ASSIGN: {
            const Expr *target = stmt->as.assign.target;
            TokenKind op = stmt->as.assign.op;
            char type[48];
            WindStorePlan plan = stmt->as.assign.plan;
            snprintf(type, sizeof type, "%s", scalar_c_type(plan.type));
            fprintf(out, "{ %s *wind_dst = &(", type);
            emit_expr(out, target);
            fputs("); ", out);
            if (op != TK_ASSIGN) fprintf(out, "%s wind_old = *wind_dst; ", type);
            fprintf(out, "%s wind_rhs = ", type);
            emit_expr(out, stmt->as.assign.value);
            fputs("; *wind_dst = ", out);
            if (op == TK_ASSIGN) fputs("wind_rhs", out);
            else {
                if (plan.result_conversion == WIND_CONVERT_BOOL) fputs("!!", out);
                emit_operation(out, plan.type, op, "wind_old", "wind_rhs");
            }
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
        case ST_REPEAT:
            fputs("{ long long wind_count = (long long)(", out);
            emit_expr(out, stmt->as.repeatl.count);
            fputs("); for (long long wind_i = 0; wind_i < wind_count; ++wind_i) ", out);
            emit_block(out, &stmt->as.repeatl.body, depth);
            fputs(" }\n", out);
            break;
        case ST_FOR:
            fputs("{ long long wind_begin = (long long)(", out);
            emit_expr(out, stmt->as.forr.from);
            fputs("); long long wind_end = (long long)(", out);
            emit_expr(out, stmt->as.forr.to);
            fputs("); int wind_limit = _wind_range_bound(wind_end); "
                  "for (int wind_i = _wind_range_bound(wind_begin); wind_i < wind_limit; ++wind_i) {\n", out);
            indent(out, depth + 1);
            fprintf(out, "int __attribute__((unused)) wind_v_%u = wind_i;\n", stmt->symbol);
            wind_emit_defer_extend(out, &cg_defer, stmt->symbol);
            for (int i = 0; i < stmt->as.forr.body.n; i++)
                emit_stmt(out, stmt->as.forr.body.items[i], depth + 1);
            indent(out, depth);
            fputs("} }\n", out);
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
        case ST_DEFER: wind_emit_defer_registration(out, &cg_defer, stmt); break;
        default: abort();
    }
}

static void emit_block_items(FILE *out, const Block *block, int depth) {
    for (int i = 0; i < block->n; i++) emit_stmt(out, block->items[i], depth);
}

static void emit_block(FILE *out, const Block *block, int depth) {
    fputs("{\n", out);
    emit_block_items(out, block, depth + 1);
    indent(out, depth);
    fputc('}', out);
}

static const char *defer_type(const WindDeferSlot *slot) {
    if (cg_function && slot->symbol == cg_function->as.func.self_symbol && !cg_function->as.func.object_receiver) {
        static char receiver_type[256];
        snprintf(receiver_type, sizeof receiver_type, "%s *", scalar_c_type(slot->type));
        return receiver_type;
    }
    return scalar_c_type(slot->type);
}

static void defer_name(char *name, size_t size, const WindDeferSlot *slot) {
    if (cg_function && slot->symbol == cg_function->as.func.self_symbol)
        snprintf(name, size, "%s", cg_function->as.func.object_receiver ? "wind$self" : "wind_self");
    else snprintf(name, size, "wind_v_%u", slot->symbol);
}

static void emit_signature(FILE *out, const Stmt *stmt) {
    WindFuncLinkage linkage = stmt->as.func.linkage;
    const char *prefix = linkage == WIND_FUNC_INTERNAL ? "static __attribute__((unused)) " :
                         linkage == WIND_FUNC_EXTERN ? "extern " : "";
    fprintf(out, "%s%s wind_f_%u(", prefix,
            scalar_c_type(stmt->as.func.result_type), stmt->symbol);
    int method = stmt->as.func.object_receiver || (stmt->as.func.owner_type < 0 && !stmt->as.func.constructor && !(stmt->as.func.flags & WIND_STATIC));
    if (stmt->as.func.object_receiver) fputs("void *wind$self", out);
    else if (method) fprintf(out, "%s *wind_self", scalar_c_type(stmt->as.func.owner_type));
    else if (!stmt->as.func.nparams) fputs("void", out);
    for (int j = 0; j < stmt->as.func.nparams; j++)
        fprintf(out, "%s%s __attribute__((unused)) wind_v_%u", j || method ? ", " : "",
                  scalar_c_type(stmt->as.func.params[j].resolved), stmt->as.func.params[j].symbol);
    fputc(')', out);
}

static void emit_static_initializer(FILE *out, const Expr *e) {
    const Expr *literal = e;
    while (literal->kind == EX_GROUP) literal = literal->as.group.inner;
    if (literal->kind != EX_STRUCT) { emit_expr(out, e); return; }
    e = literal;
    fputs("{", out);
    if (!e->as.structure.n) fputs("0", out);
    for (int i = 0; i < e->as.structure.n; i++) {
        fprintf(out, ".wind$field%d = ", e->as.structure.slots[i]);
        emit_static_initializer(out, e->as.structure.values[i]);
        fputs(", ", out);
    }
    fputs("}", out);
}

static void emit_global(FILE *out, const Stmt *stmt, int definition) {
    fprintf(out, "static __attribute__((unused)) %s wind_g_%u",
            scalar_c_type(stmt->scalar_type), stmt->symbol);
    if (stmt->as.decl.dtype.kind == DT_ARRAY)
        fprintf(out, "[%" PRIu64 "]", stmt->scalar_count);
    else if (definition && stmt->as.decl.init) {
        fputs(" = ", out);
        emit_static_initializer(out, stmt->as.decl.init);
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

static void emit_object_storage(FILE *out, const Program *p) {
    if (p->freestanding_services & WIND_FS_ALLOC) {
        fputs("extern void *" WIND_FS_ALLOC_SYMBOL "(__SIZE_TYPE__, __SIZE_TYPE__);\n"
              "static inline void *wind$allocate(const struct wind$dispatch *d", out);
        if (p->freestanding_memcheck) fputs(", const WindFsMcSite *site) {\n    wind_fs_mc_before_alloc();\n", out);
        else fputs(") {\n", out);
        fputs("    void *p = " WIND_FS_ALLOC_SYMBOL "(d->wind$size, d->wind$align);\n", out);
        if (p->freestanding_memcheck) fputs("    wind_fs_mc_after_alloc(p, d->wind$size, d->wind$align, site, 0);\n", out);
        fputs(
              "    if (!p || (__UINTPTR_TYPE__)p % d->wind$align) __builtin_trap();\n"
              "    volatile unsigned char *bytes = p;\n"
              "    for (__SIZE_TYPE__ i = 0; i < d->wind$size; ++i) bytes[i] = 0;\n"
              "    ((struct wind$object *)p)->dispatch = d;\n"
              "    return p;\n"
              "}\n", out);
        for (int i = 0; i < p->nstructures; i++) {
            const WindStruct *s = &p->structures[i];
            if (s->kind != WIND_NOMINAL_CLASS || s->abstract) continue;
            int id = -1 - (int)s->id;
            fprintf(out, "static inline __attribute__((unused)) void *wind$new%d(%s) { return wind$allocate(&wind$table%d%s); }\n",
                    id, p->freestanding_memcheck ? "const WindFsMcSite *site" : "void", id, p->freestanding_memcheck ? ", site" : "");
        }
    }
    if (p->freestanding_services & WIND_FS_FREE) {
        fputs("extern void " WIND_FS_FREE_SYMBOL "(void *, __SIZE_TYPE__, __SIZE_TYPE__);\n"
              "static inline void wind$release(void *p", out);
        if (p->freestanding_memcheck) fputs(", const WindFsMcSite *site) {\n"
              "    if (!p) return;\n"
              "    uintptr_t address = (uintptr_t)p; size_t shape[2];\n"
              "    if (!wind_fs_mc_before_free(address, shape, site, 0)) {\n"
              "        const struct wind$dispatch *d = ((struct wind$object *)p)->dispatch;\n"
              "        shape[0] = d->wind$size; shape[1] = d->wind$align;\n"
              "    }\n"
              "    " WIND_FS_FREE_SYMBOL "(p, shape[0], shape[1]);\n"
              "    wind_fs_mc_after_free(address, shape[0], shape[1], site, 0);\n}\n", out);
        else fputs(") {\n"
              "    if (!p) return;\n"
              "    const struct wind$dispatch *d = ((struct wind$object *)p)->dispatch;\n"
              "    " WIND_FS_FREE_SYMBOL "(p, d->wind$size, d->wind$align);\n"
              "}\n", out);
    }
}

int wind_emit_freestanding_c(FILE *out, const Program *program, const WindTargetSpec *profile) {
    cg_program = program;
    cg_function = NULL;
    cg_defer = (WindDeferEmitter){.body = emit_block_items, .type = defer_type, .name = defer_name,
                                 .site = program->freestanding_memcheck ? mc_stmt : NULL};
    fprintf(out, "/* Wind Freestanding: %s */\n", profile->name);
    wind_emit_output_notice(out);
    if (program->freestanding_memcheck) fputs("#include \"wind_fs_memcheck_internal.h\"\n", out);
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
    wind_emit_range_bound(out, 0);
    wind_emit_struct_layouts(out, program, scalar_c_type, 0, 0);
    for (int i = 0; i < program->body.n; i++)
        if (program->body.items[i]->kind == ST_VAR_DECL) emit_global(out, program->body.items[i], 0);
    for (int i = 0; i < program->body.n; i++) {
        const Stmt *stmt = program->body.items[i];
        emit_source_line(out, stmt);
        if (stmt->kind == ST_VAR_DECL) {
            if (stmt->as.decl.init) emit_global(out, stmt, 1);
        }
        else {
            if (stmt->as.func.no_body) continue;
            emit_signature(out, stmt);
            if (stmt->as.func.linkage != WIND_FUNC_INTERNAL)
                fprintf(out, " __asm__(\"%s\")", stmt->as.func.name);
            fputs(";\n", out);
        }
    }
    wind_emit_dispatch(out, program, "wind_f_", 0);
    emit_object_storage(out, program);
    wind_emit_defer_freestanding_support(out, program->freestanding_services & WIND_FS_DEFER_ALLOC,
                                         program->freestanding_memcheck);
    for (int i = 0; i < program->body.n; i++) {
        const Stmt *stmt = program->body.items[i];
        if (stmt->kind != ST_FUNC || stmt->as.func.linkage == WIND_FUNC_EXTERN || stmt->as.func.no_body) continue;
        cg_function = stmt;
        cg_defer.owner = stmt->symbol;
        wind_plan_defer(&cg_defer.plan, &stmt->as.func.body, stmt);
        wind_emit_defer_helpers(out, &cg_defer);
        emit_source_line(out, stmt);
        emit_signature(out, stmt);
        fputs(" {\n", out);
        wind_emit_defer_function_stack(out, &cg_defer);
        emit_block_items(out, &stmt->as.func.body, 1);
        fputc('}', out);
        fputs("\n\n", out);
        wind_emit_defer_function_end(out, &cg_defer);
        wind_defer_plan_destroy(&cg_defer.plan);
    }
    return fflush(out) == 0 && !ferror(out);
}
