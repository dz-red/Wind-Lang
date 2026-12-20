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

static WpkStatus read_toml(const char *path, toml_table_t **out, WpkError *error) {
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
    return value.ok && (value.u.i == 1 || value.u.i == 2) ? (int)value.u.i : 0;
}

static int string(const toml_table_t *table, const char *key, char *out, size_t cap, int required) {
    if (!toml_key_exists(table, key)) return !required;
    toml_datum_t data = toml_string_in(table, key);
    if (!data.ok) return 0;
    /* Stage 1 хранит ключевые строки без скрытых NUL и экранирования. */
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

static int parse_package(const toml_table_t *table, WpkPackage *p, int version) {
    const char *const v1[] = {"name", "version", "sha256", "source", "entry", "target"};
    const char *const v2[] = {"name", "version", "sha256", "source", "entry", "target", "dependencies", "wind"};
    char source[WPK_SOURCE] = {0}, target[8] = {0};
    return (version == 1 ? KEYS(table, v1) : KEYS(table, v2)) &&
        string(table, "name", p->name, sizeof p->name, 1) && wpk_package_name(p->name) &&
        string(table, "version", p->version, sizeof p->version, 0) &&
        (!*p->version || wpk_semver_valid(p->version)) &&
        string(table, "sha256", p->digest, sizeof p->digest, 1) &&
        wpk_digest_valid(p->digest) &&
        string(table, "source", source, sizeof source, 1) &&
        (!strncmp(source, "local:sha256:", 13) ? !strcmp(source + 13, p->digest) :
            (version == 2 && wpk_source_valid(source) && strcpy(p->source, source))) &&
        string(table, "target", target, sizeof target, 1) && !strcmp(target, "any") &&
        string(table, "entry", p->entry, sizeof p->entry, 1) && wpk_entry_path(p->entry) &&
        (version == 1 || (parse_deps(table, p) && string(table, "wind", p->wind, sizeof p->wind, 0) &&
            (!*p->wind || (!strchr(p->wind, ':') && wpk_requirement_valid(p->wind)))));
}

static int visit_selection(const WpkSelection *selection, const WpkRequirement *requirement,
                           unsigned char state[WPK_MAX_PACKAGES], unsigned depth) {
    const WpkPackage *p = wpk_selection_find(selection, requirement->name);
    if (!p || !wpk_package_matches(requirement->range, p) || depth > 128) return 0;
    size_t index = (size_t)(p - selection->items);
    if (state[index]) return state[index] == 2;
    state[index] = 1;
    for (size_t i = 0; i < p->ndeps; ++i)
        if (!visit_selection(selection, &p->deps[i], state, depth + 1)) return 0;
    state[index] = 2;
    return 1;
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
    unsigned char state[WPK_MAX_PACKAGES] = {0};
    for (size_t i = 0; i < selection->nroots; ++i)
        if (!visit_selection(selection, &selection->roots[i], state, 0)) return 0;
    for (size_t i = 0; i < count; ++i) if (!state[i]) return 0;
    return 1;
}

static WpkStatus load(WpkSelection *selection, const WpkEnvironment *env, int catalog, WpkError *error) {
    *selection = (WpkSelection){.env = *env};
    toml_table_t *table = NULL;
    WpkStatus status = read_toml(env->lock, &table, error);
    if (status != WPK_OK) return status;
    const char *const flat[] = {"schema", "package"};
    const char *const graph[] = {"schema", "package", "roots", "managed"};
    const toml_array_t *array = toml_array_in(table, "package");
    int count = array ? toml_array_nelem(array) : 0;
    selection->schema = schema(table);
    if (!selection->schema || (catalog && selection->schema != 2) ||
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
        if (!read_roots(selection, table) || !string(table, "managed", selection->managed, sizeof selection->managed, 0) ||
            (*selection->managed && strspn(selection->managed, "0123456789abcdef") != WPK_STORE_ID - 1)) goto invalid;
    }
    toml_free(table);
    return WPK_OK;
invalid:
    toml_free(table);
    wpk_selection_free(selection);
    return wpk_error(error, "Invalid or unsupported wndpkg lock: %s", env->lock);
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

static WpkStatus write_selection(FILE *out, const WpkSelection *selection, int catalog, WpkError *error) {
    if (selection->count > WPK_MAX_PACKAGES) return wpk_error(error, "Too many selected packages");
    int version = catalog ? 2 : selection->schema;
    fprintf(out, "schema = %d\n", version);
    if (version == 2 && !catalog && *selection->managed) fprintf(out, "managed = \"%s\"\n", selection->managed);
    if (version == 2 && !catalog) {
        fputs("\n[roots]\n", out);
        for (size_t i = 0; i < selection->nroots; ++i)
            fprintf(out, "%s = \"%s\"\n", selection->roots[i].name, selection->roots[i].range);
    }
    for (size_t i = 0; i < selection->count; ++i) {
        const WpkPackage *p = &selection->items[i];
        fprintf(out, "\n[[package]]\nname = \"%s\"\n", p->name);
        if (*p->version) fprintf(out, "version = \"%s\"\n", p->version);
        if (*p->source) fprintf(out, "source = \"%s\"\n", p->source);
        else fprintf(out, "source = \"local:sha256:%s\"\n", p->digest);
        fprintf(out, "sha256 = \"%s\"\nentry = \"%s\"\ntarget = \"any\"\n", p->digest, p->entry);
        if (version == 2 && *p->wind) fprintf(out, "wind = \"%s\"\n", p->wind);
        if (version == 2 && p->ndeps) {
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
    return write_selection(out, selection, 0, error);
}

WpkStatus wpk_catalog_write(FILE *out, const WpkSelection *catalog, WpkError *error) {
    return write_selection(out, catalog, 1, error);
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
    if (status == WPK_MISSING) {
        if (!wpk_package_name(default_name)) return wpk_error(error, "Invalid local package name: %s", default_name);
        strcpy(package->name, default_name);
    } else {
        const char *const root_keys[] = {"schema", "package", "dependencies"};
        const char *const package_keys[] = {"name", "version", "type", "entry", "wind"};
        const toml_table_t *p = toml_table_in(table, "package");
        char type[16] = {0};
        int ok = schema(table) == 1 && KEYS(table, root_keys) && p && KEYS(p, package_keys) &&
            parse_deps(table, package) &&
            string(p, "name", package->name, sizeof package->name, 1) && wpk_package_name(package->name) &&
            string(p, "version", package->version, sizeof package->version, 0) &&
            (!*package->version || wpk_semver_valid(package->version)) &&
            string(p, "entry", package->entry, sizeof package->entry, 0) &&
            string(p, "wind", package->wind, sizeof package->wind, 0) &&
            (!*package->wind || (!strchr(package->wind, ':') && wpk_requirement_valid(package->wind))) &&
            string(p, "type", type, sizeof type, 1) && !strcmp(type, "pure");
        toml_free(table);
        if (!ok) return wpk_error(error, "Invalid manifest or unsupported non-Pure package: %s", path);
    }
    if (!*package->entry) snprintf(package->entry, sizeof package->entry, "%s.wnd", package->name);
    return wpk_entry_path(package->entry) ? WPK_OK : wpk_error(error, "Invalid package entry: %s", package->entry);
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
    WpkStatus status = read_toml(path, &table, error);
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
