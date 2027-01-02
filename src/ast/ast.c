// SPDX-License-Identifier: GPL-3.0-only

#include <stdio.h>
#include <inttypes.h>
#include <stdlib.h>
#include <string.h>

#include "ast/ast.h"

static Expr *new_expr(ExprKind kind, int line, int col) {
    Expr *e = (Expr *)calloc(1, sizeof(Expr));
    if (!e) { perror("malloc"); exit(1); }
    e->kind = kind; e->line = line; e->col = col;
    return e;
}

Expr *ast_int(long v, int line, int col) {
    Expr *e = new_expr(EX_INT, line, col); e->as.ival = v; return e;
}
Expr *ast_frac(double v, int line, int col) {
    Expr *e = new_expr(EX_FRAC, line, col); e->as.fval = v; return e;
}
Expr *ast_str(char *raw, int line, int col) {
    Expr *e = new_expr(EX_STR, line, col); e->as.sval = raw; return e;
}
Expr *ast_interp(char **lits, Expr **exprs, WindRange *ranges, int n, int line, int col) {
    Expr *e = new_expr(EX_INTERP, line, col);
    e->as.interp.lits = lits; e->as.interp.exprs = exprs; e->as.interp.n = n;
    e->as.interp.ranges = ranges;
    return e;
}
Expr *ast_ident(char *nm, int line, int col) {
    Expr *e = new_expr(EX_IDENT, line, col); e->as.ident = nm; return e;
}
Expr *ast_typed(TypeSyntax t, char *nm, int line, int col) {
    Expr *e = new_expr(EX_TYPED, line, col);
    e->as.typed.type = t; e->as.typed.name = nm; return e;
}
Expr *ast_dot(Expr *obj, char *field, int line, int col) {
    Expr *e = new_expr(EX_DOT, line, col);
    e->as.dot.obj = obj; e->as.dot.field = field; return e;
}
Expr *ast_call(Expr *callee, Expr **args, int nargs, int line, int col) {
    Expr *e = new_expr(EX_CALL, line, col);
    e->as.call.callee = callee; e->as.call.args = args; e->as.call.nargs = nargs; return e;
}
Expr *ast_index(Expr *coll, Expr *idx, int line, int col) {
    Expr *e = new_expr(EX_INDEX, line, col);
    e->as.index.coll = coll; e->as.index.idx = idx; return e;
}
Expr *ast_list(Expr **items, int n, int line, int col) {
    Expr *e = new_expr(EX_LIST, line, col);
    e->as.list.items = items; e->as.list.n = n; return e;
}
Expr *ast_dict(Expr **keys, Expr **vals, int n, int line, int col) {
    Expr *e = new_expr(EX_DICT, line, col);
    e->as.dict.keys = keys; e->as.dict.vals = vals; e->as.dict.n = n; return e;
}
Expr *ast_group(Expr *inner, int line, int col) {
    Expr *e = new_expr(EX_GROUP, line, col);
    e->as.group.inner = inner; return e;
}
Expr *ast_unary(TokenKind op, Expr *inner, int line, int col) {
    Expr *e = new_expr(EX_UNARY, line, col);
    e->as.unary.op = op; e->as.unary.e = inner; return e;
}
Expr *ast_binary(TokenKind op, Expr *l, Expr *r, int line, int col) {
    Expr *e = new_expr(EX_BINARY, line, col);
    e->as.binary.op = op; e->as.binary.l = l; e->as.binary.r = r; return e;
}

Stmt *ast_stmt(StmtKind kind, int line, int col) {
    Stmt *s = (Stmt *)calloc(1, sizeof(Stmt));
    if (!s) { perror("malloc"); exit(1); }
    s->kind = kind; s->line = line; s->col = col;
    return s;
}

void block_push(Block *b, Stmt *s) {
    b->items = (Stmt **)realloc(b->items, (size_t)(b->n + 1) * sizeof(Stmt *));
    if (!b->items) { perror("realloc"); exit(1); }
    b->items[b->n++] = s;
}

void ast_free_expr(Expr *e) {
    if (!e) return;
    switch (e->kind) {
        case EX_STRUCT:
            for (int i = 0; i < e->as.structure.n; i++) {
                free(e->as.structure.names[i]);
                ast_free_expr(e->as.structure.values[i]);
            }
            free(e->as.structure.names);
            free(e->as.structure.values);
            free(e->as.structure.slots);
            break;
        case EX_INT: case EX_FRAC: break;
        case EX_STR:   free(e->as.sval); break;
        case EX_INTERP:
            for (int i = 0; i < e->as.interp.n; i++) ast_free_expr(e->as.interp.exprs[i]);
            for (int i = 0; i < e->as.interp.n + 1; i++) free(e->as.interp.lits[i]);
            free(e->as.interp.exprs); free(e->as.interp.lits); free(e->as.interp.ranges); break;
        case EX_IDENT: free(e->as.ident); break;
        case EX_TYPED: free(e->as.typed.name); break;
        case EX_DOT:
            ast_free_expr(e->as.dot.obj); free(e->as.dot.field); break;
        case EX_CALL:
            ast_free_expr(e->as.call.callee);
            for (int i = 0; i < e->as.call.nargs; i++) ast_free_expr(e->as.call.args[i]);
            free(e->as.call.args); break;
        case EX_INDEX:
            ast_free_expr(e->as.index.coll); ast_free_expr(e->as.index.idx); break;
        case EX_LIST:
            for (int i = 0; i < e->as.list.n; i++) ast_free_expr(e->as.list.items[i]);
            free(e->as.list.items); break;
        case EX_DICT:
            for (int i = 0; i < e->as.dict.n; i++) {
                ast_free_expr(e->as.dict.keys[i]);
                ast_free_expr(e->as.dict.vals[i]);
            }
            free(e->as.dict.keys); free(e->as.dict.vals); break;
        case EX_GROUP: ast_free_expr(e->as.group.inner); break;
        case EX_UNARY: ast_free_expr(e->as.unary.e); break;
        case EX_BINARY:
            ast_free_expr(e->as.binary.l); ast_free_expr(e->as.binary.r); break;
    }
    free(e);
}

void ast_free_block(Block *b);

void ast_free_stmt(Stmt *s) {
    if (!s) return;
    switch (s->kind) {
        case ST_VAR_DECL:
            free(s->as.decl.name);
            if (s->as.decl.dtype.base.named) free((char *)s->as.decl.dtype.base.spelling);
            ast_free_expr(s->as.decl.init);
            if (s->as.decl.dtype.kind == DT_ARRAY) ast_free_expr(s->as.decl.dtype.array_size);
            break;
        case ST_ASSIGN:
            ast_free_expr(s->as.assign.target);
            ast_free_expr(s->as.assign.value);
            break;
        case ST_IF:
            for (int i = 0; i < s->as.iff.nclauses; i++) {
                ast_free_expr(s->as.iff.clauses[i].cond);
                ast_free_block(&s->as.iff.clauses[i].body);
            }
            free(s->as.iff.clauses);
            if (s->as.iff.has_else) ast_free_block(&s->as.iff.else_b);
            break;
        case ST_WHILE:
            ast_free_expr(s->as.whilel.cond); ast_free_block(&s->as.whilel.body); break;
        case ST_REPEAT:
            ast_free_expr(s->as.repeatl.count); ast_free_block(&s->as.repeatl.body); break;
        case ST_LOCK: case ST_LOOP:
            free(s->as.loopl.var); ast_free_expr(s->as.loopl.coll);
            ast_free_block(&s->as.loopl.body); break;
        case ST_FOR:
            free(s->as.forr.var); ast_free_expr(s->as.forr.from); ast_free_expr(s->as.forr.to);
            ast_free_block(&s->as.forr.body); break;
        case ST_FUNC:
            free(s->as.func.name);
            free(s->as.func.member_owner);
            if (s->as.func.ret.named) free((char *)s->as.func.ret.spelling);
            for (int i = 0; i < s->as.func.nparams; i++) {
                free(s->as.func.params[i].name);
                if (s->as.func.params[i].type.named) free((char *)s->as.func.params[i].type.spelling);
            }
            free(s->as.func.params);
            ast_free_block(&s->as.func.body); break;
        case ST_RETURN: ast_free_expr(s->as.ret.value); break;
        case ST_BREAK: case ST_CONTINUE: break;
        case ST_TRY:
            ast_free_block(&s->as.tryc.body); free(s->as.tryc.catch_var);
            ast_free_block(&s->as.tryc.catch_b); break;
        case ST_THROW: ast_free_expr(s->as.throwc.value); break;
        case ST_DEFER: ast_free_block(&s->as.defer.body); break;
        case ST_HTTP_SERVE:
            ast_free_expr(s->as.serve.port);
            for (int i = 0; i < s->as.serve.nroutes; i++) {
                ast_free_expr(s->as.serve.routes[i].path);
                ast_free_expr(s->as.serve.routes[i].handler);
            }
            free(s->as.serve.routes);
            ast_free_block(&s->as.serve.body);
            break;
        case ST_EXPR: ast_free_expr(s->as.expr.expr); break;
    }
    free(s);
}

void ast_free_block(Block *b) {
    if (!b) return;
    for (int i = 0; i < b->n; i++) ast_free_stmt(b->items[i]);
    free(b->items); b->items = NULL; b->n = 0;
}

/* Sparse sorted sets: memory scales with actual imports, not the highest module ID.
 * Sets have stable addresses and are freed together with the entry Program. */
struct WindVisibility {
    unsigned *ids;
    size_t count, capacity;
    struct WindVisibility *next;
};

static size_t visibility_lower_bound(const WindVisibility *set, unsigned module) {
    size_t lo = 0, hi = set ? set->count : 0;
    while (lo < hi) {
        size_t mid = lo + (hi - lo) / 2;
        if (set->ids[mid] < module) lo = mid + 1;
        else hi = mid;
    }
    return lo;
}

int wind_visibility_has(const WindVisibility *set, unsigned module) {
    size_t i = visibility_lower_bound(set, module);
    return set && i < set->count && set->ids[i] == module;
}

int wind_visibility_intersects(const WindVisibility *a, const WindVisibility *b) {
    if (!a || !b) return 0;
    if (a->count > b->count) { const WindVisibility *tmp = a; a = b; b = tmp; }
    for (size_t i = 0; i < a->count; i++)
        if (wind_visibility_has(b, a->ids[i])) return 1;
    return 0;
}

void wind_visibility_add(Program *p, WindVisibility **slot, unsigned module) {
    WindVisibility *set = *slot;
    if (!set) {
        set = calloc(1, sizeof *set);
        if (!set) { perror("allocate visibility set"); exit(1); }
        set->next = p->visibility_sets;
        p->visibility_sets = set;
        *slot = set;
    }
    size_t i = visibility_lower_bound(set, module);
    if (i < set->count && set->ids[i] == module) return;
    if (set->count == set->capacity) {
        if (set->capacity > SIZE_MAX / 2 / sizeof *set->ids) {
            fputs("module visibility set too large\n", stderr); exit(1);
        }
        size_t capacity = set->capacity ? set->capacity * 2 : 4;
        unsigned *ids = realloc(set->ids, capacity * sizeof *ids);
        if (!ids) { perror("grow visibility set"); exit(1); }
        set->ids = ids;
        set->capacity = capacity;
    }
    memmove(set->ids + i + 1, set->ids + i, (set->count - i) * sizeof *set->ids);
    set->ids[i] = module;
    set->count++;
}

unsigned wind_module_for_source(const Program *p, const WindSource *source) {
    if (source)
        for (unsigned i = 1; i < p->nmodules; i++)
            if (p->module_sources[i] == source) return i;
    return 0;
}

static void visibility_destroy(Program *p) {
    while (p->visibility_sets) {
        WindVisibility *set = p->visibility_sets;
        p->visibility_sets = set->next;
        free(set->ids);
        free(set);
    }
    free(p->module_sources);
    p->module_sources = NULL;
    p->nmodules = 0;
}

void ast_free_program(Program *p) {
    if (!p) return;
    free(p->globals);
    free(p->function_names.items);
    free(p->nominal_names.items);
    ast_free_block(&p->body);
    for (int i = 0; i < p->nimports; i++) {
        Import *im = &p->imports[i];
        free(im->module);
        for (int j = 0; j < im->nnames; j++) free(im->names[j]);
        free(im->names);
    }
    for (int i = 0; i < p->nnative; i++) {
        wind_c_free(p->native_imports[i].api);
        free(p->native_imports[i].name);
    }
    for (int i = 0; i < p->nimports; i++) free(p->imports[i].alias);
    free(p->imports);
    p->imports = NULL;
    for (int i = 0; i < p->naliases; i++) {
        free(p->aliases[i].name);
        free(p->aliases[i].member);
    }
    free(p->aliases);
    for (int i = 0; i < p->nstructures; i++) {
        WindStruct *s = &p->structures[i];
        for (int j = 0; j < s->nparents; j++) if (s->parents[j].named) free((char *)s->parents[j].spelling);
        free(s->parents);
        free(s->field_access);
        free(s->static_fields);
        free(s->static_access);
        free(s->dispatch);
        for (int j = 0; j < s->nfields; j++) {
            free(s->fields[j].name);
            if (s->fields[j].type.named) free((char *)s->fields[j].type.spelling);
        }
        free(s->fields);
        free(s->name);
    }
    free(p->structures);
    wind_type_table_destroy(&p->type_table);
    visibility_destroy(p);
    p->nimports = p->nnative = p->naliases = 0;
}

int ast_qualified_name(const Expr *e, char *out, size_t capacity) {
    if (e->kind == EX_IDENT) {
        size_t n = strlen(e->as.ident);
        if (n >= capacity) return 0;
        memcpy(out, e->as.ident, n + 1);
        return 1;
    }
    if (e->kind != EX_DOT || !ast_qualified_name(e->as.dot.obj, out, capacity)) return 0;
    size_t n = strlen(out), part = strlen(e->as.dot.field);
    if (capacity - n <= part + 1) return 0;
    out[n] = '.';
    memcpy(out + n + 1, e->as.dot.field, part + 1);
    return 1;
}

static void indent(FILE *o, int d) { for (int i = 0; i < d; i++) fputs("  ", o); }

int ast_block_returns(const Block *block) {
    for (int i = 0; i < block->n; i++) {
        const Stmt *stmt = block->items[i];
        if (stmt->kind == ST_RETURN || stmt->kind == ST_THROW) return 1;
        if (stmt->kind == ST_TRY && ast_block_returns(&stmt->as.tryc.body) &&
            ast_block_returns(&stmt->as.tryc.catch_b)) return 1;
        if (stmt->kind != ST_IF || !stmt->as.iff.has_else || !ast_block_returns(&stmt->as.iff.else_b)) continue;
        int j = 0;
        while (j < stmt->as.iff.nclauses && ast_block_returns(&stmt->as.iff.clauses[j].body)) j++;
        if (j == stmt->as.iff.nclauses) return 1;
    }
    return 0;
}

static const char *type_name(TypeSyntax t) {
    return t.spelling ? t.spelling : "?";
}

static void dump_type(FILE *o, TypeSyntax type) {
    WindOwnership ownership = type.shared ? type.payload_ownership : type.ownership;
    if (type.shared == WT_CHANNEL_INT) fputs("Channel<", o);
    if (type.shared == WT_MUTEX_INT) fputs("Mutex<", o);
    if (type.shared == WT_ATOMIC_INT) fputs("Atomic<", o);
    switch (ownership) {
        case WIND_LOCAL: break;
        case WIND_UNIQUE: fputs("unique<", o); break;
        case WIND_FROZEN: fputs("frozen<", o); break;
        case WIND_BORROW: fputs("borrow<", o); break;
        case WIND_BORROW_MUT: fputs("borrow_mut<", o); break;
    }
    if (type.dictionary) fprintf(o, "dict[%s,", wind_builtin_type_name(type.dict_key));
    fputs(type_name(type), o);
    if (type.dictionary) fputc(']', o);
    for (unsigned i = 0; i < type.list_depth; i++) fputs(".list", o);
    if (ownership) fputc('>', o);
    if (type.shared) fputc('>', o);
}

static const char *tok_name(TokenKind t) { return wind_token_kind_name(t); }

static void dump_expr(FILE *o, const Expr *e, int d) {
    indent(o, d);
    if (!e) { fprintf(o, "<null>\n"); return; }
    switch (e->kind) {
        case EX_STRUCT:
            fputs("Struct literal\n", o);
            for (int i = 0; i < e->as.structure.n; i++) {
                indent(o, d + 1);
                fprintf(o, "%s:\n", e->as.structure.names[i]);
                dump_expr(o, e->as.structure.values[i], d + 2);
            }
            break;
        case EX_INT:
            if (e->integer.is_bool) fprintf(o, "Int %ld\n", e->as.ival);
            else if (e->integer.overflow) fputs("Int <out of range>\n", o);
            else fprintf(o, "Int %" PRIu64 "\n", e->integer.magnitude);
            break;
        case EX_FRAC:  fprintf(o, "Frac %g\n", e->as.fval); break;
        case EX_STR:   fprintf(o, "Str \"%s\"\n", e->as.sval ? e->as.sval : ""); break;
        case EX_INTERP:
            fprintf(o, "Interp (%d плейсхолдеров)\n", e->as.interp.n);
            for (int i = 0; i < e->as.interp.n; i++) {
                indent(o, d + 1); fprintf(o, "lit[%d]: \"%s\"\n", i, e->as.interp.lits[i]);
                indent(o, d + 1); fprintf(o, "expr[%d]:\n", i);
                dump_expr(o, e->as.interp.exprs[i], d + 2);
            }
            indent(o, d + 1);
            fprintf(o, "lit[%d]: \"%s\"\n", e->as.interp.n, e->as.interp.lits[e->as.interp.n]);
            break;
        case EX_IDENT: fprintf(o, "Ident %s\n", e->as.ident); break;
        case EX_TYPED: fprintf(o, "Typed %s.%s\n", type_name(e->as.typed.type), e->as.typed.name); break;
        case EX_DOT:
            fprintf(o, "Dot .%s\n", e->as.dot.field);
            dump_expr(o, e->as.dot.obj, d + 1); break;
        case EX_CALL:
            fprintf(o, "Call (%d args)\n", e->as.call.nargs);
            indent(o, d + 1); fprintf(o, "callee:\n");
            dump_expr(o, e->as.call.callee, d + 2);
            for (int i = 0; i < e->as.call.nargs; i++) {
                indent(o, d + 1); fprintf(o, "arg %d:\n", i);
                dump_expr(o, e->as.call.args[i], d + 2);
            }
            break;
        case EX_INDEX:
            fprintf(o, "Index\n");
            indent(o, d + 1); fprintf(o, "coll:\n"); dump_expr(o, e->as.index.coll, d + 2);
            indent(o, d + 1); fprintf(o, "idx:\n");  dump_expr(o, e->as.index.idx, d + 2);
            break;
        case EX_LIST:
            fprintf(o, "List [%d]\n", e->as.list.n);
            for (int i = 0; i < e->as.list.n; i++) dump_expr(o, e->as.list.items[i], d + 1);
            break;
        case EX_DICT:
            fprintf(o, "Dict [%d]\n", e->as.dict.n);
            for (int i = 0; i < e->as.dict.n; i++) {
                indent(o, d + 1); fprintf(o, "key:\n"); dump_expr(o, e->as.dict.keys[i], d + 2);
                indent(o, d + 1); fprintf(o, "val:\n"); dump_expr(o, e->as.dict.vals[i], d + 2);
            }
            break;
        case EX_GROUP:
            fprintf(o, "Group\n"); dump_expr(o, e->as.group.inner, d + 1); break;
        case EX_UNARY:
            fprintf(o, "Unary %s\n", tok_name(e->as.unary.op));
            dump_expr(o, e->as.unary.e, d + 1); break;
        case EX_BINARY:
            fprintf(o, "Binary %s\n", tok_name(e->as.binary.op));
            dump_expr(o, e->as.binary.l, d + 1);
            dump_expr(o, e->as.binary.r, d + 1);
            break;
    }
}

static void dump_decltype(FILE *o, const DeclType *dt) {
    switch (dt->kind) {
        case DT_SCALAR: dump_type(o, dt->base); break;
        case DT_LIST: {
            dump_type(o, dt->base);
            unsigned inner = dt->base.shared ? 0 : dt->base.list_depth;
            for (unsigned i = inner; i < dt->list_depth; i++) fputs(".list", o);
            break;
        }
        case DT_ARRAY:  fprintf(o, "%s[]", type_name(dt->base)); break;
        case DT_DICT:
            if (dt->val.dictionary) dump_type(o, dt->val);
            else fprintf(o, "dict[%s,%s]", type_name(dt->key), type_name(dt->val));
            break;
        case DT_INFER:  fprintf(o, "var (inferred)"); break;
    }
}

static void dump_block(FILE *o, const Block *b, int d);

static void dump_stmt(FILE *o, const Stmt *s, int d) {
    indent(o, d);
    switch (s->kind) {
        case ST_VAR_DECL:
            if (s->as.decl.is_global) fputs("global ", o);
            if (s->as.decl.is_const) fputs("const ", o);
            fprintf(o, "VarDecl %s : ", s->as.decl.name);
            dump_decltype(o, &s->as.decl.dtype); fputc('\n', o);
            if (s->as.decl.init) {
                indent(o, d + 1); fprintf(o, "init:\n");
                dump_expr(o, s->as.decl.init, d + 2);
            }
            break;
        case ST_ASSIGN:
            fprintf(o, "Assign %s\n", tok_name(s->as.assign.op));
            indent(o, d + 1); fprintf(o, "target:\n"); dump_expr(o, s->as.assign.target, d + 2);
            indent(o, d + 1); fprintf(o, "value:\n");  dump_expr(o, s->as.assign.value, d + 2);
            break;
        case ST_IF:
            fprintf(o, "If (%d веток%s)\n", s->as.iff.nclauses, s->as.iff.has_else ? " + else" : "");
            for (int i = 0; i < s->as.iff.nclauses; i++) {
                indent(o, d + 1); fprintf(o, "cond %d:\n", i);
                dump_expr(o, s->as.iff.clauses[i].cond, d + 2);
                indent(o, d + 1); fprintf(o, "body %d:\n", i);
                dump_block(o, &s->as.iff.clauses[i].body, d + 2);
            }
            if (s->as.iff.has_else) {
                indent(o, d + 1); fprintf(o, "else:\n");
                dump_block(o, &s->as.iff.else_b, d + 2);
            }
            break;
        case ST_LOCK:
            fprintf(o, "Lock %s\n", s->as.loopl.var);
            dump_expr(o, s->as.loopl.coll, d + 1);
            dump_block(o, &s->as.loopl.body, d + 1);
            break;
        case ST_WHILE:
            fprintf(o, "While\n");
            indent(o, d + 1); fprintf(o, "cond:\n"); dump_expr(o, s->as.whilel.cond, d + 2);
            indent(o, d + 1); fprintf(o, "body:\n"); dump_block(o, &s->as.whilel.body, d + 2);
            break;
        case ST_REPEAT:
            fprintf(o, "Repeat\n");
            indent(o, d + 1); fprintf(o, "count:\n"); dump_expr(o, s->as.repeatl.count, d + 2);
            indent(o, d + 1); fprintf(o, "body:\n");  dump_block(o, &s->as.repeatl.body, d + 2);
            break;
        case ST_LOOP:
            fprintf(o, "Loop %s in\n", s->as.loopl.var);
            indent(o, d + 1); fprintf(o, "coll:\n"); dump_expr(o, s->as.loopl.coll, d + 2);
            indent(o, d + 1); fprintf(o, "body:\n"); dump_block(o, &s->as.loopl.body, d + 2);
            break;
        case ST_FOR:
            fprintf(o, "For %s in range\n", s->as.forr.var);
            indent(o, d + 1); fprintf(o, "from:\n"); dump_expr(o, s->as.forr.from, d + 2);
            indent(o, d + 1); fprintf(o, "to:\n");   dump_expr(o, s->as.forr.to, d + 2);
            indent(o, d + 1); fprintf(o, "body:\n"); dump_block(o, &s->as.forr.body, d + 2);
            break;
        case ST_FUNC:
            if (s->as.func.worker) fputs("Worker ", o);
            fprintf(o, "%sFunc %s(", s->as.func.linkage == WIND_FUNC_EXTERN ? "Extern " :
                                    s->as.func.linkage == WIND_FUNC_EXPORT ? "Export " : "",
                    s->as.func.name);
            for (int i = 0; i < s->as.func.nparams; i++) {
                if (i) fputs(", ", o);
                dump_type(o, s->as.func.params[i].type);
                fprintf(o, " %s", s->as.func.params[i].name);
            }
            fputs(") -> ", o);
            dump_type(o, s->as.func.ret);
            fputc('\n', o);
            if (s->as.func.linkage != WIND_FUNC_EXTERN) dump_block(o, &s->as.func.body, d + 1);
            break;
        case ST_RETURN:
            fprintf(o, "Return\n");
            if (s->as.ret.value) dump_expr(o, s->as.ret.value, d + 1);
            break;
        case ST_BREAK:    fprintf(o, "Break\n"); break;
        case ST_CONTINUE: fprintf(o, "Continue\n"); break;
        case ST_TRY:
            fprintf(o, "Try (catch %s)\n", s->as.tryc.catch_var ? s->as.tryc.catch_var : "");
            indent(o, d + 1); fprintf(o, "body:\n");  dump_block(o, &s->as.tryc.body, d + 2);
            indent(o, d + 1); fprintf(o, "catch:\n"); dump_block(o, &s->as.tryc.catch_b, d + 2);
            break;
        case ST_THROW:
            fprintf(o, "Throw\n"); dump_expr(o, s->as.throwc.value, d + 1); break;
        case ST_DEFER:
            fprintf(o, "%s\n", s->as.defer.function_scope ? "DeferFunc" : "Defer");
            dump_block(o, &s->as.defer.body, d + 1);
            break;
        case ST_HTTP_SERVE:
            fprintf(o, "HttpServe (%d routes)\n", s->as.serve.nroutes);
            indent(o, d + 1); fprintf(o, "port:\n"); dump_expr(o, s->as.serve.port, d + 2);
            for (int i = 0; i < s->as.serve.nroutes; i++) {
                indent(o, d + 1); fprintf(o, "route %d path:\n", i);
                dump_expr(o, s->as.serve.routes[i].path, d + 2);
                indent(o, d + 1); fprintf(o, "route %d handler:\n", i);
                dump_expr(o, s->as.serve.routes[i].handler, d + 2);
            }
            break;
        case ST_EXPR:
            fprintf(o, "ExprStmt\n"); dump_expr(o, s->as.expr.expr, d + 1); break;
    }
}

static void dump_block(FILE *o, const Block *b, int d) {
    for (int i = 0; i < b->n; i++) dump_stmt(o, b->items[i], d);
}

void ast_dump_program(const Program *p, FILE *out) {
    for (int i = 0; i < p->nstructures; i++) {
        const WindStruct *s = &p->structures[i];
        fprintf(out, "%s%s %s", s->abstract ? "Abstract " : "", s->kind == WIND_NOMINAL_CLASS ? "Class" :
                s->kind == WIND_NOMINAL_INTERFACE ? "Interface" : "Struct", s->name);
        for (int j = 0; j < s->nparents; j++) fprintf(out, "%s%s", j ? ", " : " : ", s->parents[j].spelling);
        fputc('\n', out);
        for (int j = 0; j < s->nfields; j++) {
            fprintf(out, "  Field %s : ", s->fields[j].name);
            dump_type(out, s->fields[j].type);
            fputc('\n', out);
        }
    }
    fprintf(out, "Program [%d top-level]:\n", p->body.n);
    if (p->target.mode != WIND_TARGET_UNSPECIFIED)
        fprintf(out, "  Target %s\n", p->target.mode == WIND_TARGET_HOSTED ? "hosted" : "freestanding");
    for (int i = 0; i < p->nimports; i++) {
        const Import *im = &p->imports[i];
        if (im->names == NULL) {
            fprintf(out, "  Use %s\n", im->module);
        } else {
            fprintf(out, "  Take from %s:", im->module);
            for (int j = 0; j < im->nnames; j++) fprintf(out, " %s", im->names[j]);
            fprintf(out, "\n");
        }
    }
    dump_block(out, &p->body, 1);
}
