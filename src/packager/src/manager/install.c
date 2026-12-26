// SPDX-License-Identifier: GPL-3.0-only
#include "wndpkg/manager.h"
#include "internal.h"
#include "remote.h"
#include "build/platform.h"
#include <stdlib.h>
#include <string.h>

static WpkStatus stage_build(const char *root, const char *objects, WpkPackage *package,
                             char digest[WPK_SHA256], WpkError *error) {
    const char *target = wpk_native_target();
    if (!target || package->nartifacts)
        return wpk_error(error, "Expected a source provider without prebuilt archives on a supported target");
    WpkDir dir, lib;
    if (wpk_dir_open(root, &dir, error) != WPK_OK) return WPK_ERROR;
    char scratch[WPK_PATH] = "", output[WPK_PATH] = "";
    FILE *archive = NULL;
    WpkStatus status = wpk_stage_directory(objects, scratch, error);
    if (status == WPK_OK) {
        if (!wpk_join(output, scratch, "archive") || !(archive = wpk_open_new(output)))
            status = wpk_error(error, "Cannot create temporary native archive");
        else {
            status = wpk_run_source_build(root, &package->build, scratch, archive, error);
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
            char name[WPK_NAME];
            if (wpk_shared(package->build.output)) strcpy(name, package->build.output);
            else snprintf(name, sizeof name, "wndpkg-%s.a", target);
            uint64_t copied = 0;
            unsigned char bytes[32];
            status = wpk_snapshot_file(archive, &lib, name, &copied, bytes, error);
            archive = NULL;
            if (status == WPK_OK && !wpk_dir_sync(&lib)) status = wpk_error(error, "Cannot synchronize native archives");
            wpk_dir_close(&lib);
            if (status == WPK_OK) {
                WpkArtifact *artifact = &package->artifacts[package->nartifacts++];
                strcpy(artifact->target, target);
                snprintf(artifact->path, sizeof artifact->path, "lib/%s", name);
                for (size_t i = 0; i < sizeof bytes; ++i) snprintf(artifact->digest + i * 2, 3, "%02x", bytes[i]);
                strcpy(package->build.source, digest);
                strcpy(package->build.target, target);
                if (wpk_shared(name) && strstr(target, "-windows-")) {
                    char path[WPK_PATH], import[WPK_NAME + 3];
                    snprintf(import, sizeof import, "%s.a", name);
                    FILE *second = wpk_join(path, scratch, "import") ? wpk_open_read(path) : NULL;
                    if (!second) status = wpk_error(error, "VM did not return the import archive");
                    else if (wpk_dir_entry(&dir, "lib", &lib, &existing) != WPK_DIR) {
                        fclose(second);
                        status = wpk_error(error, "Cannot open the staged library directory");
                    } else {
                        status = wpk_snapshot_file(second, &lib, import, &copied, bytes, error);
                        if (!wpk_dir_sync(&lib)) status = wpk_error(error, "Cannot synchronize import archive");
                        wpk_dir_close(&lib);
                        if (status == WPK_OK) {
                            artifact = &package->artifacts[package->nartifacts++];
                            strcpy(artifact->target, target);
                            snprintf(artifact->path, sizeof artifact->path, "lib/%s", import);
                            for (size_t i = 0; i < sizeof bytes; i++)
                                snprintf(artifact->digest + 2*i, 3, "%02x", bytes[i]);
                        }
                    }
                }
                if (status == WPK_OK) status = wpk_copy_snapshot(&dir, NULL, digest, error);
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

static int staged_dependency(const char *name, void *context) {
    const WpkPackage *p = context;
    for (size_t i = 0; i < p->nartifacts; ++i)
        if (!strcmp(p->artifacts[i].path + 4, name)) return 1;
    /* Межпакетные связи проверяются по выбранному графу перед активацией. */
    return p->ndeps != 0;
}

WpkStatus wpk_check_package_entries(const char *root, const WpkPackage *package, WpkError *error) {
    char path[WPK_PATH];
    if (*package->entry) {
        WpkStatus status = wpk_source_path(root, package->entry, path, error);
        if (status != WPK_OK)
            return status == WPK_MISSING ? wpk_error(error, "Package entry does not exist: %s", package->entry) : status;
    }
    for (size_t i = 0; i < package->nartifacts; ++i) {
        const WpkArtifact *artifact = &package->artifacts[i];
        FILE *stream;
        WpkStatus status = wpk_artifact_open(root, artifact, path, &stream, error);
        if (status != WPK_OK)
            return status == WPK_MISSING ? wpk_error(error, "Native archive does not exist: %s", artifact->path) : status;
        if (wpk_shared(artifact->path) && !wpk_check_shared(stream, artifact, staged_dependency, (void *)package)) {
            fclose(stream);
            return wpk_error(error, "Invalid shared library or incomplete runtime dependencies: %s", artifact->path);
        }
        int verified = wpk_check_digest(stream, artifact->digest);
        fclose(stream);
        if (!verified) return wpk_error(error, "Native archive SHA-256 mismatch: %s", artifact->path);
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
    if (status == WPK_OK) status = wpk_copy_snapshot(&input, dry_run ? NULL : stage, digest, error);
    wpk_dir_close(&input);
    if (status == WPK_OK && !dry_run) status = wpk_manifest(root, name ? name : wpk_leaf(physical), package, error);
    if (status == WPK_OK && *package->ffi.target) {
        if (*package->build.system && wpk_select_build(root, package, 0, error) != WPK_OK) return WPK_ERROR;
        if (!dry_run) {
            if (*package->build.system) status = stage_build(root, objects, package, digest, error);
            if (status == WPK_OK) status = wpk_prepare_api(root, package, 0, error);
            if (status == WPK_OK && (status = wpk_dir_open(root, &input, error)) == WPK_OK) {
                status = wpk_copy_snapshot(&input, NULL, digest, error);
                wpk_dir_close(&input);
            }
        } else
            status = wpk_prepare_api(root, package, WPK_API_DRY_RUN, error);
    } else if (status == WPK_OK) {
        char manifest[WPK_PATH];
        if (!wpk_join(manifest, root, "wind.toml")) return wpk_error(error, "Manifest path too long");
        if (wpk_kind(manifest) == WPK_ABSENT) {
            char api[WPK_PATH], plan[WPK_PATH];
            if (!wpk_join(api, root, WPK_API_FILE) || !wpk_join(plan, root, "wind.plan.toml"))
                return wpk_error(error, "Prepared interface path too long");
            int has_api = wpk_kind(api) != WPK_ABSENT, has_plan = wpk_kind(plan) != WPK_ABSENT;
            if (has_api != has_plan)
                return wpk_error(error, "Incomplete or ambiguous prepared native package");
            WpkStatus prepared = wpk_read_prepared(root, package, error);
            if (prepared == WPK_ERROR) return WPK_ERROR;
            if (prepared == WPK_OK) {
                FILE *stream;
                if (wpk_api_open(root, package, manifest, &stream, error) != WPK_OK) return WPK_ERROR;
                fclose(stream);
            }
        }
    }
    if (status == WPK_OK) {
        status = wpk_check_package_entries(root, package, error);
    }
    if (status == WPK_OK) strcpy(package->digest, digest);
    if (status == WPK_OK && !dry_run && *package->entry)
        status = validate(package->ndeps || *package->ffi.target ? "--internal-wndpkg-validate-sources-v2" : "--internal-wndpkg-validate-v1",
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
        strcmp(manifest->entry, expected->entry) || strcmp(manifest->ffi.target, expected->ffi.target) ||
        strcmp(manifest->wind, expected->wind) ||
        strcmp(manifest->build.system, expected->build.system) || strcmp(manifest->build.output, expected->build.output) ||
        manifest->ndeps != expected->ndeps) return 0;
    for (size_t i = 0; i < manifest->ndeps; ++i) {
        const WpkRequirement *a = &manifest->deps[i], *b = &expected->deps[i];
        char id[WPK_NAME];
        const char *range = wpk_registry_requirement(b->range, id);
        if (strcmp(a->name, b->name) || !range || (strcmp(a->range, range) && strcmp(a->range, b->range))) return 0;
    }
    return 1;
}

WpkStatus wpk_verify_registry_manifest(const char *root, WpkPackage *expected, WpkError *error) {
    char path[WPK_PATH];
    if (!wpk_join(path, root, "wind.toml")) return wpk_error(error, "Registry manifest path is too long");
    if (wpk_kind(path) == WPK_ABSENT) {
        if (!*expected->ffi.target) return WPK_OK;
        WpkPackage prepared = {0};
        strcpy(prepared.name, expected->name);
        if (*expected->build.system || wpk_read_prepared(root, &prepared, error) != WPK_OK ||
            *prepared.build.system || strcmp(expected->entry, prepared.entry) ||
            (*expected->ffi.plan && strcmp(expected->ffi.plan, prepared.ffi.plan)))
            return wpk_error(error, "Invalid signed native package plan");
        expected->ffi = prepared.ffi;
        expected->nartifacts = prepared.nartifacts;
        memcpy(expected->artifacts, prepared.artifacts, sizeof expected->artifacts);
        return wpk_check_package_entries(root, expected, error);
    }
    if (*expected->ffi.target && !*expected->build.system)
        return wpk_error(error, "Expected a prepared native interface and link plan");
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
    if (status == WPK_OK) status = wpk_copy_snapshot(&input, stage, digest, error);
    wpk_dir_close(&input);
    if (status != WPK_OK) return status;
    if (strcmp(digest, expected->digest)) return wpk_error(error, "Registry snapshot SHA-256 mismatch");
    *installed = *expected;
    if (wpk_verify_registry_manifest(stage, installed, error) != WPK_OK) return WPK_ERROR;
    status = wpk_check_package_entries(stage, installed, error);
    if (status != WPK_OK) return status;
    if (*installed->build.system && !wpk_native_artifact(installed)) {
        if (wpk_select_build(stage, installed, 1, error) != WPK_OK) return WPK_ERROR;
        status = stage_build(stage, objects, installed, digest, error);
        if (status != WPK_OK) return status;
        strcpy(installed->digest, digest);
        status = wpk_check_package_entries(stage, installed, error);
    }
    if (status != WPK_OK) return status;
    if (*installed->build.system) {
        if (wpk_prepare_api(stage, installed, 0, error) != WPK_OK ||
            wpk_dir_open(stage, &input, error) != WPK_OK) return WPK_ERROR;
        status = wpk_copy_snapshot(&input, NULL, installed->digest, error);
        wpk_dir_close(&input);
        if (status != WPK_OK) return status;
    }
    if (!*installed->entry) return WPK_OK;
    strcpy(entry, expected->entry);
    return validate(expected->ndeps || *expected->ffi.target ? "--internal-wndpkg-validate-sources-v2" : "--internal-wndpkg-validate-v1",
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
        }
        wpk_remove(path, 0);
    }
    wpk_remove(stage, 1);
    return status;
}
