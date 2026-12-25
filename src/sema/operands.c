// SPDX-License-Identifier: GPL-3.0-only
#include "sema/operands.h"

static void items(Expr *const *values, int count, WindOperandVisit visit, void *context) {
    for (int i = 0; i < count; ++i) visit(values[i], context);
}

void wind_visit_operands(const Expr *e, WindOperandVisit visit, void *context) {
    switch (e->kind) {
        case EX_DOT:
            if (!e->symbol) visit(e->as.dot.obj, context);
            break;
        case EX_CALL:
            visit(e->call_plan.receiver ? e->call_plan.receiver : e->as.call.callee, context);
            items(e->as.call.args, e->as.call.nargs, visit, context);
            break;
        case EX_INDEX:
            visit(e->as.index.coll, context);
            visit(e->as.index.idx, context);
            break;
        case EX_GROUP: visit(e->as.group.inner, context); break;
        case EX_UNARY: visit(e->as.unary.e, context); break;
        case EX_BINARY:
            visit(e->as.binary.l, context);
            visit(e->as.binary.r, context);
            break;
        case EX_LIST: items(e->as.list.items, e->as.list.n, visit, context); break;
        case EX_INTERP: items(e->as.interp.exprs, e->as.interp.n, visit, context); break;
        case EX_STRUCT: items(e->as.structure.values, e->as.structure.n, visit, context); break;
        case EX_DICT:
            for (int i = 0; i < e->as.dict.n; ++i) {
                visit(e->as.dict.keys[i], context);
                visit(e->as.dict.vals[i], context);
            }
            break;
        case EX_INT: case EX_FRAC: case EX_STR: case EX_IDENT: case EX_TYPED: break;
    }
}
