// SPDX-License-Identifier: GPL-3.0-only

#include "codegen/hostedflow.h"

static void indent(FILE *o, int n) { for (int i = 0; i < n; i++) fputs("    ", o); }

static void checkpoint(FILE *o, const HostedFlow *flow, const Expr *expr, int depth) {
    if (flow->wgc && flow->needs_temps(expr)) {
        indent(o, depth);
        fputs("WIND_CHECKPOINT();\n", o);
    }
}

void wind_emit_hosted_flow(FILE *o, const HostedFlow *flow, const Stmt *s, int depth) {
    const Block *body;
    const char *var = NULL;
    switch (s->kind) {
        case ST_IF:
            for (int i = 0; i < s->as.iff.nclauses; i++) {
                indent(o, depth);
                fputs(i == 0 ? "if (!!(" : "else if (!!(", o);
                flow->expression(o, s->as.iff.clauses[i].cond);
                fputs(")) {\n", o);
                flow->body(o, &s->as.iff.clauses[i].body, depth + 1, NULL);
                indent(o, depth); fputs("}\n", o);
            }
            if (s->as.iff.has_else) {
                indent(o, depth); fputs("else {\n", o);
                flow->body(o, &s->as.iff.else_b, depth + 1, NULL);
                indent(o, depth); fputs("}\n", o);
            }
            return;
        case ST_WHILE:
            indent(o, depth); fputs("while (!!(", o);
            flow->expression(o, s->as.whilel.cond); fputs(")) {\n", o);
            checkpoint(o, flow, s->as.whilel.cond, depth + 1);
            body = &s->as.whilel.body;
            break;
        case ST_REPEAT: {
            int id = (*flow->serial)++;
            indent(o, depth);
            fprintf(o, "for (int _wind$repeat%d = 0; _wind$repeat%d < (", id, id);
            flow->expression(o, s->as.repeatl.count);
            fprintf(o, "); _wind$repeat%d++) {\n", id);
            checkpoint(o, flow, s->as.repeatl.count, depth + 1);
            body = &s->as.repeatl.body;
            break;
        }
        case ST_FOR: {
            var = s->as.forr.var;
            int id = (*flow->serial)++;
            indent(o, depth); fprintf(o, "int _wind$begin%d = ", id);
            flow->expression(o, s->as.forr.from); fputs(";\n", o);
            indent(o, depth); fprintf(o, "__auto_type _wind$end%d = ", id);
            flow->expression(o, s->as.forr.to); fputs(";\n", o);
            if (flow->wgc && (flow->needs_temps(s->as.forr.from) || flow->needs_temps(s->as.forr.to))) {
                indent(o, depth); fputs("WIND_CHECKPOINT();\n", o);
            }
            indent(o, depth);
            fprintf(o, "for (int%s %s = _wind$begin%d; %s < _wind$end%d; %s = _wind_int('+', %s, 1)) {\n",
                    flow->qualifier, var, id, var, id, var, var);
            body = &s->as.forr.body;
            break;
        }
        default: return;
    }
    flow->body(o, body, depth + 1, var);
    indent(o, depth); fputs("}\n", o);
}
