// SPDX-License-Identifier: GPL-3.0-only

#include <inttypes.h>
#include "codegen/hostedprogram.h"

static int global(const Stmt *s) { return s->kind == ST_VAR_DECL && s->as.decl.is_global; }

int wind_emit_hosted_program(FILE *o, const Program *p, const HostedProgramEmitter *e) {
    for (int i = 0; i < p->body.n; i++) {
        const Stmt *s = p->body.items[i];
        if (s->kind == ST_FUNC && !s->as.func.no_body) {
            e->signature(o, s);
            fputs(";\n", o);
        }
    }
    e->objects(o);
    e->callbacks(o);
    fputc('\n', o);
    for (int i = 0; i < p->body.n; i++) {
        const Stmt *s = p->body.items[i];
        if (!global(s)) continue;
        char name[32];
        snprintf(name, sizeof name, "wind$global%u", s->symbol);
        VType type = s->as.decl.view;
        switch (type.ck) {
            case CK_ARRAY: {
                fprintf(o, "%s %s[%" PRIu64 "];\n", e->ctype(type.elem), name, s->scalar_count);
                break;
            }
            case CK_LIST: case CK_DICT:
                fprintf(o, "%s *%s;\n", type.ck == CK_LIST ? "_wl" : "_wd", name);
                break;
            case CK_SCALAR:
                fprintf(o, "%s %s%s;\n", e->ctype(type.elem), name, type.elem == WT_STR ? " = \"\"" : "");
                break;
        }
    }
    fputc('\n', o);
    for (int i = 0; i < p->body.n; i++)
        if (p->body.items[i]->kind == ST_FUNC && !p->body.items[i]->as.func.no_body) e->function(o, p->body.items[i]);

    fputs("int main(void) {\n", o);
    if (!e->wgc) fputs("    GC_INIT();\n", o);
    fputs("#ifdef _WIN32\n    SetConsoleOutputCP(65001);\n#endif\n", o);
    e->enter_main(o, &p->body);
    for (int i = 0; i < p->nglobals; i++) {
        const Stmt *s = p->globals[i];
        e->global_init(o, s, s->as.decl.view);
    }
    for (int i = 0; i < p->body.n; i++) {
        const Stmt *s = p->body.items[i];
        if (s->kind != ST_FUNC && !global(s)) e->statement(o, s, 1);
    }
    if (e->wgc) fputs("    wind_str_destroy();\n", o);
    fputs("    return 0;\n}\n", o);
    for (int i = 0; i < p->nc_imports; i++) wind_c_emit_checks(o, p->c_imports[i].binding, i);
    return 1;
}
