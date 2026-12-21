// SPDX-License-Identifier: GPL-3.0-only
#include "wndpkg/manager.h"
#include "internal.h"
#include "remote.h"
#include <stdlib.h>
#include <string.h>

typedef struct {
    WpkEnvironment env, catalog;
    char objects[WPK_PATH], directory[WPK_PATH], id[WPK_STORE_ID];
    WpkLock store_lock, context_lock;
    int store_held, context_held;
} Session;

typedef struct { char source[WPK_PATH], stage[WPK_PATH]; WpkPackage package; } Local;

static void close_session(Session *s) {
    if (s->context_held) wpk_unlock(&s->context_lock);
    if (s->store_held) wpk_unlock(&s->store_lock);
}

static WpkStatus open_session(Session *s, int write, int need_objects, WpkError *error) {
    char guard[WPK_PATH], lock_guard[WPK_PATH];
    s->catalog = s->env;
    strcpy(s->directory, s->env.lock);
    int n = snprintf(lock_guard, sizeof lock_guard, "%s.guard", s->env.lock);
    if (!wpk_parent(s->directory) || n < 0 || n >= (int)sizeof lock_guard ||
        !wpk_join(s->objects, s->env.store, "objects/sha256") ||
        !wpk_join(s->catalog.lock, s->env.store, "catalog.toml") ||
        !wpk_join(guard, s->env.store, ".install.lock")) return wpk_error(error, "Package storage path is too long");
    if (write && (wpk_mkdirs(s->env.store, error) != WPK_OK || wpk_mkdirs(s->directory, error) != WPK_OK))
        return WPK_ERROR;
    if (write || wpk_kind(guard) != WPK_ABSENT) {
        WpkStatus status = write ? wpk_lock(guard, &s->store_lock, error) :
                                  wpk_lock_read(guard, &s->store_lock, error);
        if (status != WPK_OK) return status;
        s->store_held = 1;
    }
    if (write || wpk_kind(lock_guard) != WPK_ABSENT) {
        WpkStatus status = write ? wpk_lock(lock_guard, &s->context_lock, error) :
                                  wpk_lock_read(lock_guard, &s->context_lock, error);
        if (status != WPK_OK) return status;
        s->context_held = 1;
    }
    WpkStatus managed = wpk_managed_id(s->env.store, s->id, error);
    if (managed == WPK_ERROR) return managed;
    if (managed == WPK_OK) {
        WpkNames names;
        if (!s->store_held) return wpk_error(error, "Managed store guard is missing");
        if (wpk_registered_locks(s->env.store, &names, error) != WPK_OK) return WPK_ERROR;
        int registered = wpk_registered(&names, s->env.lock);
        wpk_names_free(&names);
        if (!registered) return wpk_error(error, "Register this environment in the managed store first");
    }
    if (write && need_objects) return wpk_mkdirs(s->objects, error);
    return WPK_OK;
}

static int same_metadata(const WpkPackage *a, const WpkPackage *b) {
    if (strcmp(a->version, b->version) || strcmp(a->entry, b->entry) ||
        strcmp(a->ffi.plan,b->ffi.plan) || strcmp(a->ffi.api,b->ffi.api) ||
        strcmp(a->wind, b->wind) || a->ndeps != b->ndeps || a->nartifacts != b->nartifacts ||
        strcmp(a->build.system, b->build.system) || strcmp(a->build.output, b->build.output) ||
        strcmp(a->build.source, b->build.source) || strcmp(a->build.target, b->build.target)) return 0;
    for (size_t i = 0; i < a->nartifacts; ++i)
        if (strcmp(a->artifacts[i].target, b->artifacts[i].target) ||
            strcmp(a->artifacts[i].path, b->artifacts[i].path) ||
            strcmp(a->artifacts[i].digest, b->artifacts[i].digest)) return 0;
    for (size_t i = 0; i < a->ndeps; ++i)
        if (strcmp(a->deps[i].name, b->deps[i].name) || strcmp(a->deps[i].range, b->deps[i].range)) return 0;
    return 1;
}

static WpkStatus add_candidate(WpkSelection *catalog, const WpkPackage *candidate, WpkError *error) {
    for (size_t i = 0; i < catalog->count; ++i)
        if (!wpk_identity_compare(&catalog->items[i], candidate))
            return same_metadata(&catalog->items[i], candidate) ? WPK_OK :
                wpk_error(error, "Conflicting metadata for '%s' snapshot %s", candidate->name, candidate->digest);
    if (catalog->count == WPK_MAX_PACKAGES) return wpk_error(error, "Too many local candidates");
    WpkPackage *items = realloc(catalog->items, (catalog->count + 1) * sizeof *items);
    if (!items) return wpk_error(error, "Cannot allocate local candidate catalog");
    catalog->items = items;
    items[catalog->count++] = *candidate;
    return WPK_OK;
}

static WpkRequirement *find_root(WpkRequirement *roots, size_t count, const char *name) {
    for (size_t i = 0; i < count; ++i) if (!strcmp(roots[i].name, name)) return &roots[i];
    return NULL;
}

static WpkStatus add_root(WpkRequirement *roots, size_t *count, const WpkRequirement *item, WpkError *error) {
    WpkRequirement *old = find_root(roots, *count, item->name);
    if (old) {
        if (strcmp(old->range, item->range))
            return wpk_error(error, "Package '%s' is already selected with a different requirement; use upgrade or downgrade", item->name);
        return WPK_OK;
    }
    if (*count == WPK_MAX_PACKAGES) return wpk_error(error, "Too many environment requirements");
    roots[(*count)++] = *item;
    return WPK_OK;
}

static int package_spec(const char *text, WpkRequirement *item) {
    const char *at = strchr(text, '@');
    size_t n = at ? (size_t)(at - text) : strlen(text);
    if (!n || n >= sizeof item->name) return 0;
    memcpy(item->name, text, n);
    item->name[n] = '\0';
    const char *range = at ? at + 1 : "latest";
    if (!wpk_package_name(item->name) || !wpk_requirement_valid(range)) return 0;
    strcpy(item->range, range);
    return 1;
}

static void print_package(const WpkPackage *p, const char *prefix) {
    printf("%s%s%s%s (sha256:%s)%s%s\n", prefix, p->name, *p->version ? "@" : "", p->version, p->digest,
           *p->source ? " " : "", p->source);
}

WpkStatus wpk_write_lock(FILE *file, const void *value, WpkError *error) {
    return wpk_selection_write(file, value, error);
}

WpkStatus wpk_write_catalog(FILE *file, const void *value, WpkError *error) {
    return wpk_catalog_write(file, value, error);
}

static WpkStatus prepare(Session *s, Local **locals, WpkBatch *batch, WpkCommand command,
                         const char *argument, WpkError *error) {
    if (command == WPK_INSTALL_FILE) {
        WpkStatus status = wpk_batch_read(argument, batch, error);
        if (status != WPK_OK) return status == WPK_MISSING ? wpk_error(error, "Requirements file is missing") : status;
    }
    size_t count = command == WPK_INSTALL_PATH ? 1 : batch->count;
    if (!count) return WPK_OK;
    *locals = calloc(count, sizeof **locals);
    if (!*locals) return wpk_error(error, "Cannot allocate local sources");
    for (size_t i = 0; i < count; ++i)
        if (wpk_prepare_source(command == WPK_INSTALL_PATH ? argument : batch->paths[i],
                               s->env.store, (*locals)[i].source, error) != WPK_OK) return WPK_ERROR;
    return WPK_OK;
}

static WpkStatus load(Session *s, WpkSelection *previous, WpkSelection *catalog, WpkError *error) {
    WpkStatus status = wpk_selection_load(previous, &s->env, error);
    if (status == WPK_ERROR) return status;
    if (status == WPK_OK && strcmp(previous->managed, s->id))
        return wpk_error(error, "Lock does not belong to the selected store");
    if (wpk_catalog_load(catalog, &s->catalog, error) == WPK_ERROR) return WPK_ERROR;
    for (size_t i = 0; i < previous->count; ++i)
        if (add_candidate(catalog, &previous->items[i], error) != WPK_OK) return WPK_ERROR;
    return WPK_OK;
}

static WpkStatus qualify(WpkRequirement *item, const char *id, WpkError *error) {
    if (!id) return WPK_OK;
    char range[WPK_RANGE];
    if (!wpk_package_name(id) || strchr(item->range, ':')) return wpk_error(error, "Invalid registry package request");
    int n = snprintf(range, sizeof range, "registry:%s:%s", id, item->range);
    if (n < 0 || n >= (int)sizeof range) return wpk_error(error, "Registry package request is too long");
    strcpy(item->range, range);
    return WPK_OK;
}

static WpkStatus choose(const WpkSelection *previous, WpkSelection *catalog, WpkRequirement *roots, size_t nroots,
                        WpkCommand command, const char *argument, const char *registry,
                        WpkSelection *plan, WpkError *error) {
    WpkRequirement item = {0};
    WpkSelection candidates = *catalog;
    const char *refresh = NULL;
    const char *transitive_range = NULL;
    const WpkPackage *current = NULL;
    if (command == WPK_UPGRADE || command == WPK_DOWNGRADE) {
        refresh = "";
        if (argument) {
            if (!package_spec(argument, &item)) return wpk_error(error, "Invalid package version request: %s", argument);
            WpkRequirement *root = find_root(roots, nroots, item.name);
            current = wpk_selection_find(previous, item.name);
            if (!current) return wpk_error(error, "'%s' is not an active dependency", item.name);
            if (!strncmp(current->source, "git:", 4)) return wpk_error(error, "Git packages are pinned to a commit; uninstall before changing the source");
            if (command == WPK_DOWNGRADE && (!*current->version || !strchr(argument, '@') ||
                !wpk_semver_valid(item.range))) return wpk_error(error, "Downgrade requires an exact earlier SemVer");
            char id[WPK_NAME];
            const char *origin = registry ? registry : wpk_origin_registry(current->source, id) ? id : NULL;
            if (qualify(&item, origin, error) != WPK_OK) return WPK_ERROR;
            if (root) {
                if (registry || strchr(argument, '@') || !strncmp(root->range, "sha256:", 7))
                    strcpy(root->range, item.range);
            } else if (registry || strchr(argument, '@')) transitive_range = item.range;
            refresh = item.name;
        }
    } else if (command == WPK_UNINSTALL) {
        WpkRequirement *root = find_root(roots, nroots, argument);
        if (!root) return wpk_error(error, "'%s' is not a direct dependency; required transitive packages cannot be removed", argument);
        *root = roots[--nroots];
    }
    if (refresh && catalog->count) {
        candidates.items = malloc(catalog->count * sizeof *candidates.items);
        if (!candidates.items) return wpk_error(error, "Cannot allocate update candidates");
        candidates.count = 0;
        for (size_t i = 0; i < catalog->count; ++i) {
            const WpkPackage *p = &catalog->items[i];
            const WpkPackage *old = *refresh ? (strcmp(p->name, refresh) ? NULL : current) :
                                              wpk_selection_find(previous, p->name);
            if (old && transitive_range && !wpk_package_matches(transitive_range, p))
                continue;
            if (old && *old->version) {
                if (!*p->version) continue;
                int order = wpk_semver_compare(p->version, old->version);
                if (command == WPK_DOWNGRADE ? order >= 0 : order < 0) continue;
            }
            candidates.items[candidates.count++] = *p;
        }
    }
    WpkStatus status = wpk_resolve(previous, &candidates, roots, nroots, refresh, WIND_VERSION, plan, error);
    if (candidates.items != catalog->items) free(candidates.items);
    if (status == WPK_OK && command == WPK_UNINSTALL && wpk_selection_find(plan, argument))
        return wpk_error(error, "'%s' is still required by another active package", argument);
    if (status == WPK_OK && current && !wpk_selection_find(plan, current->name))
        return wpk_error(error, "'%s' would no longer be selected after the update", current->name);
    return status;
}

static int same_plan(const WpkSelection *a, const WpkSelection *b) {
    if (a->nroots != b->nroots || a->count != b->count || strcmp(a->sdk, b->sdk)) return 0;
    for (size_t i = 0; i < a->nroots; ++i)
        if (strcmp(a->roots[i].name, b->roots[i].name) || strcmp(a->roots[i].range, b->roots[i].range)) return 0;
    for (size_t i = 0; i < a->count; ++i)
        if (wpk_identity_compare(&a->items[i], &b->items[i])) return 0;
    return 1;
}

static WpkStatus apply(Session *s, const WpkSelection *previous, WpkSelection *catalog,
                       WpkSelection *plan, const Local *locals, size_t count, const WpkRemotes *remotes,
                       int offline, WpkError *error) {
    for (size_t i = 0; i < count; ++i)
        if (*locals[i].stage &&
            wpk_publish_source(s->env.store, s->objects, locals[i].stage, &locals[i].package, error) != WPK_OK)
            return WPK_ERROR;
    for (size_t i = 0; i < plan->count; ++i) {
        char path[WPK_PATH];
        WpkPackage *p = &plan->items[i];
        if (wpk_object_path(s->env.store, p->digest, path, error) != WPK_OK) return WPK_ERROR;
        if (*p->source && wpk_kind(path) == WPK_ABSENT) {
            const WpkRemote *remote = wpk_remote_find(remotes, p);
            if (!remote) return wpk_error(error, "No verified delivery metadata for '%s'", p->name);
            if (wpk_mkdirs(s->objects, error) != WPK_OK ||
                wpk_remote_materialize(s->env.store, s->objects, remote, p, offline || !remote->fresh, error) != WPK_OK)
                return WPK_ERROR;
        }
        if (wpk_package_root(plan, &plan->items[i], path, error) != WPK_OK) return WPK_ERROR;
        if (wpk_verify_snapshot(path, p->digest, error) != WPK_OK) return WPK_ERROR;
        if (*p->source) {
            char id[WPK_NAME];
            if (wpk_origin_registry(p->source, id) && wpk_verify_registry_manifest(path, p, error) != WPK_OK)
                return WPK_ERROR;
        }
    }
    if (wpk_sdk(plan, 1, NULL, error) != WPK_OK) return WPK_ERROR;
    if (*previous->sdk && *plan->sdk && strcmp(previous->sdk, plan->sdk))
        return wpk_error(error, "SDK changed; prepare a new environment");
    if (*previous->sdk && !*plan->sdk)
        for (size_t i = 0; i < plan->count; i++)
            if (*plan->items[i].ffi.target) return wpk_error(error, "Cannot remove the SDK pin during an update");
    if (wpk_validate_plan(plan, error) != WPK_OK) return WPK_ERROR;
    if (wpk_verify_runtime_links(plan, error) != WPK_OK) return WPK_ERROR;
    for (size_t i = 0; i < plan->count; ++i)
        if (add_candidate(catalog, &plan->items[i], error) != WPK_OK) return WPK_ERROR;
    size_t kept = 0;
    for (size_t i = 0; i < catalog->count; ++i) {
        char path[WPK_PATH];
        if (wpk_object_path(s->env.store, catalog->items[i].digest, path, error) != WPK_OK) return WPK_ERROR;
        if (wpk_kind(path) == WPK_DIR) catalog->items[kept++] = catalog->items[i];
    }
    catalog->count = kept;
    if (kept > 1) qsort(catalog->items, kept, sizeof *catalog->items, wpk_identity_compare);
    if (wpk_atomic_write(s->catalog.lock, wpk_write_catalog, catalog, error) != WPK_OK) return WPK_ERROR;
    if (same_plan(previous, plan) && previous->schema) {
        if (!wpk_sync_directory(s->directory)) return wpk_error(error, "Cannot synchronize lock directory: %s", s->directory);
        return WPK_OK;
    }
    return wpk_atomic_write(s->env.lock, wpk_write_lock, plan, error);
}

static WpkStatus git_candidate(Session *s, const char *argument, const WpkSelection *catalog,
                               Local *local, int offline, WpkError *error) {
    char url[WPK_REMOTE_URL], commit[65], source[WPK_SOURCE];
    int n = snprintf(source, sizeof source, "git:%s", argument);
    if (n < 0 || n >= (int)sizeof source || !wpk_git_source(source, url, commit))
        return wpk_error(error, "Expected an HTTPS Git URL with a full commit ID after '#'");
    const WpkPackage *known = NULL;
    for (size_t i = 0; i < catalog->count; ++i) {
        const WpkPackage *candidate = &catalog->items[i];
        if (!strcmp(candidate->source, source)) {
            char path[WPK_PATH];
            if (wpk_object_path(s->env.store, candidate->digest, path, error) != WPK_OK) return WPK_ERROR;
            if (wpk_kind(path) == WPK_ABSENT) { known = candidate; break; }
            if (wpk_verify_snapshot(path, candidate->digest, error) != WPK_OK) return WPK_ERROR;
            local->package = *candidate;
            return WPK_OK;
        }
    }
    if (offline) return wpk_error(error, "Pinned Git snapshot is not available in the verified local cache");
    char work[WPK_PATH] = "", tree[WPK_PATH];
    WpkStatus status = wpk_fetch_git(s->env.store, source, work, tree, error);
    if (status == WPK_OK) status = wpk_stage_git(tree, url, s->objects, local->stage, &local->package, error);
    if (status == WPK_OK && known && (strcmp(known->digest, local->package.digest) ||
        !same_metadata(known, &local->package)))
        status = wpk_error(error, "Git snapshot does not match the previously verified contents of this commit");
    if (*work) wpk_discard_tree(work);
    if (status == WPK_OK) strcpy(local->package.source, source);
    return status;
}

static int add_registry(WpkNames *names, const char *id) {
    if (!id) return 1;
    for (size_t i = 0; i < names->count; ++i) if (!strcmp(names->items[i], id)) return 1;
    if (names->count == WPK_MAX_PACKAGES) return 0;
    char **next = realloc(names->items, (names->count + 1) * sizeof *next);
    if (!next) return 0;
    names->items = next;
    char *copy = malloc(strlen(id) + 1);
    if (!copy) return 0;
    strcpy(copy, id);
    names->items[names->count++] = copy;
    return 1;
}

static int requirement_registries(WpkNames *names, const WpkRequirement *items, size_t count) {
    for (size_t i = 0; i < count; ++i) {
        char id[WPK_NAME];
        if (wpk_registry_requirement(items[i].range, id) && !add_registry(names, id)) return 0;
    }
    return 1;
}

static WpkStatus collect(const Session *s, const WpkRequirement *roots, size_t count, const WpkSelection *catalog,
                         const char *registry, WpkRemotes *remotes, WpkError *error) {
    WpkNames names = {0};
    int ok = add_registry(&names, registry) && requirement_registries(&names, roots, count);
    for (size_t i = 0; ok && i < catalog->count; ++i) {
        const WpkPackage *p = &catalog->items[i];
        if (!*p->source || !strncmp(p->source, "git:", 4))
            ok = requirement_registries(&names, p->deps, p->ndeps);
    }
    WpkStatus status = ok ? wpk_remote_collect(s->env.store, &names, remotes, error) :
                           wpk_error(error, "Cannot allocate registry requirements");
    wpk_names_free(&names);
    return status;
}

static WpkStatus candidates(const WpkSelection *previous, const WpkSelection *catalog,
                            const WpkRemotes *remotes, WpkSelection *available, WpkError *error) {
    for (size_t i = 0; i < catalog->count; ++i) {
        const WpkPackage *p = &catalog->items[i];
        const WpkPackage *old = wpk_selection_find(previous, p->name);
        char id[WPK_NAME];
        if (wpk_origin_registry(p->source, id) && (!old || wpk_identity_compare(old, p))) continue;
        if (add_candidate(available, p, error) != WPK_OK) return WPK_ERROR;
    }
    for (size_t i = 0; i < remotes->count; ++i) {
        if (!remotes->items[i].fresh) continue;
        WpkPackage candidate = remotes->items[i].package;
        const WpkPackage *old = wpk_selection_find(previous, candidate.name);
        if (*candidate.ffi.target && !*candidate.build.system && old && *old->ffi.plan &&
            !wpk_identity_compare(old, &candidate)) {
            candidate.ffi = old->ffi;
            candidate.nartifacts = old->nartifacts;
            memcpy(candidate.artifacts, old->artifacts, sizeof candidate.artifacts);
        }
        if (add_candidate(available, &candidate, error) != WPK_OK) return WPK_ERROR;
    }
    return WPK_OK;
}

static WpkStatus transact(Session *s, WpkCommand command, const char *argument, const char *registry,
                          int offline, int dry_run,
                          WpkPackage *installed, WpkError *error) {
    WpkBatch batch = {0};
    Local *locals = NULL;
    WpkSelection previous = {0}, catalog = {0}, available = {0}, plan = {0};
    WpkRemotes remotes = {0};
    WpkRequirement *roots = NULL;
    WpkStatus status = prepare(s, &locals, &batch, command, argument, error);
    size_t count = command == WPK_INSTALL_PATH || command == WPK_INSTALL_GIT ? 1 : batch.count, nroots = 0;
    int write = !dry_run && command != WPK_LIST && command != WPK_DOCTOR;
    if (status != WPK_OK || (status = open_session(s, write, count != 0, error)) != WPK_OK ||
        (status = load(s, &previous, &catalog, error)) != WPK_OK) goto done;
    if (command == WPK_LIST || command == WPK_DOCTOR) {
        char wind[WPK_PATH];
        if (command == WPK_DOCTOR && (status = wpk_wind_path(wind, error)) != WPK_OK) goto done;
        if (command == WPK_DOCTOR && (status = wpk_sdk(&previous, 0, NULL, error)) != WPK_OK) goto done;
        for (size_t i = 0; i < catalog.count; ++i) {
            const WpkPackage *p = &catalog.items[i], *active = wpk_selection_find(&previous, p->name);
            char root[WPK_PATH];
            if (command == WPK_DOCTOR && (wpk_package_root(&catalog, p, root, error) != WPK_OK ||
                wpk_check_package_entries(root, p, error) != WPK_OK)) {
                status = wpk_error(error, "Cannot read installed entry for '%s' (%s)", p->name, p->digest);
                goto done;
            }
            if (command == WPK_DOCTOR && (status = wpk_verify_snapshot(root, p->digest, error)) != WPK_OK) goto done;
            print_package(p, active && !strcmp(active->digest, p->digest) ? "Active: " : "Cached: ");
        }
        if (command == WPK_DOCTOR) {
            printf("Store and environment checks passed (%s); Wind: %s\n",
                   *s->id ? "managed" : "shared", wind);
            wpk_build_doctor();
        }
        goto done;
    }
    roots = calloc(WPK_MAX_PACKAGES, sizeof *roots);
    if (!roots) { status = wpk_error(error, "Cannot allocate environment requirements"); goto done; }
    if (previous.multi) {
        status = wpk_error(error, "Combined locks are read-only; update the individual target lock");
        goto done;
    }
    nroots = previous.nroots;
    if (nroots) memcpy(roots, previous.roots, nroots * sizeof *roots);
    if (command == WPK_INSTALL_GIT) {
        locals = calloc(1, sizeof *locals);
        if (!locals) { status = wpk_error(error, "Cannot allocate Git staging"); goto done; }
        status = git_candidate(s, argument, &catalog, locals, offline || dry_run, error);
        if (status != WPK_OK) goto done;
    }
    for (size_t i = 0; i < count; ++i) {
        Local *local = &locals[i];
        if (command != WPK_INSTALL_GIT &&
            (status = wpk_stage_source(local->source, s->objects, local->stage, &local->package, dry_run, error)) != WPK_OK) goto done;
        if ((status = add_candidate(&catalog, &local->package, error)) != WPK_OK) goto done;
    }
    if (command == WPK_INSTALL_PATH || command == WPK_INSTALL_SPEC || command == WPK_INSTALL_GIT) {
        WpkRequirement item = {0};
        if (command != WPK_INSTALL_SPEC) {
            const WpkPackage *p = &locals[0].package;
            strcpy(item.name, p->name);
            if (command == WPK_INSTALL_GIT) strcpy(item.range, p->source);
            else snprintf(item.range, sizeof item.range, "sha256:%s", p->digest);
            const WpkPackage *old = wpk_selection_find(&previous, p->name);
            WpkRequirement *root = find_root(roots, nroots, item.name);
            if (root && old && !wpk_identity_compare(old, p)) item = *root;
        } else if (!package_spec(argument, &item)) {
            status = wpk_error(error, "Invalid package request: %s", argument);
            goto done;
        }
        if ((status = qualify(&item, registry, error)) != WPK_OK) goto done;
        if ((status = add_root(roots, &nroots, &item, error)) != WPK_OK) goto done;
    }
    for (size_t i = 0; i < batch.nroots; ++i)
        if ((status = add_root(roots, &nroots, &batch.roots[i], error)) != WPK_OK) goto done;
    if ((status = collect(s, roots, nroots, &catalog, registry, &remotes, error)) != WPK_OK ||
        (status = candidates(&previous, &catalog, &remotes, &available, error)) != WPK_OK ||
        (status = choose(&previous, &available, roots, nroots, command, argument, registry, &plan, error)) != WPK_OK) goto done;
    strcpy(plan.managed, s->id);
    if (dry_run && offline) {
        for (size_t i = 0; i < plan.count; ++i) {
            const WpkRemote *remote = wpk_remote_find(&remotes, &plan.items[i]);
            if (!remote) continue;
            char path[WPK_PATH];
            status = wpk_object_path(s->env.store, plan.items[i].digest, path, error);
            if (status == WPK_OK && wpk_kind(path) == WPK_ABSENT)
                status = wpk_remote_cached(s->env.store, remote, error);
            if (status != WPK_OK) goto done;
        }
    }
    if (write && (status = apply(s, &previous, &catalog, &plan, locals, count, &remotes, offline, error)) != WPK_OK) goto done;
    if (installed) *installed = locals[0].package;
    else {
        if (dry_run) puts("Dry run: no changes made");
        for (size_t i = 0; i < plan.count; ++i) print_package(&plan.items[i], "Selected ");
        for (size_t i = 0; i < previous.count; ++i)
            if (!wpk_selection_find(&plan, previous.items[i].name)) print_package(&previous.items[i], "Deactivated ");
    }
done:
    if (locals) for (size_t i = 0; i < count; ++i)
        if (*locals[i].stage && wpk_kind(locals[i].stage) == WPK_DIR) wpk_discard_tree(locals[i].stage);
    free(locals);
    free(roots);
    wpk_batch_free(&batch);
    wpk_selection_free(&previous);
    wpk_selection_free(&catalog);
    wpk_selection_free(&available);
    wpk_selection_free(&plan);
    free(remotes.items);
    close_session(s);
    return status;
}

WpkStatus wpk_manage(const WpkEnvironment *env, WpkCommand command, const char *argument,
                     const char *registry, int offline, int dry_run, WpkError *error) {
    Session session = {0};
    if (wpk_normal_environment(env, &session.env, error) != WPK_OK) return WPK_ERROR;
    if (command == WPK_STORE_INIT) return wpk_store_init(&session.env, dry_run, error);
    if (command == WPK_STORE_REGISTER) return wpk_store_register(&session.env, dry_run, error);
    if (command == WPK_STORE_UNREGISTER) return wpk_store_unregister(&session.env, argument, dry_run, error);
    if (command == WPK_GC) return wpk_gc(&session.env, dry_run, error);
    if (command == WPK_RECOVER) return wpk_recover_store(&session.env, dry_run, error);
    if (command == WPK_CLEAN) return wpk_clean_downloads(&session.env, dry_run, error);
    return transact(&session, command, argument, registry, offline, dry_run, NULL, error);
}

WpkStatus wpk_install_local(const WpkEnvironment *env, const char *path, WpkPackage *package, WpkError *error) {
    Session session = {0};
    if (wpk_normal_environment(env, &session.env, error) != WPK_OK) return WPK_ERROR;
    return transact(&session, WPK_INSTALL_PATH, path, NULL, 0, 0, package, error);
}
