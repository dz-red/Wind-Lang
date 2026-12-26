// SPDX-License-Identifier: GPL-3.0-only
#include "internal.h"
#include "wndpkg/ffi.h"
#include "wind_path.h"
#include <stdlib.h>
#include <string.h>

int wpk_package_name(const char *name) {
    static const char *const reserved[] = {
        "array", "bool", "break", "catch", "class", "const", "continue", "dict", "else", "end",
        "false", "fn", "for", "frac", "from", "func", "global", "if", "in", "int", "list",
        "loop", "on", "repeat", "return", "str", "take", "throw", "true", "try", "use", "var", "void", "while"
    };
    if (*name < 'a' || *name > 'z' || strlen(name) >= WPK_NAME || !wpk_component(name)) return 0;
    for (const char *p = name + 1; *p; ++p)
        if (!(*p >= 'a' && *p <= 'z') && !(*p >= '0' && *p <= '9') && *p != '_') return 0;
    for (size_t i = 0; i < sizeof reserved / sizeof *reserved; ++i)
        if (!strcmp(name, reserved[i])) return 0;
    return 1;
}

int wpk_snapshot_ignored(const char *name) {
    return !wpk_case_order(name, ".git") || !wpk_case_order(name, "wind.lock") ||
           !wpk_case_order(name, "wind.lock.guard");
}

static int member_path(const char *path, const char *suffix) {
    size_t n = strlen(path), length = strlen(suffix);
    if (n <= length || n >= WPK_PATH || strcmp(path + n - length, suffix)) return 0;
    if (path[n - 1] == '/') return 0;
    unsigned depth = 0;
    while (*path) {
        size_t length = strcspn(path, "/");
        char component[256];
        if (length >= sizeof component) return 0;
        memcpy(component, path, length);
        component[length] = '\0';
        if (++depth > WPK_MAX_DEPTH + 1 || !wpk_component(component) || wpk_snapshot_ignored(component)) return 0;
        path += length;
        if (*path) ++path;
    }
    return 1;
}

int wpk_entry_path(const char *path) { return member_path(path, ".wnd"); }


static int copy_path(char out[WPK_PATH], const char *value) {
    if (!value || strlen(value) >= WPK_PATH) return 0;
    strcpy(out, value);
    return 1;
}

static int user_directory(char out[WPK_PATH], int config) {
#ifdef _WIN32
    const wchar_t *wide = _wgetenv(L"LOCALAPPDATA");
    char *local = wide ? wind_path_utf8(wide) : NULL;
    int ok = wpk_absolute(local) && wpk_join(out, local, config ? "Wind" : "Wind/packages");
    free(local);
    return ok;
#else
    const char *home = getenv("HOME");
#ifdef __APPLE__
    return wpk_absolute(home) && wpk_join(out, home,
        config ? "Library/Application Support/Wind" : "Library/Application Support/Wind/packages");
#else
    const char *xdg = getenv(config ? "XDG_CONFIG_HOME" : "XDG_DATA_HOME");
    if (wpk_absolute(xdg)) return wpk_join(out, xdg, config ? "wind" : "wind/packages");
    return wpk_absolute(home) && wpk_join(out, home, config ? ".config/wind" : ".local/share/wind/packages");
#endif
#endif
}

static int project(const char *directory) {
    char path[WPK_PATH];
    if (!wpk_join(path, directory, "wind.toml")) return -1;
    WpkFileKind manifest = wpk_kind(path);
    if (!wpk_join(path, directory, "wind.lock")) return -1;
    WpkFileKind lock = wpk_kind(path);
    if (manifest == WPK_ABSENT && lock == WPK_ABSENT) return 0;
    WpkNames names;
    WpkError unused;
    if (wpk_list(directory, &names, &unused) != WPK_OK) return -1;
    int manifest_exact = 0, lock_exact = 0;
    for (size_t i = 0; i < names.count; ++i) {
        manifest_exact |= !strcmp(names.items[i], "wind.toml");
        lock_exact |= !strcmp(names.items[i], "wind.lock");
    }
    wpk_names_free(&names);
    if (!manifest_exact) manifest = WPK_ABSENT;
    if (!lock_exact) lock = WPK_ABSENT;
    if ((manifest != WPK_ABSENT && manifest != WPK_FILE) || (lock != WPK_ABSENT && lock != WPK_FILE)) return -1;
    return manifest == WPK_FILE || lock == WPK_FILE;
}

WpkStatus wpk_environment(WpkEnvironment *env, const char *directory, WpkScope scope,
                          const char *store, WpkError *error) {
    *env = (WpkEnvironment){0};
    if (scope != WPK_GLOBAL) {
        char at[WPK_PATH];
        if (wpk_fullpath(directory, at, error) != WPK_OK) return WPK_ERROR;
        int found;
        do {
            found = project(at);
            if (found < 0) return wpk_error(error, "Cannot use project manifest or lock in %s", at);
            if (found) {
                strcpy(env->root, at);
                break;
            }
        } while (wpk_parent(at));
        if (!found && scope == WPK_LOCAL && wpk_fullpath(directory, env->root, error) != WPK_OK)
            return WPK_ERROR;
    }
    if (*env->root) {
        if (!wpk_join(env->lock, env->root, "wind.lock")) return wpk_error(error, "Project lock path is too long");
    } else {
        char config[WPK_PATH];
        if (!user_directory(config, 1)) return WPK_MISSING;
        if (!wpk_join(env->lock, config, "global.lock")) return wpk_error(error, "Global lock path is too long");
    }
    if (store && *store) {
        if (!copy_path(env->store, store)) return wpk_error(error, "Store path is too long");
    } else {
#ifdef _WIN32
        const wchar_t *wide = _wgetenv(L"WNDPKG_STORE");
        char *override = wide ? wind_path_utf8(wide) : NULL;
#else
        const char *override = getenv("WNDPKG_STORE");
#endif
        int ok = override && *override ? wpk_absolute(override) && copy_path(env->store, override) :
                                        user_directory(env->store, 0);
#ifdef _WIN32
        free(override);
#endif
        if (!ok) return wpk_error(error, "Set WNDPKG_STORE to an absolute path or configure the user data directory");
    }
    return WPK_OK;
}

WpkStatus wpk_object_path(const char *store, const char *digest, char out[WPK_PATH], WpkError *error) {
    char suffix[sizeof "objects/sha256/" + WPK_SHA256];
    if (!wpk_digest_valid(digest))
        return wpk_error(error, "Invalid snapshot SHA-256");
    snprintf(suffix, sizeof suffix, "objects/sha256/%s", digest);
    return wpk_join(out, store, suffix) ? WPK_OK : wpk_error(error, "Snapshot store path is too long");
}

static WpkStatus source_member(const WpkDir *dir, const char *entry, FILE **stream,
                               WpkError *error, unsigned depth) {
    if (depth > WPK_MAX_DEPTH) return wpk_error(error, "Package entry exceeds the directory depth limit");
    const char *slash = strchr(entry, '/');
    char name[256];
    size_t n = slash ? (size_t)(slash - entry) : strlen(entry);
    memcpy(name, entry, n);
    name[n] = '\0';
    WpkNames names;
    if (wpk_dir_list(dir, &names, error) != WPK_OK) return WPK_ERROR;
    int exact = 0, folded = 0;
    for (size_t i = 0; i < names.count; ++i) {
        exact |= !strcmp(name, names.items[i]);
        folded += !wpk_case_order(name, names.items[i]);
    }
    wpk_names_free(&names);
    if (!folded) return WPK_MISSING;
    if (!exact || folded != 1) return wpk_error(error, "Package entry has incorrect or ambiguous case: %s", name);
    WpkDir child;
    FILE *input;
    WpkFileKind kind = wpk_dir_entry(dir, name, &child, &input);
    if (kind == WPK_DIR) {
        WpkStatus status = slash ? source_member(&child, slash + 1, stream, error, depth + 1) :
                                  wpk_error(error, "Not a regular Wind file: %s", name);
        wpk_dir_close(&child);
        return status;
    }
    if (kind == WPK_FILE) {
        if (!slash) {
            *stream = input;
            return WPK_OK;
        }
        fclose(input);
    }
    return wpk_error(error, "Unsafe Wind package path: %s", name);
}

static WpkStatus open_member(const char *root, const char *entry, char path[WPK_PATH], FILE **stream,
                             int valid, WpkError *error) {
    *stream = NULL;
    if (!valid || !wpk_join(path, root, entry))
        return wpk_error(error, "Invalid Wind package entry: %s", entry);
    WpkDir dir;
    if (wpk_dir_open(root, &dir, error) != WPK_OK) return WPK_ERROR;
    WpkStatus status = source_member(&dir, entry, stream, error, 0);
    wpk_dir_close(&dir);
    return status;
}

WpkStatus wpk_source_open(const char *root, const char *entry, char path[WPK_PATH], FILE **stream, WpkError *error) {
    return open_member(root, entry, path, stream, wpk_entry_path(entry), error);
}

WpkStatus wpk_api_open(const char *root, const WpkPackage *package, char path[WPK_PATH],
                       FILE **stream, WpkError *error) {
    if (open_member(root, WPK_API_FILE, path, stream, 1, error) != WPK_OK)
        return wpk_error(error, "Missing native interface for '%s'", package->name);
    long size;
    if (!fseek(*stream,0,SEEK_END) && (size=ftell(*stream))>0 && size<WPK_API_LIMIT &&
        !fseek(*stream,0,SEEK_SET) && wpk_check_digest(*stream, package->ffi.api)) return WPK_OK;
    fclose(*stream);
    *stream = NULL;
    return wpk_error(error, "Native interface digest mismatch for '%s'", package->name);
}

WpkStatus wpk_artifact_member_open(const char *root, const char *entry, char path[WPK_PATH], FILE **stream, WpkError *error) {
    return open_member(root, entry, path, stream, member_path(entry, wpk_shared(entry) ? strrchr(entry, '.') : ".a"), error);
}

WpkStatus wpk_source_path(const char *root, const char *entry, char path[WPK_PATH], WpkError *error) {
    FILE *stream;
    WpkStatus status = wpk_source_open(root, entry, path, &stream, error);
    if (stream) fclose(stream);
    return status;
}

int wpk_path_absent(const char *path) { return wpk_kind(path) == WPK_ABSENT; }

static WpkStatus visit_sources(const WpkDir *dir, const char *path, WpkSourceVisitor visit,
                               void *context, unsigned depth, size_t *count, WpkError *error) {
    if (depth > WPK_MAX_DEPTH) return wpk_error(error, "Package exceeds the directory depth limit");
    WpkNames names;
    if (wpk_dir_list(dir, &names, error) != WPK_OK) return WPK_ERROR;
    WpkStatus status = WPK_OK;
    for (size_t i = 0; i < names.count && status == WPK_OK; ++i) {
        const char *name = names.items[i];
        if (wpk_snapshot_ignored(name)) continue;
        char member[WPK_PATH];
        if (++*count > WPK_MAX_ENTRIES || !wpk_join(member, path, name)) {
            status = wpk_error(error, "Package exceeds the source traversal limits");
            break;
        }
        WpkDir child;
        FILE *input;
        WpkFileKind kind = wpk_dir_entry(dir, name, &child, &input);
        if (kind == WPK_DIR) {
            status = visit_sources(&child, member, visit, context, depth + 1, count, error);
            wpk_dir_close(&child);
        } else if (kind == WPK_FILE) {
            size_t n = strlen(name);
            if (n >= 4 && !wpk_case_order(name + n - 4, ".wnd") && !visit(member, input, context))
                status = wpk_error(error, "Invalid Pure Wind source: %s", member);
            fclose(input);
        } else status = wpk_error(error, "Unsafe snapshot entry: %s", member);
    }
    wpk_names_free(&names);
    return status;
}

WpkStatus wpk_visit_sources(const char *root, WpkSourceVisitor visit, void *context, WpkError *error) {
    WpkDir dir;
    if (wpk_dir_open(root, &dir, error) != WPK_OK) return WPK_ERROR;
    size_t count = 0;
    WpkStatus status = visit_sources(&dir, root, visit, context, 0, &count, error);
    wpk_dir_close(&dir);
    return status;
}

WpkStatus wpk_package_root(const WpkSelection *selection, const WpkPackage *package,
                           char root[WPK_PATH], WpkError *error) {
    char store[WPK_PATH], objects[WPK_PATH], sharded[WPK_PATH];
    if (wpk_fullpath(selection->env.store, store, error) == WPK_OK &&
        wpk_object_path(store, package->digest, root, error) == WPK_OK &&
        wpk_join(objects, store, "objects") && wpk_kind(objects) == WPK_DIR &&
        wpk_join(sharded, objects, "sha256") && wpk_kind(sharded) == WPK_DIR && wpk_kind(root) == WPK_DIR)
        return WPK_OK;
    return wpk_error(error, "Selected snapshot for '%s' is missing or inaccessible; run wndpkg install with the original snapshot", package->name);
}
