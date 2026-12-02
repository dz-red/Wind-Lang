// SPDX-License-Identifier: GPL-3.0-only

#include "codegen/hostedexpr.h"

const char *wind_c_interp_spec(WType type) {
    switch (type) {
        case WT_INT: return "%d";
        case WT_I32: return "%lld";
        case WT_U32: case WT_U8: return "%llu";
        case WT_FRAC: return "%g";
        case WT_STR: case WT_BOOL: return "%s";
        default: return NULL;
    }
}

const char *wind_c_binop(TokenKind op) {
    switch (op) {
        case TK_PLUS: return "+"; case TK_MINUS: return "-"; case TK_STAR: return "*";
        case TK_SLASH: return "/"; case TK_MOD: return "%";
        case TK_EQ: return "=="; case TK_NEQ: return "!=";
        case TK_LT: return "<"; case TK_GT: return ">"; case TK_LE: return "<="; case TK_GE: return ">=";
        case TK_AND: return "&&"; case TK_OR: return "||";
        default: return "?";
    }
}

void wind_emit_narrow_start(FILE *o, const HostedOperandEmitter *ops, WType type) {
    if (type == WT_I32) fputs("_wind_signed32((uint32_t)(", o);
    else fprintf(o, "((%s)(", ops->ctype(type));
}

int wind_emit_hosted_conversion(FILE *o, const HostedOperandEmitter *ops, const Expr *call, const HostedConversion *plan) {
    WType target = plan->target, at = plan->operand;
    const Expr *callee = call->as.call.callee;
    const Expr *arg = callee->kind == EX_DOT ? callee->as.dot.obj : call->as.call.args[0];
    if (hosted_is_fixed(target)) {
        wind_emit_narrow_start(o, ops, target);
        ops->emit(o, arg, plan->expected);
        fputs("))", o);
        return 1;
    }
    const char *prefix;
    switch (target) {
        case WT_STR:
            if (at == WT_STR) { ops->emit(o, arg, WT_UNKNOWN); return 1; }
            if (hosted_is_fixed(at)) {
                fprintf(o, "wstr_build(\"%s\", (%s long long)(", wind_c_interp_spec(at), at == WT_I32 ? "signed" : "unsigned");
                ops->emit(o, arg, WT_UNKNOWN);
                fputs("))", o);
                return 1;
            }
            prefix = at == WT_BOOL ? "_wind_bool_text(" : at == WT_FRAC ? "wstr_from_frac(" : "wstr_from_int(";
            break;
        case WT_INT:
            prefix = at == WT_STR ? "wstr_to_int(" : at == WT_FRAC ? "wfrac_to_int(" :
                     at == WT_U32 ? "_wind_signed32(" : "(int)(";
            break;
        case WT_FRAC: prefix = at == WT_STR ? "wstr_to_frac(" : "(double)("; break;
        case WT_BOOL: prefix = "(("; break;
        default: return 0;
    }
    fputs(prefix, o);
    ops->emit(o, arg, WT_UNKNOWN);
    fputs(target == WT_BOOL ? ")!=0)" : ")", o);
    return 1;
}

void wind_emit_hosted_unary(FILE *o, const HostedOperandEmitter *ops, const Expr *operand, WType type) {
    if (hosted_is_fixed(type)) {
        wind_emit_narrow_start(o, ops, type);
        fputs("0U - (uint32_t)(", o);
        ops->emit(o, operand, type);
        fputs(")))", o);
        return;
    }
    fputs(hosted_is_legacy_int(type) ? "_wind_int('-', 0, " : "(-", o);
    ops->emit(o, operand, WT_UNKNOWN);
    fputc(')', o);
}

void wind_emit_hosted_binary(FILE *o, const HostedOperandEmitter *ops, const Expr *e, HostedBinaryType type) {
    TokenKind op = e->as.binary.op;
    const char *c = wind_c_binop(op);
    const Expr *l = e->as.binary.l, *r = e->as.binary.r;
    if ((hosted_is_fixed(type.left) || hosted_is_fixed(type.right)) && op != TK_AND && op != TK_OR) {
        fprintf(o, "({ %s _wind_l = ", ops->ctype(type.left));
        ops->emit(o, l, type.left);
        fprintf(o, "; %s _wind_r = ", ops->ctype(type.right));
        ops->emit(o, r, type.right);
        fputs("; ", o);
        if (hosted_is_fixed(type.type)) {
            wind_emit_narrow_start(o, ops, type.type);
            fprintf(o, "(uint32_t)_wind_l %s (uint32_t)_wind_r)); })", c);
        } else fprintf(o, "_wind_l %s _wind_r; })", c);
    } else if (op == TK_PLUS && type.type == WT_STR) {
        fputs("wstr_cat(", o);
        ops->emit(o, l, WT_UNKNOWN); fputs(", ", o); ops->emit(o, r, WT_UNKNOWN);
        fputc(')', o);
    } else if ((op == TK_EQ || op == TK_NEQ) && type.left == WT_STR && type.right == WT_STR) {
        fputs("(strcmp(", o);
        ops->emit(o, l, WT_UNKNOWN); fputs(", ", o); ops->emit(o, r, WT_UNKNOWN);
        fprintf(o, ") %s 0)", c);
    } else if ((hosted_wrap_operator(op) || op == TK_SLASH || op == TK_MOD) &&
               hosted_is_legacy_int(type.left) && hosted_is_legacy_int(type.right)) {
        fputs("({ int _wind_l = ", o); ops->emit(o, l, WT_UNKNOWN);
        fputs("; int _wind_r = ", o); ops->emit(o, r, WT_UNKNOWN);
        fprintf(o, "; _wind_int('%c', _wind_l, _wind_r); })", *c);
    } else {
        fputc('(', o); ops->emit(o, l, WT_UNKNOWN);
        fprintf(o, " %s ", c); ops->emit(o, r, WT_UNKNOWN); fputc(')', o);
    }
}
