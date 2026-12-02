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

static char *loaded[MAX_LOADED];
static int   nloaded = 0;

static int already_loaded(const char *name) {
    for (int i = 0; i < nloaded; i++)
        if (strcmp(loaded[i], name) == 0) return 1;
    return 0;
}

static void mark_loaded(const char *name) {
    if (nloaded >= MAX_LOADED) return;
    size_t n = strlen(name) + 1;
    char *copy = (char *)malloc(n);
    if (!copy) return;
    memcpy(copy, name, n);
    loaded[nloaded++] = copy;
}

static void forget_all(void) {
    for (int i = 0; i < nloaded; i++) free(loaded[i]);
    nloaded = 0;
}

static void dir_of(const char *path, char *out, size_t cap) {
    snprintf(out, cap, "%s", path);
    char *slash = strrchr(out, '/');
    char *back  = strrchr(out, '\\');
    if (back && (!slash || back > slash)) slash = back;
    if (slash) slash[1] = '\0';
    else       out[0]   = '\0';
}

static Stmt *find_func(const Program *p, const char *name) {
    for (int i = 0; i < p->body.n; i++) {
        Stmt *s = p->body.items[i];
        if (s && s->kind == ST_FUNC && strcmp(s->as.func.name, name) == 0)
            return s;
    }
    return NULL;
}

static int name_listed(char **list, int n, const char *name) {
    for (int i = 0; i < n; i++)
        if (strcmp(list[i], name) == 0) return 1;
    return 0;
}

static int load_one(Program *prog, const char *dir, const Import *import,
                    const WindSource *from, WindDiagnostics *diags, WindTargetMode target);

static int load_imports_of(Program *prog, const Program *src,
                           const char *dir, const WindSource *from, WindDiagnostics *diags,
                           WindTargetMode target) {
    for (int i = 0; i < src->nimports; i++) {
        if (!load_one(prog, dir, &src->imports[i], from, diags, target))
            return 0;
    }
    return 1;
}

static int load_one(Program *prog, const char *dir, const Import *import,
                    const WindSource *from, WindDiagnostics *diags, WindTargetMode target) {
    const char *module = import->module;
    if (already_loaded(module)) return 1;
    mark_loaded(module);

    char path[PATH_MAX_W];
    snprintf(path, sizeof path, "%s%s.wnd", dir, module);

    char error[PATH_MAX_W + 128];
    WindSource *src = wind_source_open(diags, path);
    if (!src) {
        snprintf(error, sizeof error, "cannot read module '%.64s' (looked for %s)", module, path);
        goto report;
    }

    int ntok = 0;
    Token *toks = wind_lex(src->text, &ntok);

    Program sub;
    int ok = wind_parse(toks, ntok, &sub, diags, src, target);
    wind_tokens_free(toks, ntok);
    if (ok && sub.target.mode != WIND_TARGET_UNSPECIFIED) {
        wind_diag_emit(diags, &(WindDiagnostic){
            .code = WD_TARGET_MODE, .source = src, .primary = sub.target.range,
            .message = "imported modules cannot declare a target"
        });
        ok = 0;
    }
    if (ok && target == WIND_TARGET_FREESTANDING)
        ok = wind_check_freestanding_unit(&sub, src, diags, 1);
    if (!ok || !load_imports_of(prog, &sub, dir, src, diags, target)) {
        ast_free_program(&sub);
        return 0;
    }

    for (int i = 0; i < sub.nc_imports; i++) {
        const CImport *im = &sub.c_imports[i];
        if (ast_add_c_import(prog, im->name, im->source, im->range)) continue;
        snprintf(error, sizeof error, "too many C imports in module '%s'", module);
        ast_free_program(&sub);
        goto report;
    }

    char *fnames[128];
    int   nfn   = 0;

    for (int i = 0; i < sub.body.n; i++) {
        Stmt *s = sub.body.items[i];
        if (!s) continue;

        if (s->kind != ST_FUNC) continue;

        if (find_func(prog, s->as.func.name)) {
            snprintf(error, sizeof error,
                     "name conflict: '%s' from module '%s' is already defined",
                     s->as.func.name, module);
            ast_free_program(&sub);
            goto report;
        }

        if (nfn < 128) fnames[nfn++] = s->as.func.name;
        block_push(&prog->body, s);
        sub.body.items[i] = NULL;
    }

    for (int i = 0; i < sub.nlinks && prog->nlinks < WIND_MAX_LINKS; i++) {
        prog->links[prog->nlinks++] = sub.links[i];
        sub.links[i] = NULL;
    }
    ast_free_program(&sub);

    for (int i = 0; i < prog->nimports; i++) {
        Import *im = &prog->imports[i];
        if (im->names == NULL) continue;
        if (strcmp(im->module, module) != 0) continue;
        for (int j = 0; j < im->nnames; j++) {
            if (!name_listed(fnames, nfn, im->names[j])) {
                snprintf(error, sizeof error,
                         "module '%s' has no function '%s'", module, im->names[j]);
                goto report;
            }
        }
    }

    return 1;

report:
    wind_diag_emit(diags, &(WindDiagnostic){
        .code = WD_MODULE, .source = from, .primary = import->range, .message = error
    });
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
        int ok = wind_parse(tokens, ntok, sub, m->diags, src, WIND_TARGET_HOSTED);
        wind_tokens_free(tokens, ntok);
        if (!ok) return 0;
        if (sub->target.mode != WIND_TARGET_UNSPECIFIED) {
            wind_diag_emit(m->diags, &(WindDiagnostic){
                .code = WD_TARGET_MODE, .source = src, .primary = sub->target.range,
                .message = "imported modules cannot declare a target"
            });
            return 0;
        }
        if (!wind_check_hosted_imported_unit(sub, m->diags)) return 0;
        if (!hosted_discover(m, next)) return 0;
        m->order[m->norder++] = next;
    }
    return 1;
}

static int hosted_bind_imports(HostedModules *m) {
    for (unsigned id = 0; id < m->count; id++) {
        HostedModule *owner = &m->modules[id];
        for (int i = 0; i < owner->program->body.n; i++) {
            Stmt *s = owner->program->body.items[i];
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
            Program *dep = m->modules[owner->imports[i]].program;
            for (int j = 0; j < im->nnames; j++) {
                if (find_func(dep, im->names[j])) continue;
                char error[256];
                snprintf(error, sizeof error, "module '%.80s' has no function '%.120s'", im->module, im->names[j]);
                return hosted_import_error(m, owner, im, error);
            }
            for (int j = 0; j < dep->body.n; j++) {
                Stmt *s = dep->body.items[j];
                if (s->kind == ST_FUNC && (!im->names || name_listed(im->names, im->nnames, s->as.func.name)))
                    s->as.func.hosted_visible |= caller;
            }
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
            if (s->kind != ST_FUNC) continue;
            block_push(&prog->body, s);
            sub->body.items[i] = NULL;
        }
    }
    return 1;
}

int wind_load_modules(Program *prog, const WindSource *source, WindDiagnostics *diags,
                      WindTargetMode target) {
    char dir[PATH_MAX_W];
    dir_of(source->path, dir, sizeof dir);

    if (target != WIND_TARGET_FREESTANDING) {
        HostedModules modules = {.modules = {{.source = source, .program = prog}},
                                 .count = 1, .diags = diags, .dir = dir};
        int ok = hosted_discover(&modules, 0) && hosted_bind_imports(&modules) && hosted_merge(&modules);
        for (unsigned i = 1; i < modules.count; i++) {
            ast_free_program(modules.modules[i].program);
            free(modules.modules[i].program);
        }
        return ok;
    }

    forget_all();

    int ok = load_imports_of(prog, prog, dir, source, diags, target);

    forget_all();
    return ok;
}
