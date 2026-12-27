// SPDX-License-Identifier: GPL-3.0-only

#include <stdlib.h>
#include <string.h>
#include "sema/nominal.h"
#include "sema/signature.h"
#include "modules/modules.h"

static int find(const Program *p, const char *name, const WindSource *source) {
    unsigned owner = wind_module_for_source(p, source);
    char renamed[1024];
    unsigned target;
    int alias = wind_expand_alias(p, owner, name, renamed, sizeof renamed, &target);
    if (alias < 0) return -1;
    if (alias) name = renamed;
    WindNameRange range = wind_name_range(&p->nominal_names, NULL, 0, name);
    for (int j = range.begin; j < range.end; j++) {
        int i = p->nominal_names.items[j].ordinal;
        const WindStruct *s = &p->structures[i];
        if (alias ? s->module == target : !s->visible || wind_visibility_has(s->visible, owner)) return i;
    }
    return -1;
}

const WindStruct *wind_struct_by_id(const Program *p, TypeId id) {
    const WindTypeShape *shape = wind_type_shape(&p->type_table, id);
    return shape && shape->kind == WIND_TYPE_STRUCT ? shape->declaration : NULL;
}

const WindStruct *wind_nominal_by_id(const Program *p, TypeId id) {
    const WindTypeShape *shape = wind_type_shape(&p->type_table, id);
    return shape ? shape->declaration : NULL;
}

int wind_is_reference(const Program *p, TypeId id) {
    const WindStruct *s = wind_nominal_by_id(p, id);
    return s && s->kind != WIND_NOMINAL_STRUCT;
}

int wind_reference_distance(const Program *p, TypeId want, TypeId have) {
    if (!wind_is_reference(p, want)) return -1;
    if (have == WT_NULL) return 1;
    for (int d = 0; wind_is_reference(p, have); d++) {
        if (want == have) return d;
        const WindStruct *s = wind_nominal_by_id(p, have);
        for (int i = 0; i < s->nparents; i++)
            if (s->parents[i].resolved == want && want != s->base) return d + 1;
        have = s->base;
    }
    return -1;
}

int wind_member_access(const Program *p, const Stmt *scope, TypeId owner, TypeId receiver, WindAccess access) {
    if (access == WIND_PUBLIC) return 1;
    if (!scope) return 0;
    TypeId caller = scope->as.func.owner_type;
    return caller == owner || (access == WIND_PROTECTED && wind_reference_distance(p, owner, caller) >= 0 &&
           (receiver == WT_UNKNOWN || wind_reference_distance(p, caller, receiver) >= 0));
}

const Stmt *wind_static_field(const Program *p, TypeId owner, const char *name, TypeId *declaring, WindAccess *access) {
    for (const WindStruct *s; (s = wind_nominal_by_id(p, owner)); owner = s->base)
        for (int i = 0; i < s->nstatic; i++) {
            const Stmt *decl = s->static_fields[i];
            if (strcmp(strrchr(decl->as.decl.name, '.') + 1, name)) continue;
            if (declaring) *declaring = owner;
            if (access) *access = s->static_access[i];
            return decl;
        }
    return NULL;
}

int wind_resolve_static(const Program *p, const WindSource *source, const Stmt *scope, Expr *e,
                        int (*value)(const void *, const char *), const void *context) {
    if (e->kind != EX_DOT) return 0;
    char name[1024];
    if (!ast_qualified_name(e->as.dot.obj, name, sizeof name)) return 0;
    TypeId owner = wind_find_nominal(p, name, source, scope), declaring;
    WindAccess access;
    const Stmt *f = wind_static_field(p, owner, e->as.dot.field, &declaring, &access);
    if (!f) return 0;
    name[strcspn(name, ".")] = 0;
    if (value(context, name)) return -2;
    if (!wind_member_access(p, scope, declaring, WT_UNKNOWN, access)) return -1;
    e->global_slot = f;
    e->symbol = f->symbol;
    return 1;
}

const WindStruct *wind_find_struct(const Program *p, const char *name, const WindSource *source) {
    int i = find(p, name, source);
    return i < 0 ? NULL : &p->structures[i];
}

static int find_relative(const Program *p, const char *scope, const char *name, const WindSource *source) {
    if (scope) {
        const char *dot = strrchr(scope, '.');
        char path[1024];
        while (dot) {
            if (snprintf(path, sizeof path, "%.*s%s", (int)(dot - scope + 1), scope, name) < (int)sizeof path) {
                int i = find(p, path, source);
                if (i >= 0) return i;
            }
            const char *parent = NULL;
            for (const char *q = scope; q < dot; q++) if (*q == '.') parent = q;
            dot = parent;
        }
    }
    return find(p, name, source);
}

const WindStruct *wind_find_struct_in(const Program *p, const char *name, const WindSource *source, const Stmt *function) {
    const char *scope = function ? (function->as.func.member_owner ? function->as.func.member_owner : function->as.func.name) : NULL;
    int i = find_relative(p, scope, name, source);
    return i < 0 ? NULL : &p->structures[i];
}

TypeId wind_find_nominal(const Program *p, const char *name, const WindSource *source, const Stmt *scope) {
    const WindStruct *s = wind_find_struct_in(p, name, source, scope);
    return s ? s->id : WT_UNKNOWN;
}

int wind_is_nominal(const Program *p, TypeId type) {
    const WindTypeShape *shape = wind_type_shape(&p->type_table, type);
    return shape && shape->declaration;
}

int wind_lookup_field(const Program *p, TypeId owner, const char *name, WindFieldRef *ref, TypeId *type) {
    const WindStruct *s = wind_nominal_by_id(p, owner);
    if (!s) return 0;
    for (; s; s = wind_nominal_by_id(p, s->base)) {
        int slot = wind_struct_field(s, name);
        if (slot < 0) continue;
        *ref = (WindFieldRef){s->id, slot, s->kind == WIND_NOMINAL_CLASS};
        *type = s->fields[slot].resolved;
        return 1;
    }
    return -1;
}

int wind_struct_field(const WindStruct *s, const char *name) {
    for (int i = 0; i < s->nfields; i++) if (!strcmp(s->fields[i].name, name)) return i;
    return -1;
}

static int at_expr(WindDiagnostics *diags, const WindSource *source, int line, int col, const char *msg) {
    wind_diag_emit(diags, &(WindDiagnostic){.code = WD_CODEGEN, .source = source, .message = msg,
        .primary = {line, col, line, col + 1}});
    return 0;
}

int wind_bind_struct_literal(const WindStruct *s, Expr *e, const WindSource *source, WindDiagnostics *diags) {
    if (!s) return at_expr(diags, source, e->line, e->col, "structure literal requires an expected structure type");
    for (int i = 0; i < e->as.structure.n; i++) {
        int slot = wind_struct_field(s, e->as.structure.names[i]);
        if (slot < 0) return at_expr(diags, source, e->line, e->col, "unknown structure literal field");
        for (int j = 0; j < i; j++) if (e->as.structure.slots[j] == slot)
            return at_expr(diags, source, e->line, e->col, "duplicate structure literal field");
        e->as.structure.slots[i] = slot;
    }
    if (e->as.structure.n != s->nfields)
        return at_expr(diags, source, e->line, e->col, "structure literal must initialize every field");
    return 1;
}

static TypeId shared_type(Program *p, TypeSyntax type, TypeId value) {
    if (type.ownership || ((type.dictionary || type.list_depth) && !type.payload_ownership)) return WT_ERROR;
    if (type.dictionary) {
        if ((type.dict_key != WT_INT && type.dict_key != WT_BOOL && type.dict_key != WT_STR && type.dict_key != WT_FRAC) ||
            (value != WT_INT && value != WT_BOOL && value != WT_STR && value != WT_FRAC)) return WT_ERROR;
        value = wind_intern_type(&p->type_table, (WindTypeShape){.kind=WIND_TYPE_DICT, .element=value, .key=type.dict_key});
    }
    if (type.list_depth && value >= 0 && value != WT_INT && value != WT_BOOL && value != WT_STR && value != WT_FRAC)
        return WT_ERROR;
    for (unsigned i = 0; i < type.list_depth; ++i)
        value = wind_intern_type(&p->type_table, (WindTypeShape){.kind=WIND_TYPE_LIST, .element=value, .key=WT_UNKNOWN});
    if (type.payload_ownership) {
        const WindTypeShape *shape = wind_type_shape(&p->type_table, value);
        if (type.shared == WT_ATOMIC_INT || !shape ||
            (!wind_is_reference(p, value) && shape->kind != WIND_TYPE_LIST && shape->kind != WIND_TYPE_DICT)) return WT_ERROR;
    } else if (value != WT_INT && value != WT_BOOL && value != WT_FRAC && !wind_is_fixed_integer(value) &&
               (value != WT_STR || type.shared == WT_ATOMIC_INT)) return WT_ERROR;
    if (value == WT_INT) return type.shared;
    return wind_intern_type(&p->type_table, (WindTypeShape){.kind = WIND_TYPE_SHARED, .element = value,
        .key = type.shared, .length = type.payload_ownership});
}

int wind_resolve_struct_decl(const Program *p, Stmt *s, const Stmt *function, int (*is_value)(const void *, const char *),
                             const void *context, const WindSource *source, WindDiagnostics *diags) {
    if (s->kind == ST_VAR_DECL && s->as.decl.dtype.base.shared) {
        if (s->as.decl.dtype.base.resolved < 0 && s->as.decl.dtype.nominal == s->as.decl.dtype.base.resolved)
            return 1;
        TypeSyntax inner = s->as.decl.dtype.base;
        inner.shared = 0;
        const WindStruct *object = inner.named ? wind_find_struct_in(p, inner.spelling, source, function) : NULL;
        TypeId shared = shared_type((Program *)p, s->as.decl.dtype.base, object ? object->id : wind_builtin_type(inner));
        if (shared == WT_ERROR || s->as.decl.dtype.kind != DT_SCALAR || !s->as.decl.init)
            return at_expr(diags, source, s->line, s->col, "invalid shared type or missing initializer");
        s->as.decl.dtype.nominal = shared;
        s->as.decl.dtype.base.resolved = shared;
        return 1;
    }
    if (s->kind == ST_VAR_DECL && s->as.decl.dtype.base.named) {
        const WindStruct *type = wind_find_struct_in(p, s->as.decl.dtype.base.spelling, source, function);
        if (!type) return at_expr(diags, source, s->line, s->col, "unknown declaration type");
        s->as.decl.dtype.nominal = type->id;
        return 1;
    }
    Expr *e = s->kind == ST_ASSIGN && s->as.assign.op == TK_ASSIGN ? s->as.assign.target :
              s->kind == ST_EXPR ? s->as.expr.expr : NULL;
    if (!e || e->kind != EX_DOT) return 1;
    char name[1024];
    const Expr *prefix = e->as.dot.obj;
    unsigned list_depth = 0;
    while (prefix->kind == EX_DOT && !strcmp(prefix->as.dot.field, "list")) {
        if (++list_depth > 64) return at_expr(diags, source, e->line, e->col, "list type nesting exceeds 64 levels");
        prefix = prefix->as.dot.obj;
    }
    if (!ast_qualified_name(prefix, name, sizeof name)) return 1;
    const WindStruct *type = wind_find_struct_in(p, name, source, function);
    if (!type) return 1;
    char *dot = strchr(name, '.');
    if (dot) *dot = '\0';
    if (is_value(context, name))
        return at_expr(diags, source, e->line, e->col, "ambiguous declaration or member assignment: name denotes both a type and a value");
    if (!list_depth && wind_static_field(p, type->id, e->as.dot.field, NULL, NULL)) return 1;
    Expr *value = s->kind == ST_ASSIGN ? s->as.assign.value : NULL;
    char *field = e->as.dot.field;
    e->as.dot.field = NULL;
    ast_free_expr(e);
    s->kind = ST_VAR_DECL;
    memset(&s->as, 0, sizeof s->as);
    s->as.decl.name = field;
    s->as.decl.init = value;
    s->as.decl.dtype = (DeclType){.kind = list_depth ? DT_LIST : DT_SCALAR, .nominal = type->id,
                                 .list_depth = list_depth};
    return 1;
}

static int error(WindDiagnostics *diags, const WindStruct *s, WindRange range, const char *message) {
    wind_diag_emit(diags, &(WindDiagnostic){.code = WD_CODEGEN, .source = s->source, .primary = range, .message = message});
    return 0;
}

static int visit(Program *p, WindDiagnostics *diags, unsigned char *color, int index, int hosted, int *order) {
    if (color[index] == 2) return 1;
    color[index] = 1;
    WindStruct *s = &p->structures[index];
    s->equatable = s->kind == WIND_NOMINAL_STRUCT;
    if (s->base != WT_UNKNOWN) {
        int next = (int)(wind_nominal_by_id(p, s->base) - p->structures);
        if (color[next] == 1) return error(diags, s, s->range, "cyclic class inheritance");
        if (!visit(p, diags, color, next, hosted, order)) return 0;
    }
    for (int i = 0; i < s->nfields; i++) {
        Param *f = &s->fields[i];
        for (int j = 0; j < i; j++)
            if (!strcmp(s->fields[j].name, f->name)) return error(diags, s, f->range, "duplicate structure field");
        if (f->type.shared) {
            TypeSyntax inner = f->type;
            inner.shared = 0;
            int candidate = inner.named ? find_relative(p, s->name, inner.spelling, s->source) : -1;
            f->resolved = shared_type(p, f->type, candidate < 0 ? wind_builtin_type(inner) : p->structures[candidate].id);
            if (!hosted || s->kind != WIND_NOMINAL_CLASS || f->resolved == WT_ERROR)
                return error(diags, s, f->type.range, "invalid synchronization field");
            if (++s->leaves > 65536) return error(diags, s, f->range, "structure has too many value fields");
            continue;
        }
        if (f->type.ownership && (!hosted || s->kind != WIND_NOMINAL_CLASS ||
                                  f->type.ownership != WIND_FROZEN ||
                                  (!f->type.named && !f->type.list_depth && !f->type.dictionary)))
            return error(diags, s, f->type.range, "invalid field ownership");
        if (f->type.dictionary) {
            if (!hosted) return error(diags, s, f->type.range, "dictionary fields require the hosted target");
            TypeId elem = wind_builtin_type(f->type), key = f->type.dict_key;
            if ((elem != WT_INT && elem != WT_BOOL && elem != WT_STR && elem != WT_FRAC) ||
                (key != WT_INT && key != WT_BOOL && key != WT_STR && key != WT_FRAC))
                return error(diags, s, f->type.range, "unsupported dictionary field type");
            f->resolved = wind_intern_type(&p->type_table, (WindTypeShape){.kind = WIND_TYPE_DICT, .element = elem, .key = key});
            if (f->resolved == WT_ERROR) return error(diags, s, f->type.range, "too many types");
            s->equatable = 0;
            if (++s->leaves > 65536) return error(diags, s, f->range, "structure has too many value fields");
            continue;
        }
        if (f->type.list_depth) {
            if (!hosted) return error(diags, s, f->type.range, "list fields require the hosted target");
            int target = f->type.named ? find_relative(p, s->name, f->type.spelling, s->source) : -1;
            TypeId elem = target < 0 ? wind_builtin_type(f->type) : p->structures[target].id;
            if (elem >= 0 && elem != WT_INT && elem != WT_BOOL && elem != WT_STR && elem != WT_FRAC)
                return error(diags, s, f->type.range, "unsupported list field element type");
            for (unsigned depth = 0; depth < f->type.list_depth; depth++) {
                elem = wind_intern_type(&p->type_table, (WindTypeShape){.kind = WIND_TYPE_LIST, .element = elem, .key = WT_UNKNOWN});
                if (elem == WT_ERROR) return error(diags, s, f->type.range, "too many types");
            }
            f->resolved = elem;
            s->equatable = 0;
            if (++s->leaves > 65536) return error(diags, s, f->range, "structure has too many value fields");
            continue;
        }
        if (!f->type.named) {
            f->resolved = wind_builtin_type(f->type);
            if (!hosted && (f->resolved == WT_STR || f->resolved == WT_FRAC))
                return error(diags, s, f->type.range, "field type is not available for the freestanding target");
            s->leaves++;
            if (s->leaves > 65536) return error(diags, s, f->range, "structure has too many value fields");
            continue;
        }
        int next = find_relative(p, s->name, f->type.spelling, s->source);
        if (next < 0) return error(diags, s, f->type.range, "unknown structure field type");
        f->resolved = p->structures[next].id;
        if (p->structures[next].kind != WIND_NOMINAL_STRUCT) {
            s->leaves++;
            continue;
        }
        if (color[next] == 1) return error(diags, s, f->type.range, "cyclic structure embedding by value");
        if (!visit(p, diags, color, next, hosted, order)) return 0;
        s->equatable &= p->structures[next].equatable;
        s->leaves += p->structures[next].leaves;
        if (s->leaves > 65536) return error(diags, s, f->range, "structure has too many value fields");
    }
    color[index] = 2;
    if (!s->leaves) s->leaves = 1;
    s->order = (*order)++;
    return 1;
}

int wind_register_nominals(Program *p, WindDiagnostics *diags, int hosted) {
    p->nominal_names.items = wind_name_entries(p->nstructures);
    p->nominal_names.count = p->nstructures;
    for (int i = 0; i < p->nstructures; i++)
        p->nominal_names.items[i] = (WindNameEntry){p->structures[i].name, i};
    wind_name_sort(&p->nominal_names);
    int functions = 0;
    for (int i = 0; i < p->body.n; i++) functions += p->body.items[i]->kind == ST_FUNC;
    p->function_names.items = wind_name_entries(functions);
    for (int i = 0; i < p->body.n; i++) {
        const Stmt *f = p->body.items[i];
        if (f->kind == ST_FUNC) p->function_names.items[p->function_names.count++] =
            (WindNameEntry){f->as.func.constructor ? f->as.func.member_owner : f->as.func.name, i};
    }
    wind_name_sort(&p->function_names);
    for (int i = 0; i < p->nstructures; i++) {
        WindStruct *s = &p->structures[i];
        if (wind_builtin_type((TypeSyntax){.spelling = s->name}) != WT_UNKNOWN)
            return error(diags, s, s->range, "duplicate or reserved type name");
        size_t root = strcspn(s->name, ".");
        for (int j = 0; j < p->naliases; j++) {
            const ModuleAlias *a = &p->aliases[j];
            if (wind_visibility_has(s->visible, a->owner) && strlen(a->name) == root &&
                !strncmp(a->name, s->name, root))
                return error(diags, s, s->range, "type path conflicts with an import alias");
        }
        WindNameRange types = wind_name_range(&p->nominal_names, NULL, 0, s->name);
        for (int k = types.begin; k < types.end; k++) {
            int j = p->nominal_names.items[k].ordinal;
            if (j >= i) break;
            if (s->module == p->structures[j].module || wind_visibility_intersects(s->visible, p->structures[j].visible))
                return error(diags, s, s->range, "duplicate or reserved type name");
        }
        WindNameRange family = wind_name_range(&p->function_names, NULL, 0, s->name);
        for (int k = family.begin; k < family.end; k++) {
            const Stmt *f = p->body.items[p->function_names.items[k].ordinal];
            if (!f->as.func.member_owner &&
                (s->module == f->as.func.hosted_module || wind_visibility_intersects(s->visible, f->as.func.hosted_visible)))
                return error(diags, s, s->range, "structure name conflicts with a function");
        }
        WindTypeKind shape = s->kind == WIND_NOMINAL_STRUCT ? WIND_TYPE_STRUCT :
            s->kind == WIND_NOMINAL_CLASS ? WIND_TYPE_CLASS : WIND_TYPE_INTERFACE;
        s->id = wind_intern_type(&p->type_table, (WindTypeShape){.kind = shape, .declaration = s});
        if (s->id == WT_ERROR) return error(diags, s, s->range, "too many types");
        snprintf(s->c_name, sizeof s->c_name, "struct wind$struct%d", -1 - (int)s->id);
    }
    for (int i = 0; i < p->nstructures; i++) {
        WindStruct *s = &p->structures[i];
        for (int j = 0; j < s->nparents; j++) {
            TypeSyntax *t = &s->parents[j];
            int index = t->named ? find_relative(p, s->name, t->spelling, s->source) : -1;
            if (index < 0 || p->structures[index].kind == WIND_NOMINAL_STRUCT)
                return error(diags, s, t->range, "expected a base class or interface");
            t->resolved = p->structures[index].id;
            if (p->structures[index].kind == WIND_NOMINAL_CLASS) {
                if (j) return error(diags, s, t->range, "the only base class must be listed first");
                s->base = t->resolved;
            }
            for (int k = 0; k < j; k++) if (s->parents[k].resolved == t->resolved)
                return error(diags, s, t->range, "duplicate base or interface");
        }
    }
    unsigned char *color = calloc(p->nstructures ? (size_t)p->nstructures : 1, 1);
    if (!color) { perror("calloc"); exit(1); }
    int ok = 1, order = 0;
    for (int i = 0; i < p->nstructures && ok; i++) ok = visit(p, diags, color, i, hosted, &order);
    free(color);
    for (int i = 0; i < p->body.n && ok; i++) {
        Stmt *s = p->body.items[i];
        if (s->kind == ST_VAR_DECL && s->as.decl.is_global && s->as.decl.dtype.base.named) {
            int j = find(p, s->as.decl.dtype.base.spelling, s->source);
            if (j < 0) return at_expr(diags, s->source, s->line, s->col, "unknown declaration type");
            s->as.decl.dtype.nominal = p->structures[j].id;
        }
        if (s->kind != ST_FUNC) continue;
        s->symbol = (SymbolId)i + 1;
        s->as.func.owner_type = WT_UNKNOWN;
        if (s->as.func.member_owner) {
            const WindStruct *owner = wind_find_struct(p, s->as.func.member_owner, s->source);
            if (!owner) return at_expr(diags, s->source, s->line, s->col, "unknown member owner");
            if (!s->as.func.constructor && wind_struct_field(owner, s->as.func.name) >= 0)
                return at_expr(diags, s->source, s->line, s->col, "method name conflicts with a field");
            s->as.func.owner_type = owner->id;
            if (s->as.func.constructor) s->as.func.ret.resolved = owner->id;
            s->as.func.object_receiver = owner->kind != WIND_NOMINAL_STRUCT && !(s->as.func.flags & WIND_STATIC);
            if (s->as.func.constructor && owner->kind == WIND_NOMINAL_STRUCT && !owner->nfields) {
                Expr *empty = calloc(1, sizeof *empty);
                if (!empty) { perror("allocate empty structure literal"); exit(1); }
                empty->kind = EX_STRUCT;
                empty->line = s->line;
                empty->col = s->col;
                s->as.func.body.items[0]->as.decl.init = empty;
            }
        }
        TypeSyntax *t = &s->as.func.ret;
        for (int j = -1; j < s->as.func.nparams; j++) {
            if (j >= 0) t = &s->as.func.params[j].type;
            if (t->named) {
                int index = find_relative(p, s->as.func.member_owner ? s->as.func.member_owner : s->as.func.name,
                                          t->spelling, s->source);
                if (index >= 0) t->resolved = p->structures[index].id;
            }
            TypeId resolved = wind_signature_type(*t);
            if (t->shared) {
                TypeSyntax inner = *t;
                inner.shared = 0;
                resolved = shared_type(p, *t, wind_signature_type(inner));
                if (resolved == WT_ERROR) {
                    if (t->shared == WT_CHANNEL_INT && t->payload_ownership == WIND_UNIQUE &&
                        t->named && wind_signature_type(inner) == WT_UNKNOWN) resolved = WT_UNKNOWN;
                    else return at_expr(diags, s->source, t->range.line, t->range.col, "invalid shared value type");
                }
                t->resolved = resolved;
            }
            if (!t->shared && (t->list_depth || t->dictionary)) {
                if (!hosted) return at_expr(diags, s->source, t->range.line, t->range.col, "collection signatures require the hosted target");
                if (resolved == WT_VOID || resolved == WT_UNKNOWN || wind_is_fixed_integer(resolved))
                    return at_expr(diags, s->source, t->range.line, t->range.col, "unsupported collection signature element type");
                if (t->dictionary) resolved = wind_intern_type(&p->type_table,
                    (WindTypeShape){.kind = WIND_TYPE_DICT, .element = resolved, .key = t->dict_key});
                for (unsigned depth = 0; depth < t->list_depth; depth++) resolved = wind_intern_type(&p->type_table,
                    (WindTypeShape){.kind = WIND_TYPE_LIST, .element = resolved, .key = WT_UNKNOWN});
            }
            if (j < 0) s->as.func.result_type = resolved;
            else s->as.func.params[j].resolved = resolved;
        }
    }
    return ok && wind_check_object_contracts(p, diags);
}

static int member_error(WindDiagnostics *diags, const Stmt *f, const char *message) {
    wind_diag_emit(diags, &(WindDiagnostic){.code = WD_CODEGEN, .source = f->source,
        .primary = f->as.func.name_range, .message = message});
    return 0;
}

static const Stmt *class_method(const Program *p, TypeId type, const Stmt *signature) {
    for (const WindStruct *s; (s = wind_nominal_by_id(p, type)); type = s->base)
        for (int i = 0; i < p->body.n; i++) {
            const Stmt *m = p->body.items[i];
            if (m->kind == ST_FUNC && m->as.func.owner_type == type && !m->as.func.constructor &&
                !strcmp(m->as.func.name, signature->as.func.name) && wind_same_parameters(m, signature)) return m;
        }
    return NULL;
}

static int interface_method(const Program *p, const Stmt *f, TypeId type) {
    if (f->kind != ST_FUNC) return 0;
    const WindStruct *s = wind_nominal_by_id(p, f->as.func.owner_type);
    return s && s->kind == WIND_NOMINAL_INTERFACE && wind_reference_distance(p, s->id, type) >= 0;
}

static int super_constructor(const Stmt *s) {
    if (s->kind != ST_EXPR || s->as.expr.expr->kind != EX_CALL) return 0;
    const Expr *c = s->as.expr.expr->as.call.callee;
    return c->kind == EX_DOT && c->as.dot.obj->kind == EX_IDENT &&
           !strcmp(c->as.dot.obj->as.ident, "super") && !strcmp(c->as.dot.field, "constructor");
}

int wind_check_object_contracts(Program *p, WindDiagnostics *diags) {
    for (int i = 0; i < p->body.n; i++) {
        Stmt *f = p->body.items[i];
        if (f->kind != ST_FUNC || !f->as.func.object_receiver) continue;
        const WindStruct *s = wind_nominal_by_id(p, f->as.func.owner_type);
        unsigned flags = f->as.func.flags;
        if (s->kind == WIND_NOMINAL_INTERFACE) {
            if (flags || f->as.func.access != WIND_PUBLIC)
                return member_error(diags, f, "interface methods are public and do not take modifiers");
            f->as.func.virtual_slot = f->symbol;
        } else if (f->as.func.constructor) {
            if (s->base != WT_UNKNOWN && (f->as.func.body.n < 3 || !super_constructor(f->as.func.body.items[1])))
                return member_error(diags, f, "derived constructor must begin with super.constructor(...)");
        } else {
            if ((flags & WIND_ABSTRACT) && (!s->abstract || !f->as.func.no_body || f->as.func.access == WIND_PRIVATE))
                return member_error(diags, f, "abstract method requires an abstract class, no body and non-private access");
            if (flags & (WIND_VIRTUAL | WIND_ABSTRACT)) f->as.func.virtual_slot = f->symbol;
        }
    }
    for (int order = 0; order < p->nstructures; order++) {
        WindStruct *s = p->structures;
        while (s->order != order) s++;
        if (s->kind != WIND_NOMINAL_CLASS) continue;
        s->dispatch = calloc((size_t)p->body.n + 1, sizeof *s->dispatch);
        if (!s->dispatch) { perror("allocate dispatch slots"); exit(1); }
        const WindStruct *base = wind_nominal_by_id(p, s->base);
        if (base) memcpy(s->dispatch, base->dispatch, ((size_t)p->body.n + 1) * sizeof *s->dispatch);
        for (int i = 0; i < s->nstatic; i++) {
            const Stmt *field = s->static_fields[i];
            const char *name = strrchr(field->as.decl.name, '.') + 1;
            WindFieldRef ref;
            TypeId t;
            if (wind_lookup_field(p, s->id, name, &ref, &t) > 0 || wind_static_field(p, s->base, name, NULL, NULL))
                return error(diags, s, s->range, "static field conflicts with another field");
        }
        for (int i = 0; i < s->nfields; i++) {
            WindFieldRef ref;
            TypeId t;
            if (wind_lookup_field(p, s->base, s->fields[i].name, &ref, &t) > 0)
                return error(diags, s, s->fields[i].range, "field hides an inherited field");
            for (int j = 0; j < p->body.n; j++) {
                const Stmt *m = p->body.items[j];
                if (m->kind == ST_FUNC && m->as.func.owner_type != WT_UNKNOWN && !m->as.func.constructor &&
                    wind_reference_distance(p, m->as.func.owner_type, s->base) >= 0 && !strcmp(m->as.func.name, s->fields[i].name))
                    return error(diags, s, s->fields[i].range, "field name conflicts with an inherited method");
            }
        }
        for (int i = 0; i < p->body.n; i++) {
            Stmt *m = p->body.items[i];
            if (m->kind != ST_FUNC || m->as.func.owner_type != s->id || m->as.func.constructor) continue;
            unsigned flags = m->as.func.flags;
            if ((flags & WIND_STATIC) && (flags & ~WIND_STATIC))
                return member_error(diags, m, "static method cannot be virtual, abstract or override");
            if (wind_static_field(p, s->id, m->as.func.name, NULL, NULL))
                return member_error(diags, m, "method name conflicts with a static field");
            WindFieldRef ref;
            TypeId t;
            if (wind_lookup_field(p, s->base, m->as.func.name, &ref, &t) > 0)
                return member_error(diags, m, "method name conflicts with an inherited field");
            const Stmt *inherited = class_method(p, s->base, m);
            if (inherited) {
                if (!(flags & WIND_OVERRIDE) || !inherited->as.func.virtual_slot ||
                    inherited->as.func.result_type != m->as.func.result_type ||
                    inherited->as.func.access == WIND_PRIVATE ||
                    (inherited->as.func.access == WIND_PUBLIC && m->as.func.access != WIND_PUBLIC) ||
                    m->as.func.access == WIND_PRIVATE)
                    return member_error(diags, m, "overriding requires override, an inherited virtual method, matching result and non-narrowed access");
                m->as.func.virtual_slot = inherited->as.func.virtual_slot;
            } else if (flags & WIND_OVERRIDE) {
                int found = 0;
                for (int j = 0; j < p->body.n; j++) {
                    const Stmt *f = p->body.items[j];
                    if (interface_method(p, f, s->id) && !strcmp(f->as.func.name, m->as.func.name) &&
                        wind_same_parameters(f, m) && f->as.func.result_type == m->as.func.result_type) found = 1;
                }
                if (!found) return member_error(diags, m, "override has no matching inherited method");
                m->as.func.virtual_slot = m->symbol;
            }
            if (m->as.func.virtual_slot) s->dispatch[m->as.func.virtual_slot] = m;
        }
        for (int i = 0; i < p->body.n; i++) {
            const Stmt *contract = p->body.items[i];
            if (!interface_method(p, contract, s->id)) continue;
            const Stmt *implementation = class_method(p, s->id, contract), *fallback = NULL;
            if (implementation && (implementation->as.func.flags & WIND_STATIC ||
                implementation->as.func.access != WIND_PUBLIC || implementation->as.func.result_type != contract->as.func.result_type))
                return member_error(diags, implementation, "interface implementation requires a matching public instance method");
            for (int j = 0; j < p->body.n; j++) {
                const Stmt *other = p->body.items[j];
                if (!interface_method(p, other, s->id) || strcmp(other->as.func.name, contract->as.func.name) ||
                    !wind_same_parameters(other, contract)) continue;
                if (other->as.func.result_type != contract->as.func.result_type)
                    return error(diags, s, s->range, "incompatible interface results for the same signature");
                if (implementation || other->as.func.no_body) continue;
                if (fallback && fallback != other) return error(diags, s, s->range, "conflicting interface default methods");
                fallback = other;
            }
            s->dispatch[contract->symbol] = implementation ? implementation : fallback;
            if (!s->abstract && !s->dispatch[contract->symbol])
                return error(diags, s, s->range, "class does not implement an interface method");
        }
        for (int i = 1; !s->abstract && i <= p->body.n; i++)
            if (s->dispatch[i] && s->dispatch[i]->as.func.no_body)
                return error(diags, s, s->range, "concrete class has an abstract method");
    }
    return 1;
}
