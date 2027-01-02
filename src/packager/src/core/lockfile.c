// SPDX-License-Identifier: GPL-3.0-only
#include "internal.h"
#include "toml.h"
#include <stdlib.h>
#include <string.h>

enum { TOML_LIMIT = 1024 * 1024 };

static WpkStatus parse_toml(FILE *stream, const char *path, toml_table_t **out, WpkError *error) {
    if (!stream) return wpk_error(error, "Cannot read TOML: %s", path);
    char *bytes = malloc(TOML_LIMIT + 1);
    if (!bytes) { fclose(stream); return wpk_error(error, "Cannot allocate TOML buffer"); }
    size_t n = fread(bytes, 1, TOML_LIMIT + 1, stream);
    int bad = ferror(stream) || n > TOML_LIMIT || memchr(bytes, '\0', n);
    fclose(stream);
    char detail[256] = "file exceeds the size limit or contains invalid bytes";
    if (!bad) {
        bytes[n] = '\0';
        *out = toml_parse(bytes, detail, sizeof detail);
    }
    free(bytes);
    return !bad && *out ? WPK_OK : wpk_error(error, "%s: %s", path, detail);
}

WpkStatus wpk_read_toml(const char *path, toml_table_t **out, WpkError *error) {
    *out = NULL;
    WpkFileKind kind = wpk_kind(path);
    if (kind == WPK_ABSENT) return WPK_MISSING;
    return parse_toml(kind == WPK_FILE ? wpk_open_read(path) : NULL, path, out, error);
}

static int allowed(const toml_table_t *table, const char *const *keys, size_t count) {
    for (int i = 0;; ++i) {
        const char *key = toml_key_in(table, i);
        if (!key) return 1;
        size_t k = 0;
        while (k < count && strcmp(key, keys[k])) ++k;
        if (k == count) return 0;
    }
}

#define KEYS(table, keys) allowed((table), (keys), sizeof (keys) / sizeof *(keys))

static int schema(const toml_table_t *table) {
    toml_datum_t value = toml_int_in(table, "schema");
    return value.ok && value.u.i >= 1 && value.u.i <= 4 ? (int)value.u.i : 0;
}

static int string(const toml_table_t *table, const char *key, char *out, size_t cap, int required) {
    if (!toml_key_exists(table, key)) return !required;
    toml_datum_t data = toml_string_in(table, key);
    if (!data.ok) return 0;
    /* Проверяем исходный TOML до копирования: экранирование может скрыть NUL. */
    const char *raw = toml_raw_in(table, key);
    int ok = data.u.s[0] && strlen(data.u.s) < cap && raw && !strchr(raw, '\\');
    if (ok) strcpy(out, data.u.s);
    free(data.u.s);
    return ok;
}

int wpk_package_compare(const void *a, const void *b) {
    return strcmp(((const WpkPackage *)a)->name, ((const WpkPackage *)b)->name);
}

int wpk_identity_compare(const void *a, const void *b) {
    int order = wpk_package_compare(a, b);
    if (!order) order = strcmp(((const WpkPackage *)a)->source, ((const WpkPackage *)b)->source);
    if (!order) order = strcmp(((const WpkPackage *)a)->version, ((const WpkPackage *)b)->version);
    return order ? order : strcmp(((const WpkPackage *)a)->digest, ((const WpkPackage *)b)->digest);
}

int wpk_requirement_compare(const void *a, const void *b) {
    return strcmp(((const WpkRequirement *)a)->name, ((const WpkRequirement *)b)->name);
}

int wpk_has_requirement(const WpkRequirement *items, size_t count, const char *name) {
    for (size_t i = 0; i < count; ++i)
        if (!strcmp(items[i].name, name)) return 1;
    return 0;
}

static int requirements(const toml_table_t *table, WpkRequirement *items, size_t limit, size_t *count) {
    if (!table) return 1;
    for (int i = 0;; ++i) {
        const char *key = toml_key_in(table, i);
        if (!key) break;
        if (*count == limit || !wpk_package_name(key)) return 0;
        WpkRequirement *item = &items[*count];
        strcpy(item->name, key);
        if (!string(table, key, item->range, sizeof item->range, 1) || !wpk_requirement_valid(item->range)) return 0;
        ++*count;
    }
    if (*count > 1) qsort(items, *count, sizeof *items, wpk_requirement_compare);
    return 1;
}

static int parse_deps(const toml_table_t *table, WpkPackage *p) {
    const toml_table_t *deps = toml_table_in(table, "dependencies");
    return (deps || !toml_key_exists(table, "dependencies")) &&
        requirements(deps, p->deps, WPK_MAX_DEPS, &p->ndeps);
}

static int parse_artifacts(const toml_table_t *table, WpkPackage *package) {
    if (!toml_key_exists(table, "artifact")) return 1;
    const toml_array_t *items = toml_array_in(table, "artifact");
    int count = items ? toml_array_nelem(items) : 0;
    if (!*package->ffi.target || count < 1 || count > WPK_MAX_ARTIFACTS) return 0;
    for (int i = 0; i < count; ++i) {
        const char *const typed[] = {"target", "path", "sha256", "role"};
        char role[16];
        const toml_table_t *item = toml_table_at(items, i);
        WpkArtifact *artifact = &package->artifacts[i];
        if (!item || !KEYS(item,typed) || !string(item,"role",role,sizeof role,1) ||
            !string(item, "target", artifact->target, sizeof artifact->target, 1) ||
            !string(item, "path", artifact->path, sizeof artifact->path, 1) ||
            !string(item, "sha256", artifact->digest, sizeof artifact->digest, 1) ||
            !wpk_artifact_valid(artifact) || strcmp(package->ffi.target, artifact->target)) return 0;
        int shared = wpk_shared(artifact->path), import = wpk_import_library(artifact->path);
        if (strcmp(role, shared ? "shared" : import ? "import" : "archive") ||
            (!i && import) || (i && (shared || import) != wpk_shared(package->artifacts[0].path))) return 0;
        for (int j = 0; j < i; j++) if (!strcmp(package->artifacts[j].path, artifact->path)) return 0;
    }
    package->nartifacts = (size_t)count;
    return wpk_artifact_set(package);
}

static int parse_build(const toml_table_t *table, WpkPackage *package, int in_lock) {
    if (!toml_key_exists(table, "build")) return 1;
    const toml_table_t *build = toml_table_in(table, "build");
    const char *const keys[] = {"system", "output"};
    const char *const lock_keys[] = {"system", "output", "source", "target"};
    WpkSourceBuild *info = &package->build;
    if (!*package->ffi.target || !build || !(in_lock ? KEYS(build, lock_keys) : KEYS(build, keys)) ||
        !string(build, "system", info->system, sizeof info->system, 1) ||
        !string(build, "output", info->output, sizeof info->output, 1)) return 0;
    if (!in_lock) return wpk_build_valid(info);
    if (!string(build, "source", info->source, sizeof info->source, 1) || !wpk_digest_valid(info->source) ||
        !string(build, "target", info->target, sizeof info->target, 1) || !wpk_build_valid(info) ||
        package->nartifacts != (size_t)(1 + (wpk_shared(info->output) && strstr(info->target, "-windows-")))) return 0;
    char generated[WPK_PATH];
    if (wpk_shared(info->output)) {
        if (!wpk_join(generated, "lib", info->output)) return 0;
    } else snprintf(generated, sizeof generated, "lib/wndpkg-%s.a", info->target);
    return !strcmp(info->target, package->artifacts[0].target) && !strcmp(generated, package->artifacts[0].path);
}

static int parse_ffi(const toml_table_t *item, WpkPackage *p) {
    const toml_table_t *t = toml_table_in(item, "ffi");
    const char *const keys[] = {"target",    "abi",  "profile",   "provider",  "linkage",
                                "interface", "plan", "libraries", "capability", "system_version"};
    WpkFfiPlan *f = &p->ffi;
    char abi[32], profile[16], provider[16], linkage[16];
    if (!t || !KEYS(t, keys) ||
        !string(t, "target", f->target, sizeof f->target, 1) || !wpk_component(f->target) ||
        !string(t, "abi", abi, sizeof abi, 1) || !wpk_target_abi(f->target) || strcmp(abi, wpk_target_abi(f->target)) ||
        !string(t, "profile", profile, sizeof profile, 1) || strcmp(profile, "hosted") ||
        !string(t, "interface", f->api, sizeof f->api, 1) || !wpk_digest_valid(f->api) ||
        !string(t, "plan", f->plan, sizeof f->plan, 1) || !wpk_digest_valid(f->plan) || !parse_artifacts(item, p) ||
        !string(t, "provider", provider, sizeof provider, 1) ||
        strcmp(provider, p->nartifacts ? "bundled" : "system") || !string(t, "linkage", linkage, sizeof linkage, 1) ||
        strcmp(linkage, !p->nartifacts ? "system" : wpk_shared(p->artifacts[0].path) ? "shared" : "static"))
        return 0;
    const toml_array_t *libs = toml_array_in(t, "libraries");
    int count = libs ? toml_array_nelem(libs) : -1;
    if (count < 0 || count > WPK_FFI_LIBS) return 0;
    for (int i = 0; i < count; i++) {
        toml_datum_t v = toml_string_at(libs, i);
        if (!v.ok) return 0;
        const char *raw = toml_raw_at(libs, i);
        size_t length = strlen(v.u.s);
        int ok = length < sizeof f->libraries[i] && wpk_library_name(v.u.s) && raw && !strchr(raw, '\\');
        if (ok) memcpy(f->libraries[i], v.u.s, length + 1);
        free(v.u.s);
        if (!ok) return 0;
    }
    f->count = (size_t)count;
    if (p->nartifacts) return !toml_key_exists(t, "capability") && !toml_key_exists(t, "system_version");
    if (toml_key_exists(t, "system_version") &&
        (!string(t, "system_version", f->system_version, sizeof f->system_version, 1) ||
         !wpk_library_name(f->system_version))) return 0;
    return f->count && string(t, "capability", f->capability, sizeof f->capability, 1) &&
           !strcmp(f->libraries[0], !strcmp(f->capability, "libc") ?
               (strstr(f->target, "-windows-") ? "ucrt" : "c") : wpk_capability_library(f->capability));
}

static int parse_package(const toml_table_t *table, WpkPackage *p, int version) {
    const char *const v1[] = {"name", "version", "sha256", "source", "entry", "target"};
    const char *const v2[] = {"name", "version", "sha256", "source", "entry", "target", "dependencies", "wind"};
    const char *const v4[] = {"name", "version", "sha256", "source", "entry", "target", "dependencies", "wind", "artifact", "build", "ffi"};
    char source[WPK_SOURCE] = {0}, target[16] = {0}, plan[WPK_SHA256];
    return (version == 1 ? KEYS(table, v1) : version <= 3 ? KEYS(table, v2) : KEYS(table,v4)) &&
        string(table, "name", p->name, sizeof p->name, 1) && wpk_package_name(p->name) &&
        string(table, "version", p->version, sizeof p->version, 0) &&
        (!*p->version || wpk_semver_valid(p->version)) &&
        string(table, "sha256", p->digest, sizeof p->digest, 1) &&
        wpk_digest_valid(p->digest) &&
        string(table, "source", source, sizeof source, 1) &&
        (!strncmp(source, "local:sha256:", 13) ? !strcmp(source + 13, p->digest) :
             (version >= 2 && wpk_source_valid(source) && strcpy(p->source, source))) &&
        (toml_key_exists(table,"ffi") ? parse_ffi(table,p) && parse_build(table,p,1) :
            !toml_key_exists(table,"artifact") && !toml_key_exists(table,"build")) &&
        string(table, "target", target, sizeof target, 1) &&
        !strcmp(target, *p->ffi.target ? "ffi" : "any") &&
        string(table, "entry", p->entry, sizeof p->entry, !*p->ffi.target) &&
        (!*p->entry || wpk_entry_path(p->entry)) &&
        (!*p->ffi.target || (wpk_plan_digest(p,plan) && !strcmp(plan,p->ffi.plan))) &&
        (version == 1 || (parse_deps(table, p) && string(table, "wind", p->wind, sizeof p->wind, 0) &&
            (!*p->wind || (!strchr(p->wind, ':') && wpk_requirement_valid(p->wind)))));
}

static int visit_selection(const WpkSelection *selection, const WpkRequirement *requirement,
                           unsigned char heights[WPK_MAX_PACKAGES], unsigned depth) {
    const WpkPackage *p = wpk_selection_find(selection, requirement->name);
    if (!p || !wpk_package_matches(requirement->range, p) || depth > WPK_MAX_DEPENDENCY_DEPTH) return 0;
    size_t index = (size_t)(p - selection->items);
    unsigned height = heights[index];
    if (height == WPK_VISITING) return 0;
    if (height)
        return depth + height - 1 <= WPK_MAX_DEPENDENCY_DEPTH ? (int)height : 0;
    heights[index] = WPK_VISITING;
    height = 1;
    for (size_t i = 0; i < p->ndeps; ++i) {
        int child = visit_selection(selection, &p->deps[i], heights, depth + 1);
        if (!child) return 0;
        if (height <= (unsigned)child) height = (unsigned)child + 1;
    }
    heights[index] = (unsigned char)height;
    return (int)height;
}

static int read_roots(WpkSelection *selection, const toml_table_t *table) {
    size_t count = selection->count;
    if (count) {
        selection->roots = calloc(count, sizeof *selection->roots);
        if (!selection->roots) return 0;
    }
    if (selection->schema == 1) {
        for (size_t i = 0; i < count; ++i) {
            WpkRequirement *item = &selection->roots[i];
            strcpy(item->name, selection->items[i].name);
            snprintf(item->range, sizeof item->range, "sha256:%s", selection->items[i].digest);
        }
        selection->nroots = count;
        return 1;
    }
    const toml_table_t *roots = toml_table_in(table, "roots");
    if (!roots || !requirements(roots, selection->roots, count, &selection->nroots)) return 0;
    unsigned char heights[WPK_MAX_PACKAGES] = {0};
    for (size_t i = 0; i < selection->nroots; ++i)
        if (!visit_selection(selection, &selection->roots[i], heights, 0)) return 0;
    for (size_t i = 0; i < count; ++i) if (!heights[i]) return 0;
    return 1;
}

static WpkStatus read_graph(WpkSelection *selection, const WpkEnvironment *env, int catalog,
                            const toml_table_t *table, WpkError *error) {
    *selection = (WpkSelection){.env = *env};
    const char *const flat[] = {"schema", "package"};
    const char *const graph[] = {"schema", "package", "roots", "managed", "sdk"};
    const toml_array_t *array = toml_array_in(table, "package");
    int count = array ? toml_array_nelem(array) : 0;
    selection->schema = schema(table);
    if (!selection->schema || (catalog && selection->schema == 1) ||
        !(catalog || selection->schema == 1 ? KEYS(table, flat) : KEYS(table, graph)) ||
        (!array && toml_key_exists(table, "package")) || count < 0 || count > WPK_MAX_PACKAGES) goto invalid;
    if (count) {
        selection->items = calloc((size_t)count, sizeof *selection->items);
        if (!selection->items) goto invalid;
    }
    for (int i = 0; i < count; ++i) {
        const toml_table_t *item = toml_table_at(array, i);
        if (!item || !parse_package(item, &selection->items[i], selection->schema)) goto invalid;
    }
    selection->count = (size_t)count;
    if (count > 1) qsort(selection->items, selection->count, sizeof *selection->items, wpk_identity_compare);
    for (int i = 1; i < count; ++i)
        if (!(catalog ? wpk_identity_compare : wpk_package_compare)(&selection->items[i - 1], &selection->items[i]))
            goto invalid;
    if (!catalog) {
        if (toml_key_exists(table, "sdk") && (selection->schema != 4 ||
            !string(table, "sdk", selection->sdk, sizeof selection->sdk, 1) ||
            !wpk_digest_valid(selection->sdk))) goto invalid;
        if (!read_roots(selection, table) || !string(table, "managed", selection->managed, sizeof selection->managed, 0) ||
            (*selection->managed && strspn(selection->managed, "0123456789abcdef") != WPK_STORE_ID - 1)) goto invalid;
    }
    return WPK_OK;
invalid:
    wpk_selection_free(selection);
    return wpk_error(error, "Invalid or unsupported wndpkg lock: %s", env->lock);
}

static const char *graph_target(const WpkSelection *s) {
    if (s->schema != 4 || *s->managed || s->multi) return NULL;
    const char *target = NULL;
    for (size_t i = 0; i < s->count; i++) {
        const char *t = s->items[i].ffi.target;
        if (!*t) continue;
        if (target && strcmp(t, target)) return NULL;
        target = t;
    }
    return target;
}

static int same_roots(const WpkSelection *a, const WpkSelection *b) {
    if (a->nroots != b->nroots) return 0;
    for (size_t i = 0; i < a->nroots; ++i)
        if (strcmp(a->roots[i].name, b->roots[i].name)) return 0;
    return 1;
}

static WpkStatus load(WpkSelection *selection, const WpkEnvironment *env, int catalog, WpkError *error) {
    *selection = (WpkSelection){.env = *env};
    toml_table_t *table = NULL;
    WpkStatus status = wpk_read_toml(env->lock, &table, error);
    if (status != WPK_OK) return status;
    const toml_table_t *variants = toml_table_in(table, "variants");
    if (!variants || catalog) {
        status = read_graph(selection, env, catalog, table, error);
    } else {
        const char *const keys[] = {"schema", "variants"};
        const char *target = wpk_native_target();
        int n = toml_table_ntab(variants);
        int ok = target && schema(table) == 4 && KEYS(table, keys) && n >= 2 && n <= 7 &&
                 !toml_table_narr(variants) && !toml_table_nkval(variants);
        const toml_table_t *active = ok ? toml_table_in(variants, target) : NULL;
        ok = active && read_graph(selection, env, 0, active, error) == WPK_OK;
        for (int i = 0; ok && i < n; ++i) {
            const char *key = toml_key_in(variants, i);
            WpkSelection other = {0};
            const toml_table_t *t = toml_table_in(variants, key);
            ok = t && read_graph(&other, env, 0, t, error) == WPK_OK &&
                 graph_target(&other) && !strcmp(key, graph_target(&other)) && same_roots(selection, &other);
            wpk_selection_free(&other);
        }
        if (ok) selection->multi = 1;
        else {
            wpk_selection_free(selection);
            status = wpk_error(error, "Invalid lock variants or missing native target: %s", env->lock);
        }
    }
    toml_free(table);
    return status;
}

WpkStatus wpk_selection_load(WpkSelection *selection, const WpkEnvironment *env, WpkError *error) {
    return load(selection, env, 0, error);
}

WpkStatus wpk_catalog_load(WpkSelection *catalog, const WpkEnvironment *env, WpkError *error) {
    return load(catalog, env, 1, error);
}

const WpkPackage *wpk_selection_find(const WpkSelection *selection, const char *name) {
    size_t lo = 0, hi = selection->count;
    while (lo < hi) {
        size_t mid = lo + (hi - lo) / 2;
        int order = strcmp(selection->items[mid].name, name);
        if (order < 0) lo = mid + 1;
        else hi = mid;
    }
    return lo < selection->count && !strcmp(selection->items[lo].name, name) ? &selection->items[lo] : NULL;
}

void wpk_selection_free(WpkSelection *selection) {
    free(selection->items);
    free(selection->roots);
    *selection = (WpkSelection){0};
}

static WpkStatus write_selection(FILE *out, const WpkSelection *selection, int catalog, const char *prefix, WpkError *error) {
    if (selection->multi) return wpk_error(error, "Combined locks are read-only");
    if (selection->count > WPK_MAX_PACKAGES) return wpk_error(error, "Too many selected packages");
    int version = catalog ? 2 : selection->schema;
    for (size_t i = 0; i < selection->count; ++i)
        if (*selection->items[i].ffi.target) version = 4;
    fprintf(out, "schema = %d\n", version);
    if (!catalog && version == 4 && *selection->sdk) fprintf(out, "sdk = \"%s\"\n", selection->sdk);
    if (version >= 2 && !catalog && *selection->managed) fprintf(out, "managed = \"%s\"\n", selection->managed);
    if (version >= 2 && !catalog) {
        fprintf(out, "\n[%sroots]\n", prefix);
        for (size_t i = 0; i < selection->nroots; ++i)
            fprintf(out, "%s = \"%s\"\n", selection->roots[i].name, selection->roots[i].range);
    }
    for (size_t i = 0; i < selection->count; ++i) {
        const WpkPackage *p = &selection->items[i];
        fprintf(out, "\n[[%spackage]]\nname = \"%s\"\n", prefix, p->name);
        if (*p->version) fprintf(out, "version = \"%s\"\n", p->version);
        if (*p->source) fprintf(out, "source = \"%s\"\n", p->source);
        else fprintf(out, "source = \"local:sha256:%s\"\n", p->digest);
        fprintf(out, "sha256 = \"%s\"\ntarget = \"%s\"\n", p->digest,
                *p->ffi.target ? "ffi" : "any");
        if (*p->ffi.target) {
            const WpkFfiPlan *f = &p->ffi;
            fprintf(out, "ffi = { target = \"%s\", abi = \"%s\", profile = \"hosted\", provider = \"%s\", "
                    "linkage = \"%s\", interface = \"%s\", plan = \"%s\", libraries = [",
                    f->target,wpk_target_abi(f->target),p->nartifacts?"bundled":"system",
                    !p->nartifacts?"system":wpk_shared(p->artifacts[0].path)?"shared":"static",f->api,f->plan);
            for (size_t j=0; j<f->count; j++) fprintf(out,"%s\"%s\"",j?", ":"",f->libraries[j]);
            fputc(']',out);
            if (*f->capability) fprintf(out,", capability = \"%s\"",f->capability);
            if (*f->system_version) fprintf(out,", system_version = \"%s\"",f->system_version);
            fputs(" }\n",out);
        }
        if (*p->entry) fprintf(out, "entry = \"%s\"\n", p->entry);
        if (p->nartifacts) {
            fputs("artifact = [", out);
            for (size_t j = 0; j < p->nartifacts; ++j) {
                const WpkArtifact *artifact = &p->artifacts[j];
                fprintf(out, "%s{ %starget = \"%s\", path = \"%s\", sha256 = \"%s\" }",
                        j ? ", " : "", wpk_shared(artifact->path) ? "role = \"shared\", " :
                            wpk_import_library(artifact->path) ? "role = \"import\", " : "role = \"archive\", ",
                        artifact->target, artifact->path, artifact->digest);
            }
            fputs("]\n", out);
        }
        if (*p->build.system) {
            fprintf(out, "build = { system = \"%s\", output = \"%s\"", p->build.system, p->build.output);
            if (*p->build.source)
                fprintf(out, ", source = \"%s\", target = \"%s\"", p->build.source, p->build.target);
            fputs(" }\n", out);
        }
        if (version >= 2 && *p->wind) fprintf(out, "wind = \"%s\"\n", p->wind);
        if (version >= 2 && p->ndeps) {
            fputs("dependencies = { ", out);
            for (size_t j = 0; j < p->ndeps; ++j)
                fprintf(out, "%s%s = \"%s\"", j ? ", " : "", p->deps[j].name, p->deps[j].range);
            fputs(" }\n", out);
        }
    }
    long length = ftell(out);
    if (ferror(out) || length < 0) return wpk_error(error, "Cannot write package lock");
    return length > TOML_LIMIT ? wpk_error(error, "Package lock exceeds the size limit") : WPK_OK;
}

WpkStatus wpk_selection_write(FILE *out, const WpkSelection *selection, WpkError *error) {
    return write_selection(out, selection, 0, "", error);
}

WpkStatus wpk_catalog_write(FILE *out, const WpkSelection *catalog, WpkError *error) {
    return write_selection(out, catalog, 1, "", error);
}

WpkStatus wpk_combine(FILE *out, int count, char **paths, WpkError *error) {
    if (count < 2 || count > 7) return wpk_error(error, "Expected two to seven native locks");
    WpkSelection *graphs = calloc(count, sizeof *graphs);
    if (!graphs) return wpk_error(error, "Cannot allocate lock variants");
    int ok = 1;
    for (int i = 0; ok && i < count; ++i) {
        WpkEnvironment env = {0};
        ok = wpk_fullpath(paths[i], env.lock, error) == WPK_OK &&
             wpk_selection_load(graphs + i, &env, error) == WPK_OK &&
             graph_target(graphs + i) && same_roots(graphs, graphs + i);
        for (int j = i; ok && j > 0; --j) {
            int order = strcmp(graph_target(graphs + j - 1), graph_target(graphs + j));
            if (!order) ok = 0;
            if (order <= 0) break;
            WpkSelection tmp = graphs[j];
            graphs[j] = graphs[j - 1];
            graphs[j - 1] = tmp;
        }
    }
    if (ok) fputs("schema = 4\n", out);
    for (int i = 0; ok && i < count; ++i) {
        char prefix[WPK_TARGET + 12];
        const char *target = graph_target(graphs + i);
        snprintf(prefix, sizeof prefix, "variants.%s.", target);
        fprintf(out, "\n[variants.%s]\n", target);
        ok = write_selection(out, graphs + i, 0, prefix, error) == WPK_OK;
    }
    for (int i = 0; i < count; ++i) wpk_selection_free(graphs + i);
    free(graphs);
    return ok ? WPK_OK : wpk_error(error, "Expected distinct unmanaged native targets with matching root names");
}

WpkStatus wpk_manifest_open(const WpkDir *dir, const char *root, const char *default_name,
                            WpkPackage *package, WpkError *error) {
    char path[WPK_PATH];
    if (!wpk_join(path, root, "wind.toml")) return wpk_error(error, "Manifest path is too long");
    toml_table_t *table = NULL;
    FILE *input;
    WpkDir child;
    WpkFileKind kind = wpk_dir_entry(dir, "wind.toml", &child, &input);
    if (kind == WPK_DIR) wpk_dir_close(&child);
    WpkStatus status = kind == WPK_ABSENT ? WPK_MISSING : parse_toml(input, path, &table, error);
    *package = (WpkPackage){0};
    if (status == WPK_ERROR) return status;
    char type[16] = {0};
    if (status == WPK_MISSING) {
        if (!wpk_package_name(default_name)) return wpk_error(error, "Invalid local package name: %s", default_name);
        strcpy(package->name, default_name);
    } else {
        const char *const root_keys[] = {"schema", "package", "dependencies", "build", "native"};
        const char *const package_keys[] = {"name", "version", "type", "entry", "wind"};
        const toml_table_t *p = toml_table_in(table, "package");
        int native = schema(table) == 2 && toml_table_in(table, "native");
        int pure = schema(table) == 1 && !toml_key_exists(table, "native") && !toml_key_exists(table, "build");
        int ok = (native || pure) && KEYS(table, root_keys) && p && KEYS(p, package_keys) &&
            parse_deps(table, package) &&
            string(p, "name", package->name, sizeof package->name, 1) && wpk_package_name(package->name) &&
            string(p, "version", package->version, sizeof package->version, 0) &&
            (!*package->version || wpk_semver_valid(package->version)) &&
            string(p, "entry", package->entry, sizeof package->entry, 0) &&
            string(p, "wind", package->wind, sizeof package->wind, 0) &&
            (!*package->wind || (!strchr(package->wind, ':') && wpk_requirement_valid(package->wind))) &&
            string(p, "type", type, sizeof type, 1) &&
            (!strcmp(type, "pure") || !strcmp(type, "native") || !strcmp(type, "hybrid"));
        if (native && ok && strcmp(type, "pure") && wpk_native_target())
            strcpy(package->ffi.target, wpk_native_target());
        if (!ok || (native ? !*package->ffi.target : strcmp(type, "pure"))) {
            toml_free(table);
            return wpk_error(error, "Invalid package manifest: %s", path);
        }
    }
    int native_only = !strcmp(type, "native");
    if (native_only && *package->entry) {
        toml_free(table);
        return wpk_error(error, "Package entries do not match the declared type: %s", path);
    }
    if (!native_only && !*package->entry)
        snprintf(package->entry, sizeof package->entry, "%s.wnd", package->name);
    int artifacts_ok = !table || parse_build(table, package, 0);
    toml_free(table);
    if (!artifacts_ok || (*package->entry && !wpk_entry_path(package->entry)))
        return wpk_error(error, "Invalid package entry: %s", path);
    return WPK_OK;
}

WpkStatus wpk_manifest(const char *root, const char *default_name, WpkPackage *package, WpkError *error) {
    WpkDir dir;
    if (wpk_dir_open(root, &dir, error) != WPK_OK) return WPK_ERROR;
    WpkStatus status = wpk_manifest_open(&dir, root, default_name, package, error);
    wpk_dir_close(&dir);
    return status;
}

void wpk_batch_free(WpkBatch *batch) {
    free(batch->paths);
    free(batch->roots);
    *batch = (WpkBatch){0};
}

WpkStatus wpk_batch_read(const char *path, WpkBatch *batch, WpkError *error) {
    *batch = (WpkBatch){0};
    char directory[WPK_PATH];
    if (wpk_fullpath(path, directory, error) != WPK_OK || !wpk_parent(directory)) return WPK_ERROR;
    toml_table_t *table = NULL;
    WpkStatus status = wpk_read_toml(path, &table, error);
    if (status != WPK_OK) return status;
    const char *const keys[] = {"schema", "dependencies", "local"};
    const char *const local[] = {"path"};
    const toml_table_t *roots = toml_table_in(table, "dependencies");
    const toml_array_t *array = toml_array_in(table, "local");
    int count = array ? toml_array_nelem(array) : 0;
    int ok = schema(table) == 1 && KEYS(table, keys) && roots &&
        (array || !toml_key_exists(table, "local")) && count >= 0 && count <= WPK_MAX_PACKAGES;
    if (ok) {
        batch->roots = calloc(WPK_MAX_PACKAGES, sizeof *batch->roots);
        if (count) batch->paths = calloc((size_t)count, sizeof *batch->paths);
        ok = batch->roots && (!count || batch->paths) &&
             requirements(roots, batch->roots, WPK_MAX_PACKAGES, &batch->nroots);
    }
    for (int i = 0; ok && i < count; ++i) {
        const toml_table_t *item = toml_table_at(array, i);
        char relative[WPK_PATH];
        ok = item && KEYS(item, local) && string(item, "path", relative, sizeof relative, 1) &&
             !wpk_absolute(relative) && !strchr(relative, ':') && wpk_join(batch->paths[i], directory, relative);
    }
    toml_free(table);
    if (!ok) {
        wpk_batch_free(batch);
        return wpk_error(error, "Invalid local requirements file: %s", path);
    }
    batch->count = (size_t)count;
    return WPK_OK;
}
