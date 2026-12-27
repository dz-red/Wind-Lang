// SPDX-License-Identifier: GPL-3.0-only

#include "codegen/layout.h"
#include "sema/nominal.h"

static int has_objects(const Program *p) {
    for (int i = 0; i < p->nstructures; i++) if (p->structures[i].kind != WIND_NOMINAL_STRUCT) return 1;
    return 0;
}

static void object_header(FILE *out, const Program *p, const char *(*ctype)(TypeId), int hosted) {
    fputs("struct wind$dispatch {\n    unsigned char wind$unused;\n", out);
    if (!hosted) fputs("    __SIZE_TYPE__ wind$size, wind$align;\n", out);
    if (hosted && p->threads) fputs("    WindClone clone; WindEdges edges;\n", out);
    for (int i = 0; i < p->body.n; i++) {
        const Stmt *f = p->body.items[i];
        if (f->kind != ST_FUNC || !f->as.func.virtual_slot || f->as.func.virtual_slot != f->symbol) continue;
        fprintf(out, "    %s (*wind$call%u)(void *", ctype(f->as.func.result_type), f->symbol);
        for (int j = 0; j < f->as.func.nparams; j++) fprintf(out, ", %s", ctype(f->as.func.params[j].resolved));
        fputs(");\n", out);
    }
    fputs("};\nstruct wind$object { const struct wind$dispatch *dispatch; };\n"
          "static inline __attribute__((unused)) void *wind$nonnull(void *p) { if (!p) { ", out);
    fputs(hosted ? "_wt_throw(\"null object reference\");" : "__builtin_trap();", out);
    fputs(" } return p; }\n", out);
}

void wind_emit_struct_layouts(FILE *out, const Program *p, const char *(*ctype)(TypeId), int wgc, int hosted) {
    if (has_objects(p) || (hosted && p->threads && p->nstructures)) {
        for (int i = 0; i < p->nstructures; i++)
            if (p->structures[i].kind != WIND_NOMINAL_INTERFACE) fprintf(out, "%s;\n", p->structures[i].c_name);
        object_header(out, p, ctype, hosted);
    }
    if (wgc && p->nstructures)
        fputs("static inline void wind$keep_field(void *context, const void *value) { "
              "(void)context; wind_str_keep((void *)value); }\n", out);
    for (int order = 0; order < p->nstructures; order++) {
        const WindStruct *s = p->structures;
        while (s->order != order) s++;
        if (s->kind == WIND_NOMINAL_INTERFACE) continue;
        const WindStruct *base = wind_nominal_by_id(p, s->base);
        fprintf(out, "%s {\n", s->c_name);
        if (s->kind == WIND_NOMINAL_CLASS)
            fprintf(out, "    %s wind$base;\n", base ? base->c_name : "struct wind$object");
        else if (!s->nfields) fputs("    unsigned char wind$empty;\n", out);
        for (int i = 0; i < s->nfields; i++) {
            TypeId type = s->fields[i].resolved;
            const WindTypeShape *shape = wind_type_shape(&p->type_table, type);
            if (shape && shape->kind == WIND_TYPE_STRUCT)
                fprintf(out, "    %s", ((const WindStruct *)shape->declaration)->c_name);
            else fprintf(out, "    %s", ctype(type));
            fprintf(out, " wind$field%d;\n", i);
        }
        fputs("};\n", out);
        if (s->kind == WIND_NOMINAL_CLASS)
            fprintf(out, "_Static_assert(__builtin_offsetof(%s, wind$base) == 0, \"invalid object prefix\");\n", s->c_name);
        int id = -1 - (int)s->id;
        if (s->equatable) fprintf(out, "static inline __attribute__((unused)) int wind$equal%d(%s a, %s b) { return 1",
                id, s->c_name, s->c_name);
        for (int i = 0; s->equatable && i < s->nfields; i++) {
            TypeId t = s->fields[i].resolved;
            const WindTypeShape *shape = wind_type_shape(&p->type_table, t);
            if (shape && shape->kind == WIND_TYPE_STRUCT)
                fprintf(out, " && wind$equal%d(a.wind$field%d, b.wind$field%d)", -1 - (int)t, i, i);
            else if (t == WT_STR)
                fprintf(out, " && strcmp(a.wind$field%d, b.wind$field%d) == 0", i, i);
            else fprintf(out, " && a.wind$field%d == b.wind$field%d", i, i);
        }
        if (s->equatable) fputs("; }\n", out);
        if (!wgc) continue;
        fprintf(out, "static void __attribute__((unused)) wind$trace%d(const volatile void *data, size_t count, WindGcVisit visit, void *context) {\n"
                "    const volatile %s *items = data;\n    for (size_t i = 0; i < count; i++) {\n",
                id, s->c_name);
        fputs("        (void)items; (void)visit; (void)context;\n", out);
        if (base) fprintf(out, "        wind$trace%d(&items[i].wind$base, 1, visit, context);\n", -1 - (int)base->id);
        for (int i = 0; i < s->nfields; i++) {
            TypeId t = s->fields[i].resolved;
            const WindTypeShape *shape = wind_type_shape(&p->type_table, t);
            if (shape && shape->kind == WIND_TYPE_STRUCT)
                fprintf(out, "        wind$trace%d(&items[i].wind$field%d, 1, visit, context);\n", -1 - (int)t, i);
            else if (shape && (shape->kind == WIND_TYPE_LIST || shape->kind == WIND_TYPE_DICT || wind_is_reference(p, t)))
                fprintf(out, "        visit(context, items[i].wind$field%d);\n", i);
            else if (t == WT_STR || wind_is_shared(&p->type_table, t))
                fprintf(out, "        visit(context, items[i].wind$field%d);\n", i);
        }
        fputs("    }\n}\n", out);
        if (s->kind == WIND_NOMINAL_STRUCT)
            fprintf(out, "static inline __attribute__((unused)) %s wind$keep%d(%s value) { "
                    "wind$trace%d(&value, 1, wind$keep_field, 0); return value; }\n", s->c_name, id, s->c_name, id);
    }
}

void wind_emit_struct_list_ops(FILE *out, const Program *p, int wgc) {
    for (int i = 0; i < p->nstructures; i++) {
        const WindStruct *s = &p->structures[i];
        if (s->kind != WIND_NOMINAL_STRUCT) continue;
        int id = -1 - (int)s->id;
        fprintf(out, "static inline __attribute__((unused)) _wl *wind$list_new%d(void) { _wl *list = _wl_new(sizeof(%s), WL_STRUCTS); ", id, s->c_name);
        if (wgc) fprintf(out, "list->trace_elements = wind$trace%d; ", id);
        fputs("return list; }\n", out);
        fprintf(out, "static inline __attribute__((unused)) void _wl_push_s%d(_wl *l, %s value) { _wl_push_value(l, &value); }\n", id, s->c_name);
        fprintf(out, "static inline __attribute__((unused)) void _wl_set_s%d(_wl *l, int i, %s value) { _wl_set_value(l, i, &value); }\n", id, s->c_name);
        fprintf(out, "static inline __attribute__((unused)) %s _wl_get_s%d(_wl *l, int i) { %s value; memcpy(&value, _wl_at(l, i), sizeof value); return ",
                s->c_name, id, s->c_name);
        if (wgc) fprintf(out, "wind$keep%d(value)", id);
        else fputs("value", out);
        fputs("; }\n", out);
    }
}

void wind_emit_dispatch(FILE *out, const Program *p, const char *function_prefix, int hosted) {
    for (int i = 0; i < p->nstructures; i++) {
        const WindStruct *s = &p->structures[i];
        if (s->kind != WIND_NOMINAL_CLASS || s->abstract) continue;
        fprintf(out, "static const struct wind$dispatch wind$table%d "
                "__attribute__((unused, aligned(_Alignof(struct wind$dispatch)))) = { .wind$unused = 0",
                -1 - (int)s->id);
        if (hosted && p->threads) fprintf(out, ", .clone = wind$clone%d, .edges = wind$edges%d", -1-(int)s->id, -1-(int)s->id);
        if (!hosted) fprintf(out, ", .wind$size = sizeof(%s), .wind$align = _Alignof(%s)", s->c_name, s->c_name);
        for (int j = 1; j <= p->body.n; j++) if (s->dispatch[j] && !s->dispatch[j]->as.func.no_body)
            fprintf(out, ", .wind$call%d = %s%u", j, function_prefix, s->dispatch[j]->symbol);
        fputs(" };\n", out);
    }
}

void wind_emit_object_call(FILE *out, const Expr *e, void (*expression)(FILE *, const Expr *),
                           const char *(*ctype)(TypeId), const char *prefix,
                            void (*allocation_site)(FILE *, const Expr *), const char *storage) {
    WindCallPlan c = e->call_plan;
    int id = -1 - (int)c.target->as.func.owner_type;
    fputs("({ ", out);
    if (c.receiver) {
        fputs("void *wind$recv = wind$nonnull(", out);
        expression(out, c.receiver);
        fputs("); ", out);
    }
    for (int i = 0; i < c.nargs; i++) {
        fprintf(out, "%s wind$argument%d = ", ctype(c.target->as.func.params[i].resolved), i);
        expression(out, e->as.call.args[i]);
        fputs("; ", out);
    }
    if (storage) {
        fprintf(out, "void *wind$recv = wind$init%d(&%s); ", id, storage);
    } else if (c.form == WIND_CALL_OBJECT_NEW) {
        fprintf(out, "void *wind$recv = wind$new%d(", id);
        if (allocation_site) allocation_site(out, e);
        fputs("); ", out);
    }
    if (c.form == WIND_CALL_DISPATCH)
        fprintf(out, "((struct wind$object *)wind$recv)->dispatch->wind$call%u(", c.dispatch);
    else fprintf(out, "%s%u(", prefix, c.target->symbol);
    fputs(c.form == WIND_CALL_SUPER ? "wind$self" : "wind$recv", out);
    for (int i = 0; i < c.nargs; i++) fprintf(out, ", wind$argument%d", i);
    fputs("); })", out);
}
