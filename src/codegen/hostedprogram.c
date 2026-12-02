// SPDX-License-Identifier: GPL-3.0-only

#include <inttypes.h>
#include "codegen/hostedprogram.h"

static int global(const Stmt *s) { return s->kind == ST_VAR_DECL && s->as.decl.is_global; }

int wind_emit_hosted_program(FILE *o, const Program *p, const HostedProgramEmitter *e) {
    HostedNames *names = hosted_analysis_names(e->analysis);
    for (int i = 0; i < p->body.n; i++) {
        const Stmt *s = p->body.items[i];
        if (s->kind == ST_FUNC) {
            e->signature(o, s);
            fputs(";\n", o);
        }
    }
    e->callbacks(o);
    fputc('\n', o);
    for (int i = 0; i < p->body.n; i++) {
        const Stmt *s = p->body.items[i];
        if (!global(s)) continue;
        const char *name = s->as.decl.name;
        VType type = hosted_names_value(names, name);
        switch (type.ck) {
            case CK_ARRAY: {
                const int64_t *size = hosted_analysis_array_size(e->analysis, s->as.decl.dtype.array_size);
                if (!size) return 0;
                fprintf(o, "%s %s[%" PRId64 "];\n", e->ctype(type.elem), name, *size);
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
        if (p->body.items[i]->kind == ST_FUNC) e->function(o, p->body.items[i]);

    fputs("int main(void) {\n", o);
    if (!e->wgc) fputs("    GC_INIT();\n", o);
    fputs("#ifdef _WIN32\n    SetConsoleOutputCP(65001);\n#endif\n", o);
    e->enter_main(o, &p->body);
    for (int i = 0; i < p->body.n; i++) {
        const Stmt *s = p->body.items[i];
        if (global(s)) e->global_init(o, s, hosted_names_value(names, s->as.decl.name));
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
