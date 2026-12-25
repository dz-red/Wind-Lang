// SPDX-License-Identifier: GPL-3.0-only
#include "internal.h"
#include <stdlib.h>
#include <string.h>

WpkStatus wpk_normal_environment(const WpkEnvironment *env, WpkEnvironment *out, WpkError *error) {
    *out = *env;
    char parent[WPK_PATH], directory[WPK_PATH];
    strcpy(parent, env->lock);
    if (!wpk_parent(parent) || wpk_directory_path(parent, directory, error) != WPK_OK ||
        !wpk_join(out->lock, directory, wpk_leaf(env->lock)))
        return wpk_error(error, "Cannot resolve activation path: %s", env->lock);
    return wpk_directory_path(env->store, out->store, error);
}

WpkStatus wpk_managed_id(const char *store, char id[WPK_STORE_ID], WpkError *error) {
    char path[WPK_PATH], line[WPK_STORE_ID + 1];
    id[0] = '\0';
    if (!wpk_join(path, store, ".managed-v1")) return wpk_error(error, "Managed store path is too long");
    if (wpk_kind(path) == WPK_ABSENT) return WPK_MISSING;
    FILE *input = wpk_open_read(path);
    if (!input) return wpk_error(error, "Cannot read managed store identity: %s", path);
    size_t n = fread(line, 1, sizeof line, input);
    int ok = n == WPK_STORE_ID && line[WPK_STORE_ID - 1] == '\n' && !ferror(input);
    fclose(input);
    line[WPK_STORE_ID - 1] = '\0';
    if (!ok || strspn(line, "0123456789abcdef") != WPK_STORE_ID - 1)
        return wpk_error(error, "Invalid managed store identity: %s", path);
    strcpy(id, line);
    return WPK_OK;
}

WpkStatus wpk_registered_locks(const char *store, WpkNames *names, WpkError *error) {
    char path[WPK_PATH], line[WPK_PATH + 1];
    *names = (WpkNames){0};
    if (!wpk_join(path, store, ".registered-locks")) return wpk_error(error, "Registration path is too long");
    FILE *input = wpk_open_read(path);
    if (!input) return wpk_error(error, "Cannot read managed store registrations: %s", path);
    int ok = 1;
    while (ok && fgets(line, sizeof line, input)) {
        size_t n = strlen(line);
        if (!n || line[n - 1] != '\n' || n >= WPK_PATH || names->count == WPK_MAX_PACKAGES) {
            ok = 0;
            break;
        }
        line[n - 1] = '\0';
        if (!wpk_absolute(line) || strchr(line, '\r') || wpk_registered(names, line)) {
            ok = 0;
            break;
        }
        char **next = realloc(names->items, (names->count + 1) * sizeof *next);
        char *copy = next ? malloc(n) : NULL;
        if (next) names->items = next;
        if (!copy) { ok = 0; break; }
        memcpy(copy, line, n);
        names->items[names->count++] = copy;
    }
    if (ferror(input)) ok = 0;
    fclose(input);
    if (ok) return WPK_OK;
    wpk_names_free(names);
    return wpk_error(error, "Invalid managed store registrations: %s", path);
}

int wpk_registered(const WpkNames *names, const char *lock) {
    for (size_t i = 0; i < names->count; ++i)
        if (wpk_path_equal(names->items[i], lock)) return 1;
    return 0;
}

void wpk_reader_close(WpkReader *reader) {
    if (reader->lock) {
        wpk_unlock(reader->lock);
        free(reader->lock);
        reader->lock = NULL;
    }
}

WpkStatus wpk_read_environment(WpkSelection *selection, const WpkEnvironment *env, WpkReader *reader, WpkError *error) {
    WpkEnvironment absolute;
    char marker[WPK_PATH], guard[WPK_PATH], id[WPK_STORE_ID] = "";
    if (wpk_normal_environment(env, &absolute, error) != WPK_OK) return WPK_ERROR;
    if (!wpk_join(marker, absolute.store, ".managed-v1") || !wpk_join(guard, absolute.store, ".install.lock"))
        return wpk_error(error, "Package store path is too long");
    if (wpk_kind(marker) != WPK_ABSENT) {
        WpkLock *lock = malloc(sizeof *lock);
        if (!lock) return wpk_error(error, "Cannot allocate managed store lease");
        WpkStatus status = wpk_lock_read(guard, lock, error);
        if (status != WPK_OK) { free(lock); return status; }
        reader->lock = lock;
        WpkNames names;
        if (wpk_managed_id(absolute.store, id, error) != WPK_OK ||
            wpk_registered_locks(absolute.store, &names, error) != WPK_OK)
            return WPK_ERROR;
        int registered = wpk_registered(&names, absolute.lock);
        wpk_names_free(&names);
        if (!registered) return wpk_error(error, "Environment is not registered in the managed store: %s", absolute.lock);
    }
    WpkStatus status = wpk_selection_load(selection, &absolute, error);
    if (status == WPK_OK && strcmp(selection->managed, id))
        return wpk_error(error, "Lock does not belong to the selected managed store: %s", absolute.lock);
    if (status == WPK_OK && !reader->lock && wpk_kind(marker) != WPK_ABSENT)
        return wpk_error(error, "Store changed during lookup; retry the compilation");
    if (status == WPK_OK) return wpk_sdk(selection, 0, reader, error);
    return status;
}
