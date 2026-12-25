// SPDX-License-Identifier: GPL-3.0-only
#ifndef _WIN32
#define _POSIX_C_SOURCE 200809L
#endif
#include "internal.h"
#include <openssl/rand.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#ifdef _WIN32
#include <io.h>
#else
#include <unistd.h>
#endif

typedef struct { char digest[WPK_SHA256]; uint64_t bytes; } Object;
typedef struct { Object *items; size_t count; } Objects;

static WpkStatus text(FILE *file, const void *value, WpkError *error) {
    return fputs(value, file) == EOF ? wpk_error(error, "Cannot write store metadata") : WPK_OK;
}

static WpkStatus registrations(FILE *file, const void *value, WpkError *error) {
    const WpkNames *names = value;
    for (size_t i = 0; i < names->count; ++i)
        if (fprintf(file, "%s\n", names->items[i]) < 0) return wpk_error(error, "Cannot write registrations");
    return WPK_OK;
}

static WpkStatus store_lock(const char *store, int writer, WpkLock *lock, WpkError *error) {
    char guard[WPK_PATH];
    if (!wpk_join(guard, store, ".install.lock")) return wpk_error(error, "Store lock path is too long");
    return writer ? wpk_lock(guard, lock, error) : wpk_lock_read(guard, lock, error);
}

static WpkStatus init_store(const char *store, int dry_run, WpkError *error) {
    char path[WPK_PATH], registry[WPK_PATH], id[WPK_STORE_ID + 1];
    if (!wpk_join(path, store, ".managed-v1") || !wpk_join(registry, store, ".registered-locks"))
        return wpk_error(error, "Managed store path is too long");
    WpkStatus status = wpk_managed_id(store, id, error);
    if (status == WPK_OK) return WPK_OK;
    if (status == WPK_ERROR) return status;
    if (wpk_kind(store) != WPK_ABSENT) {
        WpkNames names;
        if (wpk_list(store, &names, error) != WPK_OK) return WPK_ERROR;
        int empty = 1;
        for (size_t i = 0; i < names.count; ++i)
            if (strcmp(names.items[i], ".install.lock") && strcmp(names.items[i], ".registered-locks")) empty = 0;
        wpk_names_free(&names);
        if (!empty) return wpk_error(error, "A managed store must start in a new or empty directory");
    }
    if (dry_run) return WPK_OK;
    unsigned char bytes[(WPK_STORE_ID - 1) / 2];
    if (!RAND_bytes(bytes, sizeof bytes)) return wpk_error(error, "Cannot generate managed store identity");
    for (size_t i = 0; i < sizeof bytes; ++i) snprintf(id + i * 2, 3, "%02x", bytes[i]);
    id[WPK_STORE_ID - 1] = '\n';
    id[WPK_STORE_ID] = '\0';
    if (wpk_atomic_write(registry, text, "", error) != WPK_OK) return WPK_ERROR;
    return wpk_atomic_write(path, text, id, error);
}

WpkStatus wpk_store_init(const WpkEnvironment *env, int dry_run, WpkError *error) {
    WpkStatus status;
    if (dry_run) status = init_store(env->store, 1, error);
    else {
        WpkLock lock;
        if (wpk_mkdirs(env->store, error) != WPK_OK || store_lock(env->store, 1, &lock, error) != WPK_OK)
            return WPK_ERROR;
        status = init_store(env->store, 0, error);
        wpk_unlock(&lock);
    }
    if (status == WPK_OK) printf("%s: %s\n", dry_run ? "Would initialize managed store" : "Managed store", env->store);
    return status;
}

static WpkStatus register_lock(const WpkEnvironment *env, int dry_run, const char *id, WpkError *error) {
    WpkNames names;
    if (wpk_registered_locks(env->store, &names, error) != WPK_OK) return WPK_ERROR;
    WpkSelection selection;
    WpkStatus status = wpk_selection_load(&selection, env, error);
    if (status == WPK_ERROR) goto done;
    if (selection.multi) {
        status = wpk_error(error, "Combined locks cannot be registered in a managed store");
        goto done;
    }
    if (*selection.managed && strcmp(selection.managed, id)) {
        status = wpk_error(error, "Environment belongs to another managed store");
        goto done;
    }
    for (size_t i = 0; i < selection.count; ++i) {
        char path[WPK_PATH];
        status = wpk_package_root(&selection, &selection.items[i], path, error);
        if (status != WPK_OK) goto done;
    }
    if (!dry_run && !wpk_registered(&names, env->lock)) {
        char registry[WPK_PATH];
        if (!wpk_join(registry, env->store, ".registered-locks")) {
            status = wpk_error(error, "Registration path is too long");
            goto done;
        }
        if (names.count == WPK_MAX_PACKAGES || strpbrk(env->lock, "\r\n")) {
            status = wpk_error(error, "Invalid lock path or too many registered locks");
            goto done;
        }
        char **next = realloc(names.items, (names.count + 1) * sizeof *next);
        if (next) names.items = next;
        char *path = next ? malloc(strlen(env->lock) + 1) : NULL;
        if (!path) {
            status = wpk_error(error, "Cannot allocate registration");
            goto done;
        }
        strcpy(path, env->lock);
        names.items[names.count++] = path;
        status = wpk_atomic_write(registry, registrations, &names, error);
        if (status != WPK_OK) goto done;
    }
    status = WPK_OK;
    if (!dry_run && strcmp(selection.managed, id)) {
        strcpy(selection.managed, id);
        selection.schema = 2;
        status = wpk_atomic_write(env->lock, wpk_write_lock, &selection, error);
    }
    if (status == WPK_OK) printf("%s: %s\n", dry_run ? "Would register lock" : "Registered lock", env->lock);
done:
    wpk_selection_free(&selection);
    wpk_names_free(&names);
    return status;
}

WpkStatus wpk_store_register(const WpkEnvironment *env, int dry_run, WpkError *error) {
    char id[WPK_STORE_ID], directory[WPK_PATH], guard[WPK_PATH];
    WpkStatus status = wpk_managed_id(env->store, id, error);
    if (status != WPK_OK) return status == WPK_MISSING ? wpk_error(error, "Store is not managed") : status;
    strcpy(directory, env->lock);
    int n = snprintf(guard, sizeof guard, "%s.guard", env->lock);
    if (!wpk_parent(directory) || n < 0 || n >= (int)sizeof guard)
        return wpk_error(error, "Registration path is too long");
    WpkLock store, context;
    if (store_lock(env->store, !dry_run, &store, error) != WPK_OK) return WPK_ERROR;
    if (dry_run) status = register_lock(env, 1, id, error);
    else if (wpk_mkdirs(directory, error) != WPK_OK || wpk_lock(guard, &context, error) != WPK_OK)
        status = WPK_ERROR;
    else {
        status = register_lock(env, 0, id, error);
        wpk_unlock(&context);
    }
    wpk_unlock(&store);
    return status;
}

static WpkStatus unregister_lock(const WpkEnvironment *env, const char *path, int dry_run, WpkError *error) {
    char registry[WPK_PATH];
    if (!wpk_join(registry, env->store, ".registered-locks")) return wpk_error(error, "Registration path is too long");
    WpkNames names;
    if (wpk_registered_locks(env->store, &names, error) != WPK_OK) return WPK_ERROR;
    size_t index = 0;
    while (index < names.count && !wpk_path_equal(names.items[index], path)) ++index;
    WpkStatus status = WPK_OK;
    if (index == names.count) status = wpk_error(error, "Lock path is not registered: %s", path);
    else if (!dry_run) {
        free(names.items[index]);
        --names.count;
        for (size_t i = index; i < names.count; ++i) names.items[i] = names.items[i + 1];
        status = wpk_atomic_write(registry, registrations, &names, error);
    }
    if (status == WPK_OK) printf("%s: %s\n", dry_run ? "Would unregister lock" : "Unregistered lock", path);
    wpk_names_free(&names);
    return status;
}

WpkStatus wpk_store_unregister(const WpkEnvironment *env, const char *path, int dry_run, WpkError *error) {
    char id[WPK_STORE_ID];
    WpkStatus status = wpk_managed_id(env->store, id, error);
    if (status != WPK_OK) return status == WPK_MISSING ? wpk_error(error, "Store is not managed") : status;
    if (path && !wpk_absolute(path)) return wpk_error(error, "Use the registered absolute lock path");
    WpkLock store;
    if (store_lock(env->store, !dry_run, &store, error) != WPK_OK) return WPK_ERROR;
    status = unregister_lock(env, path ? path : env->lock, dry_run, error);
    wpk_unlock(&store);
    return status;
}

static WpkStatus used_objects(const WpkEnvironment *env, const char *id, Objects *objects, WpkError *error) {
    WpkNames names;
    if (wpk_registered_locks(env->store, &names, error) != WPK_OK) return WPK_ERROR;
    WpkStatus status = WPK_OK;
    for (size_t i = 0; i < names.count && status == WPK_OK; ++i) {
        WpkEnvironment origin = *env;
        strcpy(origin.lock, names.items[i]);
        WpkSelection selection;
        status = wpk_selection_load(&selection, &origin, error);
        if (status != WPK_OK || strcmp(selection.managed, id))
            status = wpk_error(error, "GC cannot verify the registered lock: %s", origin.lock);
        for (size_t j = 0; j < selection.count && status == WPK_OK; ++j) {
            char root[WPK_PATH];
            status = wpk_package_root(&selection, &selection.items[j], root, error);
            for (size_t k = 0; k < objects->count; ++k)
                if (!strcmp(objects->items[k].digest, selection.items[j].digest))
                    objects->items[k].digest[0] = '\0';
        }
        wpk_selection_free(&selection);
    }
    wpk_names_free(&names);
    return status;
}

static int size_of(const WpkDir *dir, unsigned depth, uint64_t *size, size_t *count, WpkError *error) {
    if (depth > WPK_MAX_DEPTH) return 0;
    WpkNames names;
    if (wpk_dir_list(dir, &names, error) != WPK_OK) return 0;
    int ok = 1;
    for (size_t i = 0; ok && i < names.count; ++i) {
        if (++*count > WPK_MAX_ENTRIES) { ok = 0; break; }
        WpkDir child;
        FILE *file;
        WpkFileKind kind = wpk_dir_entry(dir, names.items[i], &child, &file);
        if (kind == WPK_DIR) {
            ok = size_of(&child, depth + 1, size, count, error);
            wpk_dir_close(&child);
        } else if (kind == WPK_FILE) {
            long length = fseek(file, 0, SEEK_END) == 0 ? ftell(file) : -1;
            ok = length >= 0 && (uint64_t)length <= UINT64_MAX - *size;
            if (ok) *size += (uint64_t)length;
            fclose(file);
        } else ok = 0;
    }
    wpk_names_free(&names);
    return ok;
}

static int object_order(const void *a, const void *b) {
    return strcmp(((const Object *)a)->digest, ((const Object *)b)->digest);
}

static WpkStatus scan(const WpkEnvironment *env, Objects *objects, WpkError *error) {
    *objects = (Objects){0};
    char id[WPK_STORE_ID], directory[WPK_PATH];
    WpkStatus status = wpk_managed_id(env->store, id, error);
    if (status == WPK_MISSING) return wpk_error(error, "GC will not delete objects from an unmanaged store");
    if (status != WPK_OK) return status;
    if (!wpk_join(directory, env->store, "objects/sha256")) return wpk_error(error, "Object path is too long");
    WpkNames names = {0};
    if (wpk_kind(directory) != WPK_ABSENT && wpk_list(directory, &names, error) != WPK_OK)
        return WPK_ERROR;
    if (names.count) objects->items = calloc(names.count, sizeof *objects->items);
    if (names.count && !objects->items) status = wpk_error(error, "Cannot allocate the GC candidate list");
    for (size_t i = 0; i < names.count && status == WPK_OK; ++i)
        if (wpk_digest_valid(names.items[i])) strcpy(objects->items[objects->count++].digest, names.items[i]);
    wpk_names_free(&names);
    if (status != WPK_OK || (status = used_objects(env, id, objects, error)) != WPK_OK) return status;
    size_t kept = 0;
    for (size_t i = 0; i < objects->count; ++i) {
        Object *item = &objects->items[i];
        if (!*item->digest) continue;
        char path[WPK_PATH];
        WpkDir dir;
        if (!wpk_join(path, directory, item->digest) || wpk_dir_open(path, &dir, error) != WPK_OK)
            return wpk_error(error, "Cannot verify GC candidate: %s", item->digest);
        size_t count = 0;
        int ok = size_of(&dir, 0, &item->bytes, &count, error);
        wpk_dir_close(&dir);
        if (!ok) return wpk_error(error, "Cannot verify GC candidate contents: %s", item->digest);
        if (wpk_verify_snapshot(path, item->digest, error) != WPK_OK) return WPK_ERROR;
        objects->items[kept++] = *item;
    }
    objects->count = kept;
    if (kept > 1) qsort(objects->items, kept, sizeof *objects->items, object_order);
    return WPK_OK;
}

static int same_candidates(const Objects *a, const Objects *b) {
    if (a->count != b->count) return 0;
    for (size_t i = 0; i < a->count; ++i)
        if (strcmp(a->items[i].digest, b->items[i].digest) || a->items[i].bytes != b->items[i].bytes) return 0;
    return 1;
}

static WpkStatus remove_objects(const WpkEnvironment *env, const Objects *objects, WpkError *error) {
    WpkEnvironment catalog_env = *env;
    char directory[WPK_PATH];
    if (!wpk_join(catalog_env.lock, env->store, "catalog.toml") ||
        !wpk_join(directory, env->store, "objects/sha256"))
        return wpk_error(error, "Object path is too long");
    WpkSelection catalog;
    WpkStatus status = wpk_catalog_load(&catalog, &catalog_env, error);
    if (status == WPK_ERROR) return status;
    size_t kept = 0;
    for (size_t i = 0; i < catalog.count; ++i) {
        int remove = 0;
        for (size_t j = 0; j < objects->count; ++j)
            if (!strcmp(catalog.items[i].digest, objects->items[j].digest)) remove = 1;
        if (!remove) catalog.items[kept++] = catalog.items[i];
    }
    if (kept != catalog.count) {
        catalog.count = kept;
        status = wpk_atomic_write(catalog_env.lock, wpk_write_catalog, &catalog, error);
    }
    wpk_selection_free(&catalog);
    if (status == WPK_ERROR) return status;
    for (size_t i = 0; i < objects->count; ++i) {
        char path[WPK_PATH], trash[WPK_PATH], moved[WPK_PATH];
        if (!wpk_join(path, directory, objects->items[i].digest) ||
            wpk_stage_directory(directory, trash, error) != WPK_OK) return WPK_ERROR;
        if (!wpk_join(moved, trash, "object") || !wpk_publish(path, moved, 0)) {
            wpk_remove(trash, 1);
            return wpk_error(error, "Cannot move unused object out of the store: %s", path);
        }
        if (!wpk_sync_directory(trash) || !wpk_sync_directory(directory))
            return wpk_error(error, "GC moved an unused object but could not synchronize its removal: %s", path);
        wpk_discard_tree(trash);
        if (wpk_kind(trash) != WPK_ABSENT) return wpk_error(error, "Cannot remove unused object staging: %s", trash);
        printf("Removed local:sha256:%s\n", objects->items[i].digest);
    }
    return wpk_sync_directory(directory) ? WPK_OK : wpk_error(error, "Cannot synchronize the object directory");
}

static int confirm(const char *message, const char *expected) {
    char line[32];
    fputs(message, stdout);
    fflush(stdout);
    return fgets(line, sizeof line, stdin) && !strcmp(line, expected);
}

WpkStatus wpk_gc(const WpkEnvironment *env, int dry_run, WpkError *error) {
    char id[WPK_STORE_ID];
    WpkStatus status = wpk_managed_id(env->store, id, error);
    if (status == WPK_MISSING) return wpk_error(error, "GC will not delete objects from an unmanaged store");
    if (status != WPK_OK) return status;
    for (;;) {
        WpkLock lock;
        if (store_lock(env->store, 0, &lock, error) != WPK_OK) return WPK_ERROR;
        Objects preview;
        status = scan(env, &preview, error);
        wpk_unlock(&lock);
        if (status != WPK_OK) { free(preview.items); return status; }
        for (size_t i = 0; i < preview.count; ++i)
            printf("Unused local:sha256:%s (%llu bytes)\n", preview.items[i].digest,
                   (unsigned long long)preview.items[i].bytes);
        if (!preview.count || dry_run) {
            puts(preview.count ? "Dry run: no changes made" : "No unused objects");
            free(preview.items);
            return WPK_OK;
        }
#ifdef _WIN32
        int interactive = _isatty(_fileno(stdin)) && _isatty(_fileno(stdout));
#else
        int interactive = isatty(fileno(stdin)) && isatty(fileno(stdout));
#endif
        if (!interactive || !confirm("Review complete; continue? [y/N] ", "y\n") ||
            !confirm("Type DELETE to remove these objects: ", "DELETE\n")) {
            puts("GC cancelled; no objects removed");
            free(preview.items);
            return WPK_OK;
        }
        if (store_lock(env->store, 1, &lock, error) != WPK_OK) { free(preview.items); return WPK_ERROR; }
        Objects current;
        status = scan(env, &current, error);
        int changed = status == WPK_OK && !same_candidates(&preview, &current);
        if (status == WPK_OK && !changed) status = remove_objects(env, &current, error);
        wpk_unlock(&lock);
        free(preview.items);
        free(current.items);
        if (!changed) return status;
        puts("GC candidates changed; review and confirm the new list");
    }
}

static int abandoned_stage(const char *name) {
    if (strncmp(name, ".stage-", 7)) return 0;
    const char *pid = name + 7;
    const char *suffix = pid + strspn(pid, "0123456789");
    return suffix != pid && *suffix == '-' && suffix[1] &&
           strspn(suffix + 1, "0123456789") == strlen(suffix + 1);
}

static int activation_stage(const char *stage, const char *destination) {
    char bytes[WPK_PATH];
    WpkDir dir, child;
    WpkError unused;
    if (wpk_dir_open(stage, &dir, &unused) != WPK_OK) return destination ? 0 : 1;
    FILE *file;
    WpkFileKind kind = wpk_dir_entry(&dir, "activation", &child, &file);
    if (kind == WPK_DIR) wpk_dir_close(&child);
    wpk_dir_close(&dir);
    if (!file) return !destination && kind != WPK_ABSENT;
    size_t n = fread(bytes, 1, sizeof bytes, file);
    int ok = !destination || (!ferror(file) && n == strlen(destination) && !memcmp(bytes, destination, n));
    fclose(file);
    return ok;
}

static WpkStatus recover_directory(const char *directory, const char *destination, int dry_run, WpkError *error) {
    if (wpk_kind(directory) == WPK_ABSENT) return WPK_OK;
    WpkNames names;
    if (wpk_list(directory, &names, error) != WPK_OK) return WPK_ERROR;
    WpkStatus status = WPK_OK;
    for (size_t i = 0; i < names.count && status == WPK_OK; ++i) {
        char path[WPK_PATH];
        if (!abandoned_stage(names.items[i])) continue;
        if (!wpk_join(path, directory, names.items[i])) {
            status = wpk_error(error, "Unsafe staging entry in %s", directory);
            break;
        }
        if (destination ? !activation_stage(path, destination) : activation_stage(path, NULL)) continue;
        if (wpk_kind(path) != WPK_DIR) {
            status = wpk_error(error, "Unsafe staging entry in %s", directory);
            break;
        }
        if (!dry_run) wpk_discard_tree(path);
        if (!dry_run && wpk_kind(path) != WPK_ABSENT)
            status = wpk_error(error, "Cannot remove interrupted staging directory: %s", path);
        else printf("%s interrupted staging directory: %s\n", dry_run ? "Would remove" : "Removed", path);
    }
    wpk_names_free(&names);
    if (status == WPK_OK && !dry_run && !wpk_sync_directory(directory))
        return wpk_error(error, "Cannot synchronize recovered directory: %s", directory);
    return status;
}

WpkStatus wpk_recover_store(const WpkEnvironment *env, int dry_run, WpkError *error) {
    char guard[WPK_PATH], directory[WPK_PATH], downloads[WPK_PATH], project[WPK_PATH], project_guard[WPK_PATH];
    strcpy(project, env->lock);
    int n = snprintf(project_guard, sizeof project_guard, "%s.guard", env->lock);
    if (!wpk_join(guard, env->store, ".install.lock") || !wpk_join(directory, env->store, "objects/sha256") ||
        !wpk_join(downloads, env->store, "downloads/sha256"))
        return wpk_error(error, "Store recovery path is too long");
    if (!wpk_parent(project) || n < 0 || n >= (int)sizeof project_guard)
        return wpk_error(error, "Activation recovery path is too long");
    if (wpk_kind(guard) == WPK_ABSENT) return wpk_error(error, "No existing store guard for recovery");
    WpkLock lock;
    if (store_lock(env->store, !dry_run, &lock, error) != WPK_OK) return WPK_ERROR;
    WpkStatus status = recover_directory(env->store, NULL, dry_run, error);
    if (status == WPK_OK) status = recover_directory(directory, NULL, dry_run, error);
    if (status == WPK_OK) status = recover_directory(downloads, NULL, dry_run, error);
    if (status == WPK_OK && wpk_kind(project_guard) != WPK_ABSENT) {
        WpkLock context;
        status = dry_run ? wpk_lock_read(project_guard, &context, error) : wpk_lock(project_guard, &context, error);
        if (status == WPK_OK) {
            status = recover_directory(project, env->lock, dry_run, error);
            wpk_unlock(&context);
        }
    }
    wpk_unlock(&lock);
    return status;
}
