// SPDX-License-Identifier: GPL-3.0-only

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <limits.h>
#include <errno.h>

#include "modules/modules.h"
#include "build/platform.h"
#include "lexer/lexer.h"
#include "parser/astparse.h"
#include "sema/hostedcheck.h"
#include "sema/targetcheck.h"
#include "wind_path.h"
#include "wndpkg/package.h"
#include "ffi/typed.h"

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
            wind_visibility_has(s->visible, owner) && !strcmp(name, s->as.decl.name)) return s;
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
    WpkSourceIndex *source_indexes[WPK_MAX_PACKAGES];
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

static WpkSourceIndex *source_index(const HostedModules *m, const WpkPackage *package) {
    if (!package || m->validating_plan) return NULL;
    for (size_t i = 0; i < m->packages.count; ++i)
        if (m->source_indexes[i] && !strcmp(m->packages.items[i].digest, package->digest))
            return m->source_indexes[i];
    return NULL;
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
    if (*package->ffi.target && !m->validating_plan && m->target != WIND_TARGET_HOSTED) {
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
    /* Менеджер уже проверил все снимки перед проверкой плана. */
    if (!m->validating_plan && *package->entry && !source_index(m, package) &&
        wpk_snapshot_sources(root, package->digest,
                             &m->source_indexes[package - m->packages.items], error) != WPK_OK) return WPK_ERROR;
    WpkStatus status = *package->entry ? wpk_source_open(root, package->entry, path, input, error) :
                                       wpk_api_open(root, package, path, input, error);
    if (status == WPK_MISSING) {
        snprintf(error->text, sizeof error->text, "Selected package '%s' has no entry file; run wndpkg install with the original snapshot", name);
        return WPK_ERROR;
    }
    return status;
}

static int shared_system_symbol(const WindCModule *a, const WindCModule *b, const WindCFunction *f,
                                const WindCFunction *g) {
    if (!a->nlinks || !b->nlinks || a->links[0].kind != WIND_LINK_SYSTEM || b->links[0].kind != WIND_LINK_SYSTEM ||
        strcmp(a->links[0].name, b->links[0].name) || f->result != g->result || f->nargs != g->nargs ||
        f->result_resource || g->result_resource || f->result_record || g->result_record ||
        f->subscription || g->subscription || f->consumes_resource != g->consumes_resource)
        return 0;
    if (f->result == TK_C_RESOURCE &&
        (f->result_pointer.read_only != g->result_pointer.read_only ||
         strcmp(f->result_pointer.tag, g->result_pointer.tag)))
        return 0;
    for (int i = 0; i < f->nargs; i++)
        if (f->args[i] != g->args[i] || f->arg_records[i] || f->args[i] == TK_C_CALLBACK ||
            (f->arg_resources[i] && (!g->arg_resources[i] ||
             strcmp(f->arg_pointers[i].tag, g->arg_pointers[i].tag) ||
             f->arg_pointers[i].read_only != g->arg_pointers[i].read_only)) ||
            f->buffer_lengths[i] != g->buffer_lengths[i])
            return 0;
    return 1;
}

static int typed_import(HostedModules *m, unsigned id) {
    HostedModule *owner = &m->modules[id];
    const WpkPackage *package = owner->package;
    Program *p = owner->program;
    const WindSource *src = owner->source;
    WpkError error = {0};
    if (wpk_has_requirement(package->deps, package->ndeps, "native") && *package->entry) {
        strcpy(error.text, "Hybrid dependencies cannot use the reserved name 'native'");
        goto fail;
    }
    if (*package->entry) {
        char path[WPK_PATH];
        FILE *stream;
        if (wpk_api_open(owner->package_root, package, path, &stream, &error) != WPK_OK) goto fail;
        src = wind_source_read(m->diags, path, stream);
        fclose(stream);
        if (!src) return 0;
    }
    NativeImport *im = &p->native_imports[p->nnative++];
    im->source = src;
    im->name = malloc(strlen(package->name) + 1);
    if (!im->name) { perror("malloc"); exit(1); }
    strcpy(im->name, package->name);
    im->package_module = id;
    im->api = wind_typed_module(im->name, src, package, &m->packages, &error);
    if (!im->api) goto fail;
    if (!m->validating_plan && !source_index(m, package) &&
        wpk_verify_snapshot(owner->package_root, package->digest, &error) != WPK_OK) goto fail;
    for (unsigned k = 1; k < m->count; k++) {
        const Program *other = m->modules[k].program;
        if (k == id) continue;
        for (int j = 0; j < other->nnative; j++) {
            const WindCModule *b = other->native_imports[j].api;
            if (!b) continue;
            for (const WindCFunction *f = im->api->functions; f->name; f++)
                for (const WindCFunction *g = b->functions; g->name; g++)
                    if (!strcmp(f->symbol, g->symbol) && !shared_system_symbol(im->api, b, f, g)) {
                        snprintf(error.text, sizeof error.text, "Conflicting C symbol '%s' in '%s' and '%s'", f->symbol,
                                 package->name, b->name);
                        goto fail;
                    }
            for (int x = 0; x < im->api->nrecords; x++)
                for (int y = 0; y < b->nrecords; y++)
                    if (!strcmp(im->api->records[x].c_type, b->records[y].c_type)) {
                        strcpy(error.text, "Conflicting native record definitions; use a C adapter");
                        goto fail;
                    }
        }
    }
    for (const WindCFunction *f = im->api->functions; f->name; f++) {
        int count;
        Token *tokens = wind_lex(f->name, &count);
        int valid = count >= 1 && tokens[0].kind == TK_IDENT && !strcmp(tokens[0].text, f->name);
        wind_tokens_free(tokens, count);
        if (!valid) {
            snprintf(error.text, sizeof error.text, "Invalid Wind function name '%s'", f->name);
            goto fail;
        }
        if (f->private_member) continue;
        for (int j = 0; j < p->body.n; j++) {
            const Stmt *s = p->body.items[j];
            if ((s->kind == ST_FUNC && !s->as.func.member_owner && !strcmp(f->name, s->as.func.name)) ||
                (global(s) && !strcmp(f->name, s->as.decl.name))) {
                snprintf(error.text, sizeof error.text, "Conflicting Hybrid export '%s'", f->name);
                goto fail;
            }
        }
        for (int j = 0; j < p->nstructures; j++)
            if (!strcmp(p->structures[j].name, f->name)) {
                snprintf(error.text, sizeof error.text, "Conflicting Hybrid export '%s'", f->name);
                goto fail;
            }
    }
    return 1;
fail:
    wind_diag_emit(m->diags, &(WindDiagnostic){.code = WD_MODULE, .source = owner->source, .message = error.text});
    return 0;
}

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
        const WpkPackage *self = m->modules[scope].package;
        if (self && *self->ffi.target && *self->entry && !strcmp(im->module, "native")) {
            if (!im->alias || im->nnames)
                return hosted_import_error(m, owner, im, "Use 'use native as raw' for the private C interface");
            owner->imports[i] = scope;
            continue;
        }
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
        if (m->count == UINT_MAX)
            return hosted_import_error(m, owner, im, "module ID space exhausted");
        FILE *input = NULL;
        const WpkPackage *package = NULL;
        WpkSourceIndex *verified = NULL;
        size_t source_size = 0;
        const char *source_name = member;
        if ((m->target == WIND_TARGET_HOSTED || m->validation_root || m->validating_plan) &&
            !strcmp(im->module, "math")) {
            char runtime[WIND_PATH_CAP];
            if (wind_runtime_path(runtime)) {
                int n = snprintf(path, sizeof path, "%s/math.wnd", runtime);
                if (n >= 0 && (size_t)n < sizeof path) input = wind_fopen(path, "rb");
            }
        } else if (private_root) {
            WpkStatus status = wpk_source_open(private_root, member, path, &input, &pkg_error);
            if (status == WPK_ERROR) return hosted_import_error(m, owner, im, pkg_error.text);
            verified = m->validation_root ? NULL : source_index(m, self);
            if (status == WPK_MISSING && verified && wpk_snapshot_source_size(verified, member, &source_size))
                return hosted_import_error(m, owner, im, "Verified package source is missing");
            if (status == WPK_MISSING) verified = NULL;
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
        if (package && *package->entry) {
            verified = source_index(m, package);
            source_name = package->entry;
        }
        WindSource *src = NULL;
        if (input) {
            if (!verified) src = wind_source_read(m->diags, path, input);
            else if (wpk_snapshot_source_size(verified, source_name, &source_size))
                src = wind_source_read_limit(m->diags, path, input, source_size);
        }
        if (input) fclose(input);
        if (verified && (!src || !wpk_snapshot_source_matches(verified, source_name, src->text, src->size)))
            return hosted_import_error(m, owner, im, "Verified package source digest mismatch");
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
        if (package && *package->ffi.target && !typed_import(m, id)) return 0;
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
    entry->module_sources = calloc(m->count, sizeof *entry->module_sources);
    if (!entry->module_sources) { perror("allocate module sources"); exit(1); }
    entry->nmodules = m->count;
    for (unsigned id = 0; id < m->count; id++) {
        HostedModule *owner = &m->modules[id];
        entry->module_sources[id] = owner->source;
        for (int i = 0; i < owner->program->nstructures; i++) {
            owner->program->structures[i].module = id;
            wind_visibility_add(entry, &owner->program->structures[i].visible, id);
        }
        for (int i = 0; i < owner->program->body.n; i++) {
            Stmt *s = owner->program->body.items[i];
            s->module = id;
            wind_visibility_add(entry, &s->visible, id);
            if (s->kind != ST_FUNC) continue;
            s->as.func.hosted_module = id;
            wind_visibility_add(entry, &s->as.func.hosted_visible, id);
        }
        for (int i = 0; i < owner->program->nnative; i++)
            wind_visibility_add(entry, &owner->program->native_imports[i].hosted_visible, id);
    }
    for (unsigned id = 0; id < m->count; id++) {
        HostedModule *owner = &m->modules[id];
        for (int i = 0; i < owner->program->nimports; i++) {
            const Import *im = &owner->program->imports[i];
            unsigned target = owner->imports[i];
            if (target && target==owner->package_scope && !strcmp(im->module,"native") &&
                m->modules[target].package && *m->modules[target].package->ffi.target) {
                if (!add_module_alias(entry,id,target,im->alias,NULL,2))
                    return hosted_import_error(m,owner,im,"conflicting private native alias");
                continue;
            }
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
                const NativeImport *provider = NULL;
                for (int k = 0; k < dep->nnative; k++)
                    if (dep->native_imports[k].package_module == target && target) provider = &dep->native_imports[k];
                if (provider) {
                    const WindCFunction *function = wind_c_function(provider->api, im->names[j]);
                    if (function && !function->private_member) {
                        const char *name = im->alias ? im->alias : im->names[j];
                        if (!add_module_alias(entry, id, target, name, im->names[j], 1))
                            return hosted_import_error(m, owner, im, "conflicting module alias");
                        native_alias = im->alias != NULL;
                        continue;
                    }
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
                    wind_visibility_add(entry, &s->as.func.hosted_visible, id);
                if (global(s) && selected(*im, s->as.decl.name)) wind_visibility_add(entry, &s->visible, id);
            }
            for (int j = 0; j < dep->nstructures; j++)
                if (selected(*im, dep->structures[j].name)) wind_visibility_add(entry, &dep->structures[j].visible, id);
            if (!im->names)
                for (int j = 0; j < dep->nnative; j++) wind_visibility_add(entry, &dep->native_imports[j].hosted_visible, id);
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
        for (int i = 0; i < sub->nnative; i++) {
            NativeImport *im = &sub->native_imports[i];
            if (im->package_module && prog->nnative < WIND_MAX_NATIVE_IMPORTS) {
                prog->native_imports[prog->nnative++] = *im;
                *im = (NativeImport){0};
                continue;
            }
            wind_diag_emit(m->diags, &(WindDiagnostic){
                .code = WD_MODULE, .source = im->source, .message = "too many native packages"
            });
            return 0;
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

static int bind_globals(HostedModules *m, int entry_body_count) {
    Program *p = m->modules[0].program;
    size_t count = 0;
    for (int i = 0; i < p->body.n; i++) if (global(p->body.items[i])) count++;
    if (!count) return 1;
    p->globals = malloc(count * sizeof *p->globals);
    if (!p->globals) { perror("allocate globals"); exit(1); }
    /* Импортированные тела уже добавлены в порядке инициализации; входной модуль идёт последним. */
    const int bounds[] = {entry_body_count, p->body.n, 0, entry_body_count};
    for (int k = 0; k < 4; k += 2) {
        for (int i = bounds[k]; i < bounds[k + 1]; i++) {
            Stmt *s = p->body.items[i];
            if (!global(s)) continue;
            for (int j = 0; j < p->naliases; j++) {
                const ModuleAlias *alias = &p->aliases[j];
                if (!wind_visibility_has(s->visible, alias->owner) || strcmp(alias->name, s->as.decl.name)) continue;
                wind_diag_emit(m->diags, &(WindDiagnostic){.code = WD_MODULE, .source = s->source,
                    .primary = {s->line, s->col, s->line, s->col + 1}, .message = "global name conflicts with an import alias"});
                return 0;
            }
            for (int j = 0; j < p->nglobals; j++) {
                const Stmt *other = p->globals[j];
                if (!wind_visibility_intersects(other->visible, s->visible) || strcmp(other->as.decl.name, s->as.decl.name)) continue;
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
    for (size_t i = 0; i < modules->packages.count; ++i)
        wpk_snapshot_sources_free(modules->source_indexes[i]);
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
    int entry_body_count = prog->body.n;
    int ok = hosted_discover(&modules) && hosted_bind_imports(&modules) && hosted_merge(&modules) &&
        bind_globals(&modules, entry_body_count);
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
    return ok;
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

int wind_validate_plan(const char *store, const char *lock) {
    WpkEnvironment env = {0};
    if (strlen(store) >= sizeof env.store || strlen(lock) >= sizeof env.lock) return 1;
    strcpy(env.store, store);
    strcpy(env.lock, lock);
    WindDiagnostics diags = {0};
    HostedModules modules = {.diags = &diags, .dir = "", .target = WIND_TARGET_FREESTANDING,
                             .packages_read = 1, .validating_plan = 1};
    WpkError error;
    WpkStatus status = wpk_selection_load(&modules.packages, &env, &error);
    if (status != WPK_OK) {
        fprintf(stderr, "wind: %s\n", status == WPK_MISSING ? "Staged lock does not exist" : error.text);
        return 1;
    }
    Program program = {0};
    const WindSource source = {.path = env.lock, .text = ""};
    size_t count = modules.packages.count;
    if (count) program.imports = calloc(count, sizeof *program.imports);
    int ok = !count || program.imports;
    if (ok) {
        for (size_t i = 0; i < count && ok; ++i) {
            const char *name = modules.packages.items[i].name;
            Import *im = &program.imports[program.nimports++];
            im->module = malloc(strlen(name) + 1);
            im->alias = malloc(strlen(name) + 1);
            ok = im->module && im->alias;
            if (ok) { strcpy(im->module, name); strcpy(im->alias, name); }
        }
    }
    if (ok) {
        hosted_append(&modules, (HostedModule){.source = &source, .program = &program});
        ok = hosted_discover(&modules) && hosted_bind_imports(&modules);
    }
    hosted_free(&modules);
    ast_free_program(&program);
    wind_diag_free(&diags);
    return !ok;
}
