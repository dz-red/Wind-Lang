// SPDX-License-Identifier: GPL-3.0-only
#include "internal.h"
#include <stdarg.h>
#include <stdlib.h>
#include <string.h>

typedef struct {
    const WpkPackage *package;
    int preferred;
} Candidate;

typedef struct {
    Candidate *candidates;
    size_t count;
    const WpkRequirement *roots;
    size_t nroots;
    const char *wind_version;
    const WpkPackage *chosen[WPK_MAX_PACKAGES];
    unsigned char height[WPK_MAX_PACKAGES];
    size_t steps;
    size_t diagnostic_rank;
    WpkError *error;
} Search;

static void report(Search *search, size_t rank, const char *format, ...) {
    if (!search->error || rank < search->diagnostic_rank) return;
    search->diagnostic_rank = rank;
    va_list args;
    va_start(args, format);
    vsnprintf(search->error->text, sizeof search->error->text, format, args);
    va_end(args);
}

static int candidate_order(const void *left, const void *right) {
    const Candidate *a = left, *b = right;
    int order = strcmp(a->package->name, b->package->name);
    if (order) return order;
    if (a->preferred != b->preferred) return b->preferred - a->preferred;
    const char *x = a->package->version, *y = b->package->version;
    if (*x && *y) {
        order = wpk_semver_compare(y, x);
        if (order) return order;
    }
    order = strcmp(y, x);
    return order ? order : wpk_identity_compare(a->package, b->package);
}

static size_t group(const Search *search, const char *name) {
    size_t lo = 0, hi = search->count;
    while (lo < hi) {
        size_t mid = lo + (hi - lo) / 2;
        if (strcmp(search->candidates[mid].package->name, name) < 0) lo = mid + 1;
        else hi = mid;
    }
    return lo;
}

static int constrain(Search *search, const char *owner, const WpkRequirement *items, size_t count,
                     size_t *next, size_t rank) {
    for (size_t i = 0; i < count; ++i) {
        const WpkRequirement *req = &items[i];
        size_t where = group(search, req->name);
        if (where == search->count || strcmp(search->candidates[where].package->name, req->name)) {
            report(search, rank, "%s requires '%s' (%s), but no local candidate exists", owner, req->name, req->range);
            return 0;
        }
        const WpkPackage *p = search->chosen[where];
        if (!p) {
            if (where < *next) *next = where;
        } else if (!wpk_package_matches(req->range, p)) {
            report(search, rank, "%s requires '%s' (%s), which conflicts with selected %s (%s)",
                   owner, req->name, req->range, *p->version ? p->version : "local snapshot", p->digest);
            return 0;
        }
    }
    return 1;
}

static int acyclic(Search *search, size_t index, unsigned depth, size_t rank) {
    const WpkPackage *p = search->chosen[index];
    unsigned height = search->height[index];
    if (height == WPK_VISITING) {
        report(search, rank, "Dependency cycle includes '%s'", p->name);
        return 0;
    }
    if (depth > WPK_MAX_DEPENDENCY_DEPTH ||
        (height && depth + height - 1 > WPK_MAX_DEPENDENCY_DEPTH)) {
        report(search, rank, "Dependency graph exceeds the depth limit at '%s'", p->name);
        return 0;
    }
    if (height) return 1;
    search->height[index] = WPK_VISITING;
    height = 1;
    for (size_t i = 0; i < p->ndeps; ++i) {
        size_t child = group(search, p->deps[i].name);
        if (!acyclic(search, child, depth + 1, rank)) return 0;
        if (height <= search->height[child]) height = search->height[child] + 1;
    }
    search->height[index] = (unsigned char)height;
    return 1;
}

static int solve(Search *search, size_t depth) {
    if (++search->steps > 200000) {
        wpk_error(search->error, "Dependency resolution exceeded the search limit");
        return 0;
    }
    size_t next = search->count;
    if (!constrain(search, "Environment", search->roots, search->nroots, &next, depth * 2 + 1)) return 0;
    for (size_t i = 0; i < search->count; ++i) {
        const WpkPackage *p = search->chosen[i];
        if (p && !constrain(search, p->name, p->deps, p->ndeps, &next, depth * 2 + 1)) return 0;
    }
    if (next == search->count) {
        memset(search->height, 0, sizeof search->height);
        for (size_t i = 0; i < search->count; ++i)
            if (search->chosen[i] && !acyclic(search, i, 0, depth * 2 + 1)) return 0;
        return 1;
    }
    const char *name = search->candidates[next].package->name;
    report(search, depth * 2, "No local candidate for '%s' is compatible with this Wind version and native target", name);
    for (size_t i = next; i < search->count && !strcmp(name, search->candidates[i].package->name); ++i) {
        const WpkPackage *candidate = search->candidates[i].package;
        if (*candidate->wind && !wpk_requirement_matches(candidate->wind, search->wind_version, NULL)) continue;
        if (*candidate->ffi.target && (!wpk_native_target() || strcmp(candidate->ffi.target,wpk_native_target()))) continue;
        if (candidate->nartifacts && !wpk_native_artifact(candidate) && !*candidate->build.system) continue;
        search->chosen[next] = candidate;
        if (solve(search, depth + 1)) return 1;
        search->chosen[next] = NULL;
        if (search->steps > 200000) break;
    }
    return 0;
}

WpkStatus wpk_resolve(const WpkSelection *previous, const WpkSelection *catalog,
                      const WpkRequirement *roots, size_t nroots, const char *refresh,
                      const char *wind_version, WpkSelection *result, WpkError *error) {
    *result = (WpkSelection){.env = previous->env, .schema = 2};
    if (catalog->count > WPK_MAX_PACKAGES || nroots > WPK_MAX_PACKAGES)
        return wpk_error(error, "Too many local candidates or requirements");
    Candidate *candidates = catalog->count ? calloc(catalog->count, sizeof *candidates) : NULL;
    if (catalog->count && !candidates) return wpk_error(error, "Cannot allocate dependency candidates");
    for (size_t i = 0; i < catalog->count; ++i) {
        const WpkPackage *p = &catalog->items[i];
        const WpkPackage *old = wpk_selection_find(previous, p->name);
        candidates[i] = (Candidate){p, old && (!refresh || (*refresh && strcmp(refresh, p->name))) &&
                                     !wpk_identity_compare(old, p)};
    }
    if (catalog->count > 1) qsort(candidates, catalog->count, sizeof *candidates, candidate_order);
    Search search = {.candidates = candidates, .count = catalog->count, .roots = roots, .nroots = nroots,
                     .wind_version = wind_version, .error = error};
    if (!solve(&search, 0)) {
        free(candidates);
        return WPK_ERROR;
    }
    size_t count = 0;
    for (size_t i = 0; i < search.count; ++i) count += search.chosen[i] != NULL;
    if (count) result->items = calloc(count, sizeof *result->items);
    if (nroots) result->roots = calloc(nroots, sizeof *result->roots);
    if ((count && !result->items) || (nroots && !result->roots)) {
        free(candidates);
        wpk_selection_free(result);
        return wpk_error(error, "Cannot allocate resolved package selection");
    }
    for (size_t i = 0; i < search.count; ++i)
        if (search.chosen[i]) result->items[result->count++] = *search.chosen[i];
    if (nroots) memcpy(result->roots, roots, nroots * sizeof *roots);
    result->nroots = nroots;
    if (nroots > 1) qsort(result->roots, nroots, sizeof *roots, wpk_requirement_compare);
    free(candidates);
    return WPK_OK;
}
