// SPDX-License-Identifier: GPL-3.0-only
#include "wndpkg/manager.h"
#include "internal.h"
#include "remote.h"
#include "build/platform.h"
#include <openssl/evp.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#define SNAPSHOT_MAX_BYTES (UINT64_C(256) * 1024 * 1024)

typedef struct {
    EVP_MD_CTX *tree;
    WpkError *error;
    uint64_t bytes;
    size_t entries;
    int bindings;
} Snapshot;

static int names_order(const void *a, const void *b) {
    return wpk_case_order(*(char *const *)a, *(char *const *)b);
}

static int byte_order(const void *a, const void *b) {
    return strcmp(*(char *const *)a, *(char *const *)b);
}

static int excluded(const char *name) {
    return !wpk_case_order(name, ".git") || !wpk_case_order(name, "wind.lock") ||
           !wpk_case_order(name, "wind.lock.guard");
}

static WpkStatus file_digest(Snapshot *s, FILE *in, const WpkDir *destination, const char *name,
                             unsigned char digest[32]) {
    FILE *out = destination ? wpk_dir_write(destination, name) : NULL;
    EVP_MD_CTX *ctx = EVP_MD_CTX_new();
    int ok = in && (!destination || out) && ctx && EVP_DigestInit_ex(ctx, EVP_sha256(), NULL);
    unsigned char buffer[16384];
    while (ok) {
        size_t n = fread(buffer, 1, sizeof buffer, in);
        if (n > SNAPSHOT_MAX_BYTES - s->bytes) { ok = 0; break; }
        s->bytes += n;
        ok = EVP_DigestUpdate(ctx, buffer, n) && (!out || fwrite(buffer, 1, n, out) == n);
        if (n < sizeof buffer) break;
    }
    if (ok) ok = !ferror(in) && EVP_DigestFinal_ex(ctx, digest, NULL) && (!out || wpk_flush(out));
    EVP_MD_CTX_free(ctx);
    if (in) fclose(in);
    if (out && fclose(out)) ok = 0;
    return ok ? WPK_OK : wpk_error(s->error, "Cannot copy or hash snapshot file within limits: %s", name);
}

static int hash_record(EVP_MD_CTX *ctx, int directory, const char *path, const unsigned char digest[32]) {
    size_t n = strlen(path);
    unsigned char prefix[] = {directory ? 'D' : 'F', (unsigned char)(n >> 8), (unsigned char)n};
    return EVP_DigestUpdate(ctx, prefix, sizeof prefix) && EVP_DigestUpdate(ctx, path, n) &&
           (directory || EVP_DigestUpdate(ctx, digest, 32));
}

static WpkStatus walk(Snapshot *s, const WpkDir *source, const WpkDir *destination, const char *relative, int depth) {
    if (depth > WPK_MAX_DEPTH) return wpk_error(s->error, "Snapshot directory depth exceeds the limit");
    WpkNames names;
    if (wpk_dir_list(source, &names, s->error) != WPK_OK) return WPK_ERROR;
    WpkStatus status = WPK_OK;
    if (names.count > 1) qsort(names.items, names.count, sizeof *names.items, names_order);
    for (size_t i = 1; i < names.count; ++i) {
        if (wpk_case_order(names.items[i - 1], names.items[i])) continue;
        status = wpk_error(s->error, "Case-insensitive snapshot path collision: %s", names.items[i]);
        break;
    }
    if (names.count > 1) qsort(names.items, names.count, sizeof *names.items, byte_order);
    for (size_t i = 0; i < names.count && status == WPK_OK; ++i) {
        const char *name = names.items[i];
        if (excluded(name)) continue;
        char key[WPK_PATH];
        if (!wpk_component(name) || !wpk_join(key, relative, name) || ++s->entries > WPK_MAX_ENTRIES) {
            status = wpk_error(s->error, "Invalid path or too many snapshot entries: %s", name);
            break;
        }
        if (!depth && !wpk_case_order(name, "wind.toml") && strcmp(name, "wind.toml")) {
            status = wpk_error(s->error, "Package manifest must be named exactly wind.toml");
            break;
        }
        size_t n = strlen(name);
        if (!s->bindings && n >= 9 && !wpk_case_order(name + n - 9, ".windbind")) {
            status = wpk_error(s->error, "Pure Wind snapshots cannot contain WindBind files");
            break;
        }
        WpkDir from, to;
        FILE *input;
        WpkFileKind kind = wpk_dir_entry(source, name, &from, &input);
        unsigned char digest[32];
        if (kind == WPK_FILE) status = file_digest(s, input, destination, name, digest);
        else if (kind != WPK_DIR)
            status = wpk_error(s->error, "Snapshot entry is not a regular file or directory: %s", key);
        if (status == WPK_OK && !hash_record(s->tree, kind == WPK_DIR, key, digest))
            status = wpk_error(s->error, "Cannot hash snapshot metadata");
        if (kind == WPK_DIR) {
            if (status == WPK_OK) {
                if (destination && !wpk_dir_create(destination, name, &to))
                    status = wpk_error(s->error, "Cannot create staged directory: %s", key);
                else {
                    status = walk(s, &from, destination ? &to : NULL, key, depth + 1);
                    if (destination) wpk_dir_close(&to);
                }
            }
            wpk_dir_close(&from);
        }
    }
    wpk_names_free(&names);
    if (status == WPK_OK && destination && !wpk_dir_sync(destination))
        return wpk_error(s->error, "Cannot synchronize staged snapshot directory: %s", relative);
    return status;
}

static WpkStatus snapshot(const WpkDir *source, const char *destination, char digest[WPK_SHA256],
                          int bindings, WpkError *error) {
    WpkDir dir;
    if (destination && wpk_dir_open(destination, &dir, error) != WPK_OK) return WPK_ERROR;
    Snapshot s = {.tree = EVP_MD_CTX_new(), .error = error, .bindings = bindings};
    const char domain[] = "wndpkg-local-snapshot-v1";
    WpkStatus status;
    if (!s.tree || !EVP_DigestInit_ex(s.tree, EVP_sha256(), NULL) ||
        !EVP_DigestUpdate(s.tree, domain, sizeof domain))
        status = wpk_error(error, "Cannot initialize snapshot SHA-256");
    else status = walk(&s, source, destination ? &dir : NULL, "", 0);
    if (destination) wpk_dir_close(&dir);
    unsigned char bytes[32];
    if (status == WPK_OK && !EVP_DigestFinal_ex(s.tree, bytes, NULL))
        status = wpk_error(error, "Cannot finalize snapshot SHA-256");
    EVP_MD_CTX_free(s.tree);
    if (status == WPK_OK) {
        for (size_t i = 0; i < sizeof bytes; ++i) snprintf(digest + i * 2, 3, "%02x", bytes[i]);
    }
    return status;
}

static WpkStatus stage_build(const char *root, const char *objects, WpkPackage *package,
                             char digest[WPK_SHA256], WpkError *error) {
    const char *target = wpk_native_target();
    if (!target || package->nartifacts == WPK_MAX_ARTIFACTS)
        return wpk_error(error, "No room for a compatible archive or unsupported ABI for native source build");
    WpkDir dir, lib;
    if (wpk_dir_open(root, &dir, error) != WPK_OK) return WPK_ERROR;
    char scratch[WPK_PATH] = "", output[WPK_PATH] = "";
    FILE *archive = NULL;
    WpkStatus status = wpk_stage_directory(objects, scratch, error);
    if (status == WPK_OK) {
        if (!wpk_join(output, scratch, "archive") || !(archive = wpk_open_new(output)))
            status = wpk_error(error, "Cannot create temporary native archive");
        else {
            status = wpk_run_source_build(root, &package->build, archive, error);
            if (fclose(archive) && status == WPK_OK)
                status = wpk_error(error, "Cannot close temporary native archive");
            archive = NULL;
        }
    }
    if (status == WPK_OK && !(archive = wpk_open_read(output)))
        status = wpk_error(error, "Cannot read temporary native archive");
    if (status == WPK_OK) {
        FILE *existing;
        WpkFileKind kind = wpk_dir_entry(&dir, "lib", &lib, &existing);
        if (kind == WPK_FILE) fclose(existing);
        if (kind != WPK_DIR && (kind != WPK_ABSENT || !wpk_dir_create(&dir, "lib", &lib))) {
            status = wpk_error(error, "Cannot create the staged native archive directory");
        } else {
            char name[WPK_TARGET + sizeof "wndpkg-.a"];
            snprintf(name, sizeof name, "wndpkg-%s.a", target);
            Snapshot copy = {.error = error};
            unsigned char bytes[32];
            status = file_digest(&copy, archive, &lib, name, bytes);
            archive = NULL;
            if (status == WPK_OK && !wpk_dir_sync(&lib)) status = wpk_error(error, "Cannot synchronize native archives");
            wpk_dir_close(&lib);
            if (status == WPK_OK) {
                WpkArtifact *artifact = &package->artifacts[package->nartifacts++];
                strcpy(artifact->target, target);
                snprintf(artifact->path, sizeof artifact->path, "lib/%s", name);
                for (size_t i = 0; i < sizeof bytes; ++i) snprintf(artifact->digest + i * 2, 3, "%02x", bytes[i]);
                qsort(package->artifacts, package->nartifacts, sizeof *artifact, wpk_artifact_compare);
                strcpy(package->build.source, digest);
                strcpy(package->build.target, target);
                status = snapshot(&dir, NULL, digest, 1, error);
            }
        }
    }
    if (archive) fclose(archive);
    if (*scratch) wpk_discard_tree(scratch);
    wpk_dir_close(&dir);
    return status;
}

void wpk_discard_tree(const char *root) {
    WpkNames names;
    WpkError unused;
    if (wpk_list(root, &names, &unused) != WPK_OK) return;
    for (size_t i = 0; i < names.count; ++i) {
        char path[WPK_PATH];
        if (!wpk_join(path, root, names.items[i])) continue;
        if (wpk_kind(path) == WPK_DIR) wpk_discard_tree(path);
        else wpk_remove(path, 0);
    }
    wpk_names_free(&names);
    wpk_remove(root, 1);
}

WpkStatus wpk_atomic_write(const char *destination, WpkWrite write, const void *value, WpkError *error) {
    char directory[WPK_PATH], stage[WPK_PATH], path[WPK_PATH], marker[WPK_PATH] = "";
    strcpy(directory, destination);
    if (!wpk_parent(directory)) return wpk_error(error, "Cannot resolve publication directory: %s", destination);
    if (wpk_stage_directory(directory, stage, error) != WPK_OK) return WPK_ERROR;
    WpkStatus status = WPK_ERROR;
    if (write == wpk_write_lock) {
        if (!wpk_join(marker, stage, "activation")) {
            wpk_remove(stage, 1);
            return wpk_error(error, "Activation staging path is too long");
        }
        FILE *record = wpk_open_new(marker);
        int ok = record && fputs(destination, record) != EOF && wpk_flush(record);
        if (record && fclose(record)) ok = 0;
        if (!ok) {
            if (*marker) wpk_remove(marker, 0);
            wpk_remove(stage, 1);
            return wpk_error(error, "Cannot record staged activation: %s", destination);
        }
    }
    if (!wpk_join(path, stage, "lock")) wpk_error(error, "Lock staging path is too long");
    else {
        FILE *out = wpk_open_new(path);
        if (!out) wpk_error(error, "Cannot create staged lock");
        else {
            status = write(out, value, error);
            int ok = status == WPK_OK && wpk_flush(out);
            if ((fclose(out) || !ok) && status == WPK_OK) status = wpk_error(error, "Cannot write staged lock");
            if (status == WPK_OK && !wpk_sync_directory(stage))
                status = wpk_error(error, "Cannot synchronize staged lock directory");
            if (status == WPK_OK && !wpk_publish(path, destination, 1))
                status = wpk_error(error, "Cannot publish lock: %s", destination);
            else if (status == WPK_OK && !wpk_sync_directory(directory))
                status = wpk_error(error, "Lock was published but could not be synchronized: %s", destination);
            wpk_remove(path, 0);
        }
    }
    if (*marker) wpk_remove(marker, 0);
    wpk_remove(stage, 1);
    return status;
}

static int nested_in(const char *path, const char *root, const WpkDir *source) {
    char parent[WPK_PATH];
    strcpy(parent, path);
    do {
        if (wpk_path_equal(parent, root)) return 1;
        WpkDir dir;
        WpkError unused;
        if (wpk_dir_open(parent, &dir, &unused) == WPK_OK) {
            int same = wpk_dir_same(&dir, source);
            wpk_dir_close(&dir);
            if (same) return 1;
        }
    } while (wpk_parent(parent));
    return 0;
}

WpkStatus wpk_publish_source(const char *store, const char *objects, const char *stage,
                             const WpkPackage *package, WpkError *error) {
    char object[WPK_PATH];
    if (wpk_object_path(store, package->digest, object, error) != WPK_OK) return WPK_ERROR;
    if (wpk_kind(object) == WPK_ABSENT) {
        if (!wpk_publish(stage, object, 0)) return wpk_error(error, "Cannot publish snapshot: %s", object);
    } else if (wpk_verify_snapshot(object, package->digest, error) != WPK_OK) return WPK_ERROR;
    if (!wpk_sync_directory(objects)) return wpk_error(error, "Cannot synchronize snapshot store: %s", objects);
    return WPK_OK;
}

WpkStatus wpk_verify_snapshot(const char *path, const char *expected, WpkError *error) {
    char digest[WPK_SHA256];
    WpkDir dir;
    if (wpk_dir_open(path, &dir, error) != WPK_OK) return WPK_ERROR;
    WpkStatus status = snapshot(&dir, NULL, digest, 1, error);
    wpk_dir_close(&dir);
    if (status != WPK_OK) return status;
    if (strcmp(digest, expected)) return wpk_error(error, "Stored snapshot has different contents: %s", path);
    return WPK_OK;
}

WpkStatus wpk_wind_path(char wind[WPK_PATH], WpkError *error) {
    char executable[WIND_PATH_CAP];
    if (!wind_executable_path(executable) || !wpk_parent(executable) ||
        !wpk_join(wind, executable,
#ifdef _WIN32
                  "wind.exe"
#else
                  "wind"
#endif
        ) || wpk_kind(wind) != WPK_FILE)
        return wpk_error(error, "Cannot find a compatible Wind executable next to wndpkg");
    return WPK_OK;
}

static WpkStatus validate(char *mode, char *first, char *second, WpkError *error) {
    char wind[WPK_PATH];
    if (wpk_wind_path(wind, error) != WPK_OK) return WPK_ERROR;
    char *args[] = {wind, mode, first, second, NULL};
    if (wind_spawn(args, NULL, 0) != 0)
        return wpk_error(error, "Wind rejected the staged package");
    return WPK_OK;
}

WpkStatus wpk_prepare_source(const char *path, const char *store, char source[WPK_PATH], WpkError *error) {
    WpkDir dir;
    if (wpk_dir_open(path, &dir, error) != WPK_OK) return WPK_ERROR;
    char physical[WPK_PATH];
    WpkStatus status = wpk_fullpath(path, physical, error);
    if (status == WPK_OK && nested_in(store, physical, &dir))
        status = wpk_error(error, "Package store must be outside the source directory");
    if (status == WPK_OK) {
        if (strlen(path) >= WPK_PATH) status = wpk_error(error, "Source path is too long");
        else strcpy(source, path);
    }
    wpk_dir_close(&dir);
    return status;
}

WpkStatus wpk_check_package_entries(const char *root, const WpkPackage *package, WpkError *error) {
    char path[WPK_PATH];
    if (*package->entry) {
        WpkStatus status = wpk_source_path(root, package->entry, path, error);
        if (status != WPK_OK)
            return status == WPK_MISSING ? wpk_error(error, "Package entry does not exist: %s", package->entry) : status;
    }
    if (*package->binding) {
        FILE *stream;
        WpkStatus status = wpk_binding_open(root, package->binding, path, &stream, error);
        if (status != WPK_OK)
            return status == WPK_MISSING ? wpk_error(error, "Binding entry does not exist: %s", package->binding) : status;
        fclose(stream);
        if (!package->nartifacts && !*package->build.system) {
            if (!wpk_join(path, root, "lib")) return wpk_error(error, "Native package path is too long");
            if (wpk_kind(path) != WPK_ABSENT)
                return wpk_error(error, "Native package 'lib' directory requires artifact metadata or a build recipe");
        }
    }
    for (size_t i = 0; i < package->nartifacts; ++i) {
        const WpkArtifact *artifact = &package->artifacts[i];
        FILE *stream;
        WpkStatus status = wpk_artifact_open(root, artifact, path, &stream, error);
        if (status != WPK_OK)
            return status == WPK_MISSING ? wpk_error(error, "Native archive does not exist: %s", artifact->path) : status;
        Snapshot snapshot = {.error = error};
        unsigned char bytes[32];
        char digest[WPK_SHA256];
        if (file_digest(&snapshot, stream, NULL, artifact->path, bytes) != WPK_OK) return WPK_ERROR;
        for (size_t j = 0; j < sizeof bytes; ++j) snprintf(digest + j * 2, 3, "%02x", bytes[j]);
        if (strcmp(digest, artifact->digest)) return wpk_error(error, "Native archive SHA-256 mismatch: %s", artifact->path);
    }
    return WPK_OK;
}

static WpkStatus stage_local(const char *source, const char *objects, char stage[WPK_PATH],
                             WpkPackage *package, int dry_run, const char *name, WpkError *error) {
    WpkDir input;
    if (wpk_dir_open(source, &input, error) != WPK_OK) return WPK_ERROR;
    char physical[WPK_PATH];
    WpkStatus status = wpk_fullpath(source, physical, error);
    if (status == WPK_OK) {
        WpkDir resolved;
        status = wpk_dir_open(physical, &resolved, error);
        if (status == WPK_OK) {
            if (!wpk_dir_same(&input, &resolved)) status = wpk_error(error, "Source directory changed: %s", source);
            wpk_dir_close(&resolved);
        }
    }
    if (status == WPK_OK && nested_in(objects, physical, &input))
        status = wpk_error(error, "Package store must be outside the source directory");
    if (status == WPK_OK && !dry_run) status = wpk_stage_directory(objects, stage, error);
    const char *root = dry_run ? source : stage;
    char digest[WPK_SHA256];
    if (status == WPK_OK)
        status = wpk_manifest_open(&input, root, name ? name : wpk_leaf(physical), package, error);
    int bindings = status == WPK_OK && *package->binding;
    if (status == WPK_OK) status = snapshot(&input, dry_run ? NULL : stage, digest, bindings, error);
    wpk_dir_close(&input);
    if (status == WPK_OK && !dry_run) status = wpk_manifest(root, name ? name : wpk_leaf(physical), package, error);
    if (status == WPK_OK) {
        if (bindings != (*package->binding != '\0'))
            return wpk_error(error, "Package type changed while preparing the snapshot");
        status = wpk_check_package_entries(root, package, error);
        if (status == WPK_OK && !dry_run && *package->build.system && !wpk_native_artifact(package)) {
            status = stage_build(root, objects, package, digest, error);
            if (status == WPK_OK) status = wpk_check_package_entries(root, package, error);
        }
    }
    if (status == WPK_OK) strcpy(package->digest, digest);
    if (status == WPK_OK && !dry_run && !bindings)
        status = validate(package->ndeps ? "--internal-wndpkg-validate-sources-v2" : "--internal-wndpkg-validate-v1",
                          stage, package->entry, error);
    return status;
}

WpkStatus wpk_stage_source(const char *source, const char *objects, char stage[WPK_PATH],
                           WpkPackage *package, int dry_run, WpkError *error) {
    return stage_local(source, objects, stage, package, dry_run, NULL, error);
}

WpkStatus wpk_stage_git(const char *tree, const char *url, const char *objects, char stage[WPK_PATH],
                        WpkPackage *package, WpkError *error) {
    char name[WPK_REMOTE_URL];
    const char *leaf = strrchr(url, '/');
    strcpy(name, leaf ? leaf + 1 : url);
    size_t n = strlen(name);
    if (n > 4 && !strcmp(name + n - 4, ".git")) name[n - 4] = '\0';
    return stage_local(tree, objects, stage, package, 0, name, error);
}

static int same_manifest(const WpkPackage *manifest, const WpkPackage *expected) {
    if (strcmp(manifest->name, expected->name) ||
        (*manifest->version && strcmp(manifest->version, expected->version)) ||
        strcmp(manifest->entry, expected->entry) || strcmp(manifest->binding, expected->binding) ||
        strcmp(manifest->wind, expected->wind) ||
        strcmp(manifest->build.system, expected->build.system) || strcmp(manifest->build.output, expected->build.output) ||
        manifest->ndeps != expected->ndeps ||
        manifest->nartifacts + (*expected->build.source != '\0') != expected->nartifacts) return 0;
    size_t i = 0;
    for (size_t j = 0; j < expected->nartifacts; ++j) {
        const WpkArtifact *b = &expected->artifacts[j];
        if (!strcmp(b->target, expected->build.target)) continue;
        if (i >= manifest->nartifacts) return 0;
        const WpkArtifact *a = &manifest->artifacts[i++];
        if (strcmp(a->target, b->target) || strcmp(a->path, b->path) || strcmp(a->digest, b->digest)) return 0;
    }
    if (i != manifest->nartifacts) return 0;
    for (size_t i = 0; i < manifest->ndeps; ++i) {
        const WpkRequirement *a = &manifest->deps[i], *b = &expected->deps[i];
        char id[WPK_NAME];
        const char *range = wpk_registry_requirement(b->range, id);
        if (strcmp(a->name, b->name) || !range || (strcmp(a->range, range) && strcmp(a->range, b->range))) return 0;
    }
    return 1;
}

WpkStatus wpk_verify_registry_manifest(const char *root, const WpkPackage *expected, WpkError *error) {
    char path[WPK_PATH];
    if (!wpk_join(path, root, "wind.toml")) return wpk_error(error, "Registry manifest path is too long");
    if (wpk_kind(path) == WPK_ABSENT) return WPK_OK;
    WpkPackage manifest;
    if (wpk_manifest(root, expected->name, &manifest, error) != WPK_OK) return WPK_ERROR;
    return same_manifest(&manifest, expected) ? WPK_OK :
        wpk_error(error, "Package manifest conflicts with the signed registry metadata");
}

WpkStatus wpk_stage_registry(const char *source, const char *objects, char stage[WPK_PATH],
                              const WpkPackage *expected, WpkPackage *installed, WpkError *error) {
    WpkDir input;
    if (wpk_dir_open(source, &input, error) != WPK_OK) return WPK_ERROR;
    WpkStatus status = wpk_stage_directory(objects, stage, error);
    char digest[WPK_SHA256], entry[WPK_PATH];
    if (status == WPK_OK) status = snapshot(&input, stage, digest, *expected->binding != 0, error);
    wpk_dir_close(&input);
    if (status != WPK_OK) return status;
    if (strcmp(digest, expected->digest)) return wpk_error(error, "Registry snapshot SHA-256 mismatch");
    if (wpk_verify_registry_manifest(stage, expected, error) != WPK_OK) return WPK_ERROR;
    *installed = *expected;
    status = wpk_check_package_entries(stage, installed, error);
    if (status != WPK_OK) return status;
    if (*installed->build.system && !wpk_native_artifact(installed)) {
        status = stage_build(stage, objects, installed, digest, error);
        if (status != WPK_OK) return status;
        strcpy(installed->digest, digest);
        status = wpk_check_package_entries(stage, installed, error);
    }
    if (status != WPK_OK || *expected->binding) return status;
    strcpy(entry, expected->entry);
    return validate(expected->ndeps ? "--internal-wndpkg-validate-sources-v2" : "--internal-wndpkg-validate-v1",
                    stage, entry, error);
}

WpkStatus wpk_validate_plan(const WpkSelection *selection, WpkError *error) {
    if (!selection->count) return WPK_OK;
    char stage[WPK_PATH], path[WPK_PATH], store[WPK_PATH];
    strcpy(store, selection->env.store);
    if (wpk_stage_directory(store, stage, error) != WPK_OK) return WPK_ERROR;
    WpkStatus status = WPK_ERROR;
    if (!wpk_join(path, stage, "plan")) wpk_error(error, "Validation path is too long");
    else {
        FILE *out = wpk_open_new(path);
        if (!out) wpk_error(error, "Cannot create validation plan");
        else {
            status = wpk_selection_write(out, selection, error);
            if (fclose(out) && status == WPK_OK) status = wpk_error(error, "Cannot write validation plan");
            if (status == WPK_OK) status = validate("--internal-wndpkg-validate-plan-v2", store, path, error);
            for (size_t i = 0; i < selection->count && status == WPK_OK; ++i) {
                const WpkPackage *package = &selection->items[i];
                if (!*package->binding || package->nartifacts) continue;
                char root[WPK_PATH];
                status = wpk_package_root(selection, package, root, error);
                if (status == WPK_OK) status = wpk_check_system_binding(root, package, stage, error);
            }
        }
        wpk_remove(path, 0);
    }
    wpk_remove(stage, 1);
    return status;
}
