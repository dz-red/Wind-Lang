// SPDX-License-Identifier: GPL-3.0-only

#include <inttypes.h>
#include "codegen/hostedprogram.h"
#include "sema/nominal.h"

static int global(const Stmt *s) { return s->kind == ST_VAR_DECL && s->as.decl.is_global; }

static void worker_adapter(const Program *program, FILE *o, const Stmt *s, const HostedProgramEmitter *e) {
    unsigned id = s->symbol;
    TypeId result = s->as.func.result_type;
    fputs("typedef struct {\n", o);
    for (int i = 0; i < s->as.func.nparams; i++)
        fprintf(o, "    %s arg%d;\n", e->ctype(s->as.func.params[i].resolved), i);
    if (result != WT_VOID) fprintf(o, "    %s result;\n", e->ctype(result));
    else if (!s->as.func.nparams) fputs("    char empty;\n", o);
    fprintf(o, "} wind$packet%u;\n", id);
    if (e->wgc) {
        fprintf(o, "static void wind$packet_trace%u(const void *p, WindGcVisit visit, void *ctx) {\n", id);
        fprintf(o, "    const wind$packet%u *packet = p; (void)packet;\n", id);
        for (int i = 0; i < s->as.func.nparams; i++)
            if (s->as.func.params[i].resolved == WT_STR || wind_is_shared(&program->type_table, s->as.func.params[i].resolved) ||
                (s->as.func.params[i].type.ownership && s->as.func.params[i].resolved < WT_C_RESOURCE_BASE &&
                 !wind_struct_by_id(program, s->as.func.params[i].resolved)))
                fprintf(o, "    visit(ctx, packet->arg%d);\n", i);
        for (int i = 0; i < s->as.func.nparams; i++) {
            TypeId t = s->as.func.params[i].resolved;
            if (wind_struct_by_id(program, t)) fprintf(o, "    wind$trace%d(&packet->arg%d, 1, visit, ctx);\n", -1-(int)t, i);
        }
        if (wind_struct_by_id(program, result)) fprintf(o, "    wind$trace%d(&packet->result, 1, visit, ctx);\n", -1-(int)result);
        if (result == WT_STR || wind_is_shared(&program->type_table, result) || (s->as.func.ret.ownership && result < WT_C_RESOURCE_BASE &&
            !wind_struct_by_id(program, result))) fputs("    visit(ctx, packet->result);\n", o);
        fputs("}\n", o);
    }
    fprintf(o, "static void wind$worker%u(void *p) {\n    wind$packet%u *packet = p; (void)packet;\n    ", id, id);
    for (int i = 0; i < s->as.func.nparams; i++)
        if (s->as.func.params[i].resolved >= WT_C_RESOURCE_BASE)
            fprintf(o, "wind_ffi_accept(packet->arg%d, %d);\n", i, (int)s->as.func.params[i].resolved);
    if (result != WT_VOID) fputs("packet->result = ", o);
    fprintf(o, "_wind$function%u(", id);
    for (int i = 0; i < s->as.func.nparams; i++) fprintf(o, "%spacket->arg%d", i ? ", " : "", i);
    if (result >= WT_C_RESOURCE_BASE) {
        fprintf(o, ");\n    wind_ffi_escrow(packet->result, %d);\n}\n", (int)result);
        fprintf(o, "static void wind$dispose%u(void *p) { wind$packet%u *packet = p; wind$drop%d(&packet->result); }\n",
                id, id, (int)result);
    } else fputs(");\n}\n", o);
}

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
    for (int i = 0; i < p->body.n; i++) {
        const Stmt *s = p->body.items[i];
        if (s->kind == ST_FUNC && s->as.func.worker && !s->as.func.member_owner && p->threads) worker_adapter(p, o, s, e);
    }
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

    e->main_helpers(o, &p->body);
    fputs("int main(void) {\n", o);
    if (!e->wgc) fputs("    GC_INIT();\n", o);
    fputs("#ifdef _WIN32\n    _wc_console_init();\n#endif\n", o);
    e->enter_main(o, &p->body);
    for (int i = 0; i < p->nglobals; i++) {
        const Stmt *s = p->globals[i];
        e->global_init(o, s, s->as.decl.view);
    }
    for (int i = 0; i < p->body.n; i++) {
        const Stmt *s = p->body.items[i];
        if (s->kind != ST_FUNC && !global(s)) e->statement(o, s, 1);
    }
    if (e->wgc || p->threads) fputs("    wind_cleanup_unwind(NULL);\n", o);
    if (e->memcheck) fputs("    return wind_str_memcheck_finish(0, \"normal\");\n}\n", o);
    else {
        if (e->wgc) fputs("    wind_str_destroy();\n", o);
        fputs("    return 0;\n}\n", o);
    }
    for (int i = 0; i < p->nnative; i++) wind_c_emit_checks(o, p->native_imports[i].api, i);
    return 1;
}
