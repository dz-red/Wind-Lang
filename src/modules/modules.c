// SPDX-License-Identifier: GPL-3.0-only

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "modules/modules.h"
#include "lexer/lexer.h"
#include "parser/astparse.h"
#include "sema/hostedcheck.h"
#include "sema/targetcheck.h"

#define MAX_LOADED 64
#define PATH_MAX_W 1024

const ModuleAlias *wind_module_alias(const Program *p, unsigned owner, const char *name, size_t length) {
    for (int i = 0; p && i < p->naliases; i++) {
        const ModuleAlias *a = &p->aliases[i];
        if (a->owner == owner && strlen(a->name) == length && !strncmp(a->name, name, length)) return a;
    }
    return NULL;
}

int wind_expand_alias(const Program *p, unsigned owner, const char *name, char *out, size_t size, unsigned *target) {
    const char *dot = strchr(name, '.');
    const ModuleAlias *a = wind_module_alias(p, owner, name, dot ? (size_t)(dot - name) : strlen(name));
    if (!a || (!a->member && !dot)) return 0;
    int n = a->member ? snprintf(out, size, "%s%s", a->member, dot ? dot : "") : snprintf(out, size, "%s", dot + 1);
    if (n < 0 || (size_t)n >= size) return -1;
    *target = a->target;
    return 1;
}

static int global(const Stmt *s) { return s->kind == ST_VAR_DECL && s->as.decl.is_global; }

const Stmt *wind_find_global(const Program *p, unsigned owner, const char *name) {
    char path[PATH_MAX_W];
    unsigned module;
    int alias = wind_expand_alias(p, owner, name, path, sizeof path, &module);
    if (alias < 0) return NULL;
    for (int i = 0; i < p->nglobals; i++) {
        const Stmt *s = p->globals[i];
        if (alias ? s->module == module && !strcmp(path, s->as.decl.name) :
            (s->visible & (UINT64_C(1) << owner)) && !strcmp(name, s->as.decl.name)) return s;
    }
    return NULL;
}

static void dir_of(const char *path, char *out, size_t cap) {
    snprintf(out, cap, "%s", path);
    char *slash = strrchr(out, '/');
    char *back  = strrchr(out, '\\');
    if (back && (!slash || back > slash)) slash = back;
    if (slash) slash[1] = '\0';
    else       out[0]   = '\0';
}

static int namespace_member(const char *prefix, const char *name) {
    size_t n = strlen(prefix);
    return !strncmp(name, prefix, n) && (name[n] == '.' || name[n] == '\0');
}

static int selected(Import im, const char *name) {
    if (!im.names) return 1;
    for (int i = 0; i < im.nnames; i++) if (namespace_member(im.names[i], name)) return 1;
    return 0;
}

typedef struct {
    const char *name;
    const WindSource *source;
    Program *program;
    unsigned imports[32];
} HostedModule;

typedef struct {
    HostedModule modules[MAX_LOADED];
    unsigned count;
    unsigned order[MAX_LOADED], norder;
    WindDiagnostics *diags;
    const char *dir;
    WindTargetMode target;
} HostedModules;

static int hosted_import_error(HostedModules *m, const HostedModule *owner, const Import *im,
                               const char *message) {
    wind_diag_emit(m->diags, &(WindDiagnostic){
        .code = WD_MODULE, .source = owner->source, .primary = im->range, .message = message
    });
    return 0;
}

static int hosted_discover(HostedModules *m, unsigned id) {
    HostedModule *owner = &m->modules[id];
    for (int i = 0; i < owner->program->nimports; i++) {
        const Import *im = &owner->program->imports[i];
        char path[PATH_MAX_W], error[PATH_MAX_W + 128];
        int written = snprintf(path, sizeof path, "%s%s.wnd", m->dir, im->module);
        if (written < 0 || written >= (int)sizeof path)
            return hosted_import_error(m, owner, im, "module path is too long");
        unsigned next = 0;
        if (strcmp(path, m->modules[0].source->path)) {
            for (next = 1; next < m->count; next++)
                if (!strcmp(im->module, m->modules[next].name)) break;
        }
        owner->imports[i] = next;
        if (next < m->count) continue;
        if (m->count == MAX_LOADED)
            return hosted_import_error(m, owner, im, "too many Hosted modules");
        WindSource *src = wind_source_open(m->diags, path);
        if (!src) {
            snprintf(error, sizeof error, "cannot read module '%.64s' (looked for %s)", im->module, path);
            return hosted_import_error(m, owner, im, error);
        }
        Program *sub = calloc(1, sizeof *sub);
        if (!sub) { perror("calloc"); exit(1); }
        m->modules[m->count++] = (HostedModule){.name = im->module, .source = src, .program = sub};
        int ntok;
        Token *tokens = wind_lex(src->text, &ntok);
        int ok = wind_parse(tokens, ntok, sub, m->diags, src, m->target);
        wind_tokens_free(tokens, ntok);
        if (!ok) return 0;
        if (sub->target.mode != WIND_TARGET_UNSPECIFIED) {
            wind_diag_emit(m->diags, &(WindDiagnostic){
                .code = WD_TARGET_MODE, .source = src, .primary = sub->target.range,
                .message = "imported modules cannot declare a target"
            });
            return 0;
        }
        if (m->target == WIND_TARGET_FREESTANDING ? !wind_check_freestanding_unit(sub, src, m->diags, 1) :
            !wind_check_hosted_imported_unit(sub, m->diags)) return 0;
        if (!hosted_discover(m, next)) return 0;
        m->order[m->norder++] = next;
    }
    return 1;
}

static int hosted_bind_imports(HostedModules *m) {
    Program *entry = m->modules[0].program;
    for (unsigned id = 0; id < m->count; id++) {
        HostedModule *owner = &m->modules[id];
        entry->module_sources[id] = owner->source;
        for (int i = 0; i < owner->program->nstructures; i++) {
            owner->program->structures[i].module = id;
            owner->program->structures[i].visible = UINT64_C(1) << id;
        }
        for (int i = 0; i < owner->program->body.n; i++) {
            Stmt *s = owner->program->body.items[i];
            s->module = id;
            s->visible = UINT64_C(1) << id;
            if (s->kind != ST_FUNC) continue;
            s->as.func.hosted_module = id;
            s->as.func.hosted_visible = UINT64_C(1) << id;
        }
        for (int i = 0; i < owner->program->nc_imports; i++)
            owner->program->c_imports[i].hosted_visible = UINT64_C(1) << id;
    }
    for (unsigned id = 0; id < m->count; id++) {
        HostedModule *owner = &m->modules[id];
        uint64_t caller = UINT64_C(1) << id;
        for (int i = 0; i < owner->program->nimports; i++) {
            const Import *im = &owner->program->imports[i];
            unsigned target = owner->imports[i];
            Program *dep = m->modules[target].program;
            for (int j = 0; j < im->nnames; j++) {
                int found = 0;
                for (int k = 0; k < dep->body.n; k++) {
                    const Stmt *f = dep->body.items[k];
                    if ((f->kind == ST_FUNC && !f->as.func.member_owner && namespace_member(im->names[j], f->as.func.name)) ||
                        (global(f) && namespace_member(im->names[j], f->as.decl.name))) found = 1;
                }
                for (int k = 0; k < dep->nstructures; k++)
                    if (namespace_member(im->names[j], dep->structures[k].name)) found = 1;
                if (found) continue;
                char error[256];
                snprintf(error, sizeof error, "module '%.80s' has no function '%.120s'", im->module, im->names[j]);
                return hosted_import_error(m, owner, im, error);
            }
            if (im->alias) {
                const char *member = im->nnames ? im->names[0] : NULL;
                int j = 0;
                for (; j < entry->naliases; j++) {
                    const ModuleAlias *alias = &entry->aliases[j];
                    if (alias->owner != id || strcmp(alias->name, im->alias)) continue;
                    if (alias->target != target || (!!alias->member != !!member) ||
                        (member && strcmp(alias->member, member)))
                        return hosted_import_error(m, owner, im, "conflicting module alias");
                    break;
                }
                if (j == entry->naliases) {
                    ModuleAlias *items = realloc(entry->aliases, (size_t)(j + 1) * sizeof *items);
                    char *name = malloc(strlen(im->alias) + 1);
                    char *copy = member ? malloc(strlen(member) + 1) : NULL;
                    if (!items || !name || (member && !copy)) { perror("allocate module alias"); exit(1); }
                    entry->aliases = items;
                    if (copy) strcpy(copy, member);
                    entry->aliases[entry->naliases++] = (ModuleAlias){strcpy(name, im->alias), copy, id, target};
                }
                continue;
            }
            for (int j = 0; j < dep->body.n; j++) {
                Stmt *s = dep->body.items[j];
                if (s->kind == ST_FUNC && selected(*im, s->as.func.name))
                    s->as.func.hosted_visible |= caller;
                if (global(s) && selected(*im, s->as.decl.name)) s->visible |= caller;
            }
            for (int j = 0; j < dep->nstructures; j++)
                if (selected(*im, dep->structures[j].name)) dep->structures[j].visible |= caller;
            if (!im->names)
                for (int j = 0; j < dep->nc_imports; j++) dep->c_imports[j].hosted_visible |= caller;
        }
    }
    return 1;
}

static int hosted_merge(HostedModules *m) {
    Program *prog = m->modules[0].program;
    for (unsigned k = 0; k < m->norder; k++) {
        unsigned id = m->order[k];
        Program *sub = m->modules[id].program;
        if (sub->nstructures) {
            WindStruct *all = realloc(prog->structures, (size_t)(prog->nstructures + sub->nstructures) * sizeof *all);
            if (!all) { perror("allocate nominal types"); exit(1); }
            prog->structures = all;
            memcpy(&all[prog->nstructures], sub->structures, (size_t)sub->nstructures * sizeof *all);
            prog->nstructures += sub->nstructures;
            sub->nstructures = 0;
        }
        for (int i = 0; i < sub->nc_imports; i++) {
            const CImport *im = &sub->c_imports[i];
            if (!ast_add_c_import(prog, im->name, im->source, im->range)) {
                wind_diag_emit(m->diags, &(WindDiagnostic){
                    .code = WD_MODULE, .source = im->source, .primary = im->range,
                    .message = "too many C imports across Hosted modules"
                });
                return 0;
            }
            for (int j = 0; j < prog->nc_imports; j++)
                if (!strcmp(prog->c_imports[j].name, im->name))
                    prog->c_imports[j].hosted_visible |= im->hosted_visible;
        }
        for (int i = 0; i < sub->nlinks; i++) {
            if (prog->nlinks == WIND_MAX_LINKS) {
                wind_diag_emit(m->diags, &(WindDiagnostic){
                    .code = WD_MODULE, .source = m->modules[id].source, .primary = sub->first_link_range,
                    .message = "too many links across Hosted modules"
                });
                return 0;
            }
            prog->links[prog->nlinks++] = sub->links[i];
            sub->links[i] = NULL;
        }
        for (int i = 0; i < sub->body.n; i++) {
            Stmt *s = sub->body.items[i];
            if (s->kind != ST_FUNC && !global(s)) continue;
            block_push(&prog->body, s);
            sub->body.items[i] = NULL;
        }
    }
    return 1;
}

static int bind_globals(HostedModules *m) {
    Program *p = m->modules[0].program;
    size_t count = 0;
    for (int i = 0; i < p->body.n; i++) if (global(p->body.items[i])) count++;
    if (!count) return 1;
    p->globals = malloc(count * sizeof *p->globals);
    if (!p->globals) { perror("allocate globals"); exit(1); }
    for (unsigned k = 0; k <= m->norder; k++) {
        unsigned id = k < m->norder ? m->order[k] : 0;
        for (int i = 0; i < p->body.n; i++) {
            Stmt *s = p->body.items[i];
            if (!global(s) || s->module != id) continue;
            for (int j = 0; j < p->naliases; j++) {
                const ModuleAlias *alias = &p->aliases[j];
                if (!(s->visible & (UINT64_C(1) << alias->owner)) || strcmp(alias->name, s->as.decl.name)) continue;
                wind_diag_emit(m->diags, &(WindDiagnostic){.code = WD_MODULE, .source = s->source,
                    .primary = {s->line, s->col, s->line, s->col + 1}, .message = "global name conflicts with an import alias"});
                return 0;
            }
            for (int j = 0; j < p->nglobals; j++) {
                const Stmt *other = p->globals[j];
                if (!(other->visible & s->visible) || strcmp(other->as.decl.name, s->as.decl.name)) continue;
                char message[192];
                snprintf(message, sizeof message, other->module == s->module ? "global variable '%.120s' is already declared" :
                         "conflicting global declarations for '%.120s'", s->as.decl.name);
                wind_diag_emit(m->diags, &(WindDiagnostic){.code = WD_MODULE, .source = s->source,
                    .primary = {s->line, s->col, s->line, s->col + 1}, .message = message});
                return 0;
            }
            s->symbol = (SymbolId)i + 1;
            p->globals[p->nglobals++] = s;
        }
    }
    return 1;
}

int wind_load_modules(Program *prog, const WindSource *source, WindDiagnostics *diags,
                      WindTargetMode target) {
    char dir[PATH_MAX_W];
    dir_of(source->path, dir, sizeof dir);

    HostedModules modules = {.modules = {{.source = source, .program = prog}},
                             .count = 1, .diags = diags, .dir = dir, .target = target};
    int ok = hosted_discover(&modules, 0) && hosted_bind_imports(&modules) && hosted_merge(&modules) && bind_globals(&modules);
    for (unsigned i = 1; i < modules.count; i++) {
        ast_free_program(modules.modules[i].program);
        free(modules.modules[i].program);
    }
    return ok;
}
