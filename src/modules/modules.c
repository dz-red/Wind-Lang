// SPDX-License-Identifier: GPL-3.0-only

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <limits.h>
#include <errno.h>

#include "modules/modules.h"
#include "lexer/lexer.h"
#include "parser/astparse.h"
#include "sema/hostedcheck.h"
#include "sema/targetcheck.h"
#include "wind_path.h"
#include "wndpkg/package.h"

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
    if (!a || a->native_member || (!a->member && !dot)) return 0;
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
    unsigned *imports;
    int next_import;
    unsigned parent;
    unsigned package_scope;
    unsigned lookup_scope;
    char *package_root;
    const WpkPackage *package;
} HostedModule;

typedef struct {
    HostedModule *modules;
    unsigned count;
    size_t capacity;
    unsigned *by_name;
    size_t name_capacity;
    unsigned *order, norder;
    size_t order_capacity;
    WindDiagnostics *diags;
    const char *dir;
    WindTargetMode target;
    WpkSelection packages;
    int packages_read;
    const char *validation_root;
    int validating_plan;
    unsigned package_ids[WPK_MAX_PACKAGES];
    WpkReader *reader;
} HostedModules;

static int hosted_import_error(HostedModules *m, const HostedModule *owner, const Import *im,
                               const char *message) {
    wind_diag_emit(m->diags, &(WindDiagnostic){
        .code = WD_MODULE, .source = owner->source, .primary = im->range, .message = message
    });
    return 0;
}

static void *module_grow(void *ptr, size_t *capacity, size_t need, size_t element) {
    if (need <= *capacity) return ptr;
    size_t limit = SIZE_MAX / element;
    if (need > limit) { fputs("module table too large\n", stderr); exit(1); }
    size_t next = *capacity ? *capacity : 8;
    if (next > limit) next = limit;
    while (next < need) next = next > limit / 2 ? limit : next * 2;
    void *grown = realloc(ptr, next * element);
    if (!grown) { perror("grow module table"); exit(1); }
    *capacity = next;
    return grown;
}

static unsigned hosted_append(HostedModules *m, HostedModule module) {
    m->modules = module_grow(m->modules, &m->capacity, (size_t)m->count + 1, sizeof *m->modules);
    unsigned id = m->count++;
    m->modules[id] = module;
    return id;
}

static size_t module_bucket(const HostedModules *m, const char *name, unsigned scope) {
    uint64_t hash = UINT64_C(14695981039346656037) ^ scope;
    for (const unsigned char *c = (const unsigned char *)name; *c; ++c)
        hash = (hash ^ *c) * UINT64_C(1099511628211);
    size_t mask = m->name_capacity - 1;
    size_t i = (size_t)(hash ^ (hash >> 32)) & mask;
    while (m->by_name[i]) {
        const HostedModule *module = &m->modules[m->by_name[i]];
        if (module->lookup_scope == scope && !strcmp(module->name, name)) break;
        i = (i + 1) & mask;
    }
    return i;
}

static void index_module(HostedModules *m, unsigned id) {
    if (id > m->name_capacity / 2) {
        if (m->name_capacity > SIZE_MAX / 2 / sizeof *m->by_name) {
            fputs("module name index too large\n", stderr);
            exit(1);
        }
        size_t capacity = m->name_capacity ? m->name_capacity * 2 : 16;
        unsigned *index = calloc(capacity, sizeof *index);
        if (!index) { perror("allocate module name index"); exit(1); }
        free(m->by_name);
        m->by_name = index;
        m->name_capacity = capacity;
        for (unsigned i = 1; i < id; i++)
            if (!m->modules[i].package)
                m->by_name[module_bucket(m, m->modules[i].name, m->modules[i].lookup_scope)] = i;
    }
    if (!m->modules[id].package)
        m->by_name[module_bucket(m, m->modules[id].name, m->modules[id].lookup_scope)] = id;
}

static WpkStatus package_import(HostedModules *m, unsigned scope, const char *name, char root[WPK_PATH],
                                char path[WPK_PATH], FILE **input, const WpkPackage **found,
                                unsigned *next, WpkError *error) {
    if (!m->packages_read) {
        WpkEnvironment env;
        WpkStatus status = wpk_environment(&env, *m->dir ? m->dir : ".", WPK_DEFAULT, NULL, error);
        if (status == WPK_OK) status = wpk_read_environment(&m->packages, &env, m->reader, error);
        if (status == WPK_ERROR) return status;
        m->packages_read = 1;
    }
    const WpkPackage *package = wpk_selection_find(&m->packages, name);
    const WpkPackage *owner = m->modules[scope].package;
    if (!package || (owner && !wpk_has_requirement(owner->deps, owner->ndeps, name)) ||
        (!owner && !m->validating_plan && !wpk_has_requirement(m->packages.roots, m->packages.nroots, name)))
        return WPK_MISSING;
    if (*package->wind && !wpk_requirement_matches(package->wind, WIND_VERSION, NULL)) {
        snprintf(error->text, sizeof error->text, "Selected package '%s' requires Wind %s", name, package->wind);
        return WPK_ERROR;
    }
    if (*package->binding && !m->validating_plan && m->target != WIND_TARGET_HOSTED) {
        snprintf(error->text, sizeof error->text, "Package '%s' requires the Hosted target", name);
        return WPK_ERROR;
    }
    if (package->nartifacts && !wpk_native_artifact(package)) {
        snprintf(error->text, sizeof error->text,
                 "Package '%s' has no compatible native archive; run wndpkg install for this target", name);
        return WPK_ERROR;
    }
    *found = package;
    unsigned loaded = m->package_ids[package - m->packages.items];
    if (loaded) {
        *next = loaded;
        return WPK_OK;
    }
    if (wpk_package_root(&m->packages, package, root, error) != WPK_OK) return WPK_ERROR;
    WpkStatus status = *package->entry ? wpk_source_open(root, package->entry, path, input, error) :
                                       wpk_binding_open(root, package->binding, path, input, error);
    if (status == WPK_MISSING) {
        snprintf(error->text, sizeof error->text, "Selected package '%s' has no entry file; run wndpkg install with the original snapshot", name);
        return WPK_ERROR;
    }
    return status;
}

static int pure_source(const Program *program, const WindSource *source, WindDiagnostics *diags) {
    if (!program->nc_imports && !program->nlinks) return 1;
    wind_diag_emit(diags, &(WindDiagnostic){.code = WD_MODULE, .source = source,
        .message = "Local Pure Wind packages cannot declare C imports or link libraries"});
    return 0;
}

static int packaged_c_imports(HostedModules *m, unsigned id) {
    HostedModule *module = &m->modules[id], *scope = &m->modules[module->package_scope];
    const WpkPackage *package = scope->package;
    Program *program = module->program;
    if (!package || !*package->binding) return pure_source(program, module->source, m->diags);
    if (program->nlinks) {
        wind_diag_emit(m->diags, &(WindDiagnostic){.code = WD_MODULE, .source = module->source,
            .message = "Packaged Wind code must declare native libraries through its binding"});
        return 0;
    }
    const char *leaf = strrchr(package->binding, '/');
    leaf = leaf ? leaf + 1 : package->binding;
    size_t stem = strlen(leaf) - (sizeof ".windbind" - 1);
    for (int i = 0; i < program->nc_imports; ++i) {
        const CImport *import = &program->c_imports[i];
        if (!strcmp(import->name, package->name) ||
            (strlen(import->name) == stem && !strncmp(import->name, leaf, stem))) continue;
        wind_diag_emit(m->diags, &(WindDiagnostic){.code = WD_MODULE, .source = import->source,
            .primary = import->range, .message = "Packaged C import must name its own binding; use package dependencies explicitly"});
        return 0;
    }
    for (int i = 0; i < program->nc_imports; ++i) free(program->c_imports[i].name);
    program->nc_imports = 0;
    if (scope != module) return 1;

    const WindSource *source = module->source;
    if (*package->entry) {
        char path[WPK_PATH];
        WpkError error;
        FILE *stream;
        WpkStatus status = wpk_binding_open(scope->package_root, package->binding, path, &stream, &error);
        if (status != WPK_OK) {
            wind_diag_emit(m->diags, &(WindDiagnostic){.code = WD_MODULE, .source = source,
                .message = status == WPK_MISSING ? "Installed package binding is missing" : error.text});
            return 0;
        }
        source = wind_source_read(m->diags, path, stream);
        fclose(stream);
        if (!source) return 0;
    }
    if (!ast_add_c_import(program, package->name, source, (WindRange){0})) return 0;
    CImport *import = &program->c_imports[0];
    import->package_module = id;
    import->package_local_name = malloc(stem + 1);
    if (!import->package_local_name) { perror("allocate binding name"); exit(1); }
    memcpy(import->package_local_name, leaf, stem);
    import->package_local_name[stem] = '\0';
    import->binding = wind_c_parse_binding(import->name, source, m->diags);
    if (!import->binding) return 0;
    const WpkArtifact *artifact = wpk_native_artifact(package);
    if (!artifact) return 1;
    char archive[WPK_PATH], header[WPK_PATH];
    FILE *stream;
    WpkError error;
    WpkStatus status = wpk_artifact_open(scope->package_root, artifact, archive, &stream, &error);
    if (status == WPK_OK) {
        fclose(stream);
        status = wpk_native_header_open(scope->package_root, import->binding->header, header, &stream, &error);
        if (status == WPK_OK) fclose(stream);
    }
    if (status != WPK_OK || strpbrk(header, "\"\\\n\r")) {
        wind_diag_emit(m->diags, &(WindDiagnostic){.code = WD_MODULE, .source = source,
            .message = status == WPK_ERROR ? error.text : "Missing archive or unsafe header for native package"});
        return 0;
    }
    wind_c_package_files(import->binding, header, archive);
    return 1;
}

/* DFS with stable numeric IDs, preserving the previous postorder and cycle handling. */
static int hosted_discover(HostedModules *m) {
    unsigned id = 0;
    for (;;) {
        HostedModule *owner = &m->modules[id];
        if (owner->next_import == owner->program->nimports) {
            if (!id) return 1;
            m->order = module_grow(m->order, &m->order_capacity, (size_t)m->norder + 1, sizeof *m->order);
            m->order[m->norder++] = id;
            id = owner->parent;
            continue;
        }
        if (!owner->imports) {
            owner->imports = calloc((size_t)owner->program->nimports, sizeof *owner->imports);
            if (!owner->imports) { perror("allocate module imports"); exit(1); }
        }
        int i = owner->next_import++;
        const Import *im = &owner->program->imports[i];
        unsigned scope = owner->package_scope;
        char path[WPK_PATH], root[WPK_PATH] = "", error[WPK_PATH + 128];
        char member[PATH_MAX_W];
        const char *private_root = m->validation_root ? m->validation_root : m->modules[scope].package_root;
        WpkError pkg_error;
        if (private_root) {
            int written = snprintf(member, sizeof member, "%s.wnd", im->module);
            if (written < 0 || written >= (int)sizeof member)
                return hosted_import_error(m, owner, im, "module path is too long");
            written = snprintf(path, sizeof path, "%s/%s", private_root, member);
            if (written < 0 || written >= (int)sizeof path)
                return hosted_import_error(m, owner, im, "module path is too long");
        } else {
            int written = snprintf(path, PATH_MAX_W, "%s%s.wnd", m->dir, im->module);
            if (written < 0 || written >= PATH_MAX_W)
                return hosted_import_error(m, owner, im, "module path is too long");
        }
        unsigned next = scope;
        if (strcmp(path, m->modules[scope].source->path)) {
            next = m->name_capacity ? m->by_name[module_bucket(m, im->module, scope)] : 0;
            if (!next) next = m->count;
        }
        owner->imports[i] = next;
        if (next < m->count) continue;
        FILE *input = NULL;
        const WpkPackage *package = NULL;
        if (private_root) {
            WpkStatus status = wpk_source_open(private_root, member, path, &input, &pkg_error);
            if (status == WPK_ERROR) return hosted_import_error(m, owner, im, pkg_error.text);
            if (status == WPK_MISSING && scope &&
                package_import(m, scope, im->module, root, path, &input, &package, &next, &pkg_error) == WPK_ERROR)
                return hosted_import_error(m, owner, im, pkg_error.text);
        } else {
            if (!m->validating_plan) input = wind_fopen(path, "rb");
            if (!input && (m->validating_plan || (errno == ENOENT && wpk_path_absent(path))) &&
                package_import(m, 0, im->module, root, path, &input, &package, &next, &pkg_error) == WPK_ERROR)
                return hosted_import_error(m, owner, im, pkg_error.text);
        }
        owner->imports[i] = next;
        if (next < m->count) continue;
        if (m->count == 64) {
            if (input) fclose(input);
            return hosted_import_error(m, owner, im, "too many Hosted modules");
        }
        WindSource *src = input ? wind_source_read(m->diags, path, input) : NULL;
        if (input) fclose(input);
        if (!src) {
            snprintf(error, sizeof error, "cannot read module '%.64s' (looked for %s)", im->module, path);
            return hosted_import_error(m, owner, im, error);
        }
        Program *sub = calloc(1, sizeof *sub);
        if (!sub) { perror("calloc"); exit(1); }
        char *package_root = NULL;
        if (*root) {
            package_root = malloc(strlen(root) + 1);
            if (!package_root) { perror("allocate package root"); exit(1); }
            strcpy(package_root, root);
        }
        id = hosted_append(m, (HostedModule){.name = im->module, .source = src, .program = sub, .parent = id,
            .lookup_scope = scope, .package_scope = package_root ? next : scope, .package_root = package_root,
            .package = package});
        if (package) m->package_ids[package - m->packages.items] = id;
        index_module(m, id);
        if (!package || *package->entry) {
            int ntok;
            Token *tokens = wind_lex(src->text, &ntok);
            int ok = wind_parse(tokens, ntok, sub, m->diags, src, m->target);
            wind_tokens_free(tokens, ntok);
            if (!ok) return 0;
        }
        if ((private_root || package_root) && !packaged_c_imports(m, id)) return 0;
        if (sub->target.mode != WIND_TARGET_UNSPECIFIED) {
            wind_diag_emit(m->diags, &(WindDiagnostic){
                .code = WD_TARGET_MODE, .source = src, .primary = sub->target.range,
                .message = "imported modules cannot declare a target"
            });
            return 0;
        }
        if (!m->validation_root && !m->validating_plan && (m->target == WIND_TARGET_FREESTANDING ?
            !wind_check_freestanding_unit(sub, src, m->diags, 1) :
            !wind_check_hosted_imported_unit(sub, m->diags))) return 0;
    }
}

static int add_module_alias(Program *entry, unsigned owner, unsigned target, const char *name,
                            const char *member, int native_member) {
    const ModuleAlias *previous = wind_module_alias(entry, owner, name, strlen(name));
    if (previous)
        return previous->target == target && previous->native_member == native_member &&
               (!!previous->member == !!member) && (!member || !strcmp(previous->member, member));
    int index = entry->naliases;
    ModuleAlias *items = realloc(entry->aliases, (size_t)(index + 1) * sizeof *items);
    char *copy = malloc(strlen(name) + 1);
    char *member_copy = member ? malloc(strlen(member) + 1) : NULL;
    if (!items || !copy || (member && !member_copy)) { perror("allocate module alias"); exit(1); }
    entry->aliases = items;
    if (member) strcpy(member_copy, member);
    entry->aliases[entry->naliases++] = (ModuleAlias){strcpy(copy, name), member_copy, owner, target, native_member};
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
        Program *scope = m->modules[owner->package_scope].program;
        for (int i = 0; i < scope->nc_imports; ++i)
            if (scope->c_imports[i].package_module) {
                scope->c_imports[i].hosted_visible |= caller;
                scope->c_imports[i].package_visible |= caller;
            }
        for (int i = 0; i < owner->program->nimports; i++) {
            const Import *im = &owner->program->imports[i];
            unsigned target = owner->imports[i];
            Program *dep = m->modules[target].program;
            int native_alias = 0;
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
                if (dep->nc_imports && dep->c_imports[0].package_module) {
                    unsigned before = m->diags->count;
                    const WindCFunction *function = wind_c_resolve(dep->c_imports[0].binding, im->names[j],
                                                                  m->diags, owner->source, im->range);
                    if (function) {
                        const char *name = im->alias ? im->alias : im->names[j];
                        if (!add_module_alias(entry, id, target, name, im->names[j], 1))
                            return hosted_import_error(m, owner, im, "conflicting module alias");
                        native_alias = im->alias != NULL;
                        continue;
                    }
                    if (m->diags->count != before) return 0;
                }
                char error[256];
                snprintf(error, sizeof error, "module '%.80s' has no function '%.120s'", im->module, im->names[j]);
                return hosted_import_error(m, owner, im, error);
            }
            if (im->alias) {
                const char *member = im->nnames ? im->names[0] : NULL;
                if (!native_alias && !add_module_alias(entry, id, target, im->alias, member, 0))
                    return hosted_import_error(m, owner, im, "conflicting module alias");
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
            CImport *im = &sub->c_imports[i];
            if (im->package_module && prog->nc_imports < WIND_MAX_C_IMPORTS) {
                prog->c_imports[prog->nc_imports++] = *im;
                *im = (CImport){0};
                continue;
            }
            if (im->package_module || !ast_add_c_import(prog, im->name, im->source, im->range)) {
                wind_diag_emit(m->diags, &(WindDiagnostic){
                    .code = WD_MODULE, .source = im->source, .primary = im->range,
                    .message = "too many C imports across Hosted modules"
                });
                return 0;
            }
            for (int j = 0; j < prog->nc_imports; j++)
                if (!prog->c_imports[j].package_module && !strcmp(prog->c_imports[j].name, im->name))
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

static void hosted_free(HostedModules *modules) {
    for (unsigned i = 0; i < modules->count; i++) {
        free(modules->modules[i].imports);
        free(modules->modules[i].package_root);
        if (i) {
            ast_free_program(modules->modules[i].program);
            free(modules->modules[i].program);
        }
    }
    free(modules->order);
    free(modules->by_name);
    wpk_selection_free(&modules->packages);
    free(modules->modules);
}

int wind_load_modules(Program *prog, const WindSource *source, WindDiagnostics *diags,
                      WindTargetMode target, WpkReader *reader) {
    char dir[PATH_MAX_W];
    dir_of(source->path, dir, sizeof dir);
    HostedModules modules = {.diags = diags, .dir = dir, .target = target, .reader = reader};
    hosted_append(&modules, (HostedModule){.source = source, .program = prog});
    int ok = hosted_discover(&modules) && hosted_bind_imports(&modules) && hosted_merge(&modules) &&
        bind_globals(&modules);
    hosted_free(&modules);
    return ok;
}

static int parse_pure(FILE *input, const char *path, Program *program, WindDiagnostics *diags) {
    WindSource *source = wind_source_read(diags, path, input);
    if (!source) return 0;
    int count;
    Token *tokens = wind_lex(source->text, &count);
    /* Режим разбора также принимает синтаксис указателей Freestanding. */
    int ok = wind_parse(tokens, count, program, diags, source, WIND_TARGET_FREESTANDING);
    wind_tokens_free(tokens, count);
    return ok && pure_source(program, source, diags);
}

static int validate_source(const char *path, FILE *input, void *context) {
    (void)context;
    WindDiagnostics diags = {0};
    Program program = {0};
    int ok = parse_pure(input, path, &program, &diags);
    ast_free_program(&program);
    wind_diag_free(&diags);
    return ok;
}

int wind_validate_package(const char *root, const char *entry, int check_imports) {
    WpkError error;
    char path[WPK_PATH];
    FILE *input;
    WpkStatus status = wpk_source_open(root, entry, path, &input, &error);
    if (status != WPK_OK) {
        fprintf(stderr, "wind: %s\n", status == WPK_MISSING ? "Package entry does not exist" : error.text);
        return 1;
    }
    Program program = {0};
    WindDiagnostics diags = {0};
    int ok = parse_pure(input, path, &program, &diags);
    fclose(input);
    if (ok && program.target.mode != WIND_TARGET_UNSPECIFIED) {
        wind_diag_emit(&diags, &(WindDiagnostic){.code = WD_TARGET_MODE, .source = diags.sources,
            .primary = program.target.range, .message = "imported modules cannot declare a target"});
        ok = 0;
    }
    if (ok && check_imports) {
        HostedModules modules = {.diags = &diags, .target = WIND_TARGET_FREESTANDING, .validation_root = root};
        hosted_append(&modules, (HostedModule){.source = diags.sources, .program = &program});
        ok = hosted_discover(&modules);
        hosted_free(&modules);
    }
    ast_free_program(&program);
    wind_diag_free(&diags);
    if (ok && wpk_visit_sources(root, validate_source, NULL, &error) != WPK_OK) {
        fprintf(stderr, "wind: %s\n", error.text);
        ok = 0;
    }
    return !ok;
}

int wind_binding_requirements(const char *root, const char *entry) {
    char path[WPK_PATH];
    WpkError error;
    FILE *stream;
    WpkStatus status = wpk_binding_open(root, entry, path, &stream, &error);
    if (status != WPK_OK) {
        fprintf(stderr, "wind: %s\n", status == WPK_MISSING ? "Package binding is missing" : error.text);
        return 1;
    }
    WindDiagnostics diags = {0};
    WindSource *source = wind_source_read(&diags, path, stream);
    fclose(stream);
    const WindCModule *binding = source ? wind_c_parse_binding("package", source, &diags) : NULL;
    int ok = binding && printf("%s\n%s\n", binding->header, binding->library) > 0;
    wind_c_free(binding);
    wind_diag_free(&diags);
    return !ok;
}

int wind_validate_plan(const char *store, const char *lock) {
    WpkEnvironment env = {0};
    if (strlen(store) >= sizeof env.store || strlen(lock) >= sizeof env.lock) return 1;
    strcpy(env.store, store);
    strcpy(env.lock, lock);
    WpkSelection selection = {0};
    WpkError error;
    WpkStatus status = wpk_selection_load(&selection, &env, &error);
    if (status != WPK_OK) {
        fprintf(stderr, "wind: %s\n", status == WPK_MISSING ? "Staged lock does not exist" : error.text);
        return 1;
    }
    const WindSource source = {.path = env.lock, .text = ""};
    int ok = 1;
    /* Общий lock может содержать больше пакетов, чем импортирует одна программа. */
    for (size_t i = 0; i < selection.count && ok; ++i) {
        WindDiagnostics diags = {0};
        HostedModules modules = {.diags = &diags, .dir = "", .target = WIND_TARGET_FREESTANDING,
                                 .packages = selection, .packages_read = 1, .validating_plan = 1};
        char *name = selection.items[i].name;
        Program program = {.nimports = 1, .imports = {{.module = name, .alias = name}}};
        hosted_append(&modules, (HostedModule){.source = &source, .program = &program});
        ok = hosted_discover(&modules) && hosted_bind_imports(&modules);
        modules.packages = (WpkSelection){0};
        hosted_free(&modules);
        program.nimports = 0;
        ast_free_program(&program);
        wind_diag_free(&diags);
    }
    wpk_selection_free(&selection);
    return !ok;
}
