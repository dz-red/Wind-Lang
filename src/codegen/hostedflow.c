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
    switch (s->kind) {
        case ST_IF:
            for (int i = 0; i < s->as.iff.nclauses; i++) {
                indent(o, depth);
                fputs(i == 0 ? "if (!!(" : "else if (!!(", o);
                flow->expression(o, s->as.iff.clauses[i].cond);
                fputs(")) {\n", o);
                flow->body(o, &s->as.iff.clauses[i].body, depth + 1, 0);
                indent(o, depth); fputs("}\n", o);
            }
            if (s->as.iff.has_else) {
                indent(o, depth); fputs("else {\n", o);
                flow->body(o, &s->as.iff.else_b, depth + 1, 0);
                indent(o, depth); fputs("}\n", o);
            }
            return;
        case ST_WHILE:
            indent(o, depth); fputs("while (!!(", o);
            flow->expression(o, s->as.whilel.cond); fputs(")) {\n", o);
            body = &s->as.whilel.body;
            break;
        case ST_REPEAT: {
            int id = (*flow->serial)++;
            indent(o, depth);
            fprintf(o, "long long _wind$count%d = (long long)(", id);
            flow->expression(o, s->as.repeatl.count);
            fputs(");\n", o);
            checkpoint(o, flow, s->as.repeatl.count, depth);
            indent(o, depth);
            fprintf(o, "for (long long _wind$repeat%d = 0; _wind$repeat%d < _wind$count%d; ++_wind$repeat%d) {\n",
                    id, id, id, id);
            body = &s->as.repeatl.body;
            break;
        }
        case ST_FOR: {
            int id = (*flow->serial)++;
            indent(o, depth); fprintf(o, "long long _wind$begin%d = (long long)(", id);
            flow->expression(o, s->as.forr.from); fputs(");\n", o);
            indent(o, depth); fprintf(o, "long long _wind$end%d = (long long)(", id);
            flow->expression(o, s->as.forr.to); fputs(");\n", o);
            if (flow->wgc && (flow->needs_temps(s->as.forr.from) || flow->needs_temps(s->as.forr.to))) {
                indent(o, depth); fputs("WIND_CHECKPOINT();\n", o);
            }
            indent(o, depth);
            fprintf(o, "int _wind$limit%d = _wind_range_bound(_wind$end%d);\n", id, id);
            indent(o, depth);
            fprintf(o, "for (int _wind$index%d = _wind_range_bound(_wind$begin%d); _wind$index%d < _wind$limit%d; ++_wind$index%d) {\n",
                    id, id, id, id, id);
            indent(o, depth + 1);
            fprintf(o, "int%s wind$local%u = _wind$index%d;\n", flow->qualifier, s->symbol, id);
            body = &s->as.forr.body;
            break;
        }
        default: return;
    }
    if (flow->wgc) {
        indent(o, depth + 1);
        fputs("WIND_CHECKPOINT();\n", o);
    }
    flow->body(o, body, depth + 1, s->kind == ST_FOR ? s->symbol : 0);
    indent(o, depth); fputs("}\n", o);
}
