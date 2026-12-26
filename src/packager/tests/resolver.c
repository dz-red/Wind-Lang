// SPDX-License-Identifier: GPL-3.0-only
#include "internal.h"
#include <assert.h>
#include <stdlib.h>
#include <string.h>

enum { NAMES = 5, CASES = 1000 };
static uint32_t seed = 0x7e813159;

static unsigned random_below(unsigned bound) {
    seed ^= seed << 13;
    seed ^= seed >> 17;
    seed ^= seed << 5;
    return seed % bound;
}

static void package(WpkPackage *p, unsigned name, unsigned version) {
    *p = (WpkPackage){0};
    snprintf(p->name, sizeof p->name, "node%03u", name);
    snprintf(p->entry, sizeof p->entry, "%s.wnd", p->name);
    snprintf(p->version, sizeof p->version, "%u.0.0", version);
    snprintf(p->digest, sizeof p->digest, "%064x", name * 2 + version);
}

static void requirement(WpkRequirement *r, unsigned name, unsigned version) {
    snprintf(r->name, sizeof r->name, "node%03u", name);
    if (version) snprintf(r->range, sizeof r->range, "=%u.0.0", version);
    else strcpy(r->range, "latest");
}

typedef struct {
    int edge[NAMES][2][NAMES + 1];
    int root[NAMES];
} Graph;

static int visit(const Graph *g, unsigned versions, unsigned name, int required,
                 unsigned ancestors, unsigned *selected) {
    unsigned bit = 1u << name;
    if (name == NAMES || (ancestors & bit)) return 0;
    unsigned version = ((versions >> name) & 1u) + 1u;
    if (required && (unsigned)required != version) return 0;
    if (*selected & bit) return 1;
    *selected |= bit;
    for (unsigned child = 0; child <= NAMES; ++child) {
        int edge = g->edge[name][version - 1][child];
        if (edge >= 0 && !visit(g, versions, child, edge, ancestors | bit, selected)) return 0;
    }
    return 1;
}

static int valid(const Graph *g, unsigned versions, unsigned *selected) {
    *selected = 0;
    for (unsigned i = 0; i < NAMES; ++i)
        if (g->root[i] >= 0 && !visit(g, versions, i, g->root[i], 0, selected)) return 0;
    return 1;
}

static void generated(void) {
    WpkSelection catalog = {.count = NAMES * 2};
    catalog.items = calloc(catalog.count, sizeof *catalog.items);
    WpkPackage *swapped = malloc(sizeof *swapped);
    assert(catalog.items && swapped);
    WpkSelection previous = {0};
    WpkRequirement roots[NAMES];
    unsigned solvable = 0;
    for (unsigned sample = 0; sample < CASES; ++sample) {
        Graph g;
        size_t nroots = 0;
        for (unsigned i = 0; i < NAMES; ++i) {
            g.root[i] = (int)random_below(10) - 7;
            if (g.root[i] >= 0) requirement(&roots[nroots++], i, (unsigned)g.root[i]);
            for (unsigned v = 0; v < 2; ++v) {
                WpkPackage *p = &catalog.items[2 * i + v];
                package(p, i, v + 1);
                for (unsigned child = 0; child <= NAMES; ++child) {
                    int edge = (int)random_below(16) - 13;
                    g.edge[i][v][child] = (sample % 3 == 0 && child <= i) ? -1 : edge;
                    if (g.edge[i][v][child] >= 0)
                        requirement(&p->deps[p->ndeps++], child, (unsigned)edge);
                }
            }
        }
        if (!nroots) {
            g.root[0] = 0;
            requirement(&roots[nroots++], 0, 0);
        }

        unsigned selected, versions, chosen = 0, chosen_versions = 0;
        for (versions = 0; versions < (1u << NAMES); ++versions)
            if (valid(&g, versions, &selected)) break;
        int possible = versions < (1u << NAMES);
        solvable += possible;
        WpkSelection answer, again;
        WpkError error;
        assert((wpk_resolve(&previous, &catalog, roots, nroots, NULL, "3.0.0", &answer, &error) == WPK_OK)
               == possible);
        for (size_t i = catalog.count - 1; i > 0; --i) {
            unsigned j = random_below((unsigned)i + 1);
            *swapped = catalog.items[i];
            catalog.items[i] = catalog.items[j];
            catalog.items[j] = *swapped;
        }
        for (size_t i = 0; i < nroots / 2; ++i) {
            WpkRequirement last = roots[nroots - i - 1];
            roots[nroots - i - 1] = roots[i];
            roots[i] = last;
        }
        assert((wpk_resolve(&previous, &catalog, roots, nroots, NULL, "3.0.0", &again, NULL) == WPK_OK)
               == possible);
        assert(answer.count == again.count);
        for (size_t i = 0; i < answer.count; ++i) {
            const WpkPackage *p = &answer.items[i];
            assert(!wpk_identity_compare(p, &again.items[i]));
            unsigned bit = 1u << strtoul(p->name + 4, NULL, 10);
            assert(!(chosen & bit));
            chosen |= bit;
            if (*p->version == '2') chosen_versions |= bit;
        }
        if (possible) assert(valid(&g, chosen_versions, &selected) && chosen == selected);
        wpk_selection_free(&again);
        wpk_selection_free(&answer);
    }
    assert(solvable > 0 && solvable < CASES);
    printf("%u generated graphs, %u solvable, oracle and ordering agree\n", CASES, solvable);
    free(swapped);
    wpk_selection_free(&catalog);
}

static void depth(const char *lock) {
    WpkSelection previous = {0}, catalog = {.schema = 2};
    assert(strlen(lock) < sizeof catalog.env.lock);
    strcpy(catalog.env.lock, lock);
    catalog.items = calloc(WPK_MAX_DEPENDENCY_DEPTH + 2, sizeof *catalog.items);
    assert(catalog.items);
    for (unsigned i = 0; i <= WPK_MAX_DEPENDENCY_DEPTH + 1; ++i) {
        WpkPackage *p = &catalog.items[i];
        package(p, i, 1);
        if (i) requirement(&p->deps[p->ndeps++], i - 1, 0);
    }
    WpkRequirement roots[2];
    catalog.roots = roots;
    catalog.nroots = 2;
    requirement(&roots[0], 0, 0);
    WpkError error;
    for (unsigned i = WPK_MAX_DEPENDENCY_DEPTH; i <= WPK_MAX_DEPENDENCY_DEPTH + 1; ++i) {
        requirement(&roots[1], i, 0);
        catalog.count = i + 1;
        int fits = i == WPK_MAX_DEPENDENCY_DEPTH;
        WpkSelection answer;
        assert((wpk_resolve(&previous, &catalog, roots, 2, NULL, "3.0.0", &answer, &error) == WPK_OK) == fits);
        wpk_selection_free(&answer);
        FILE *out = fopen(lock, "wb");
        assert(out && wpk_selection_write(out, &catalog, &error) == WPK_OK && !fclose(out));
        assert((wpk_selection_load(&answer, &catalog.env, &error) == WPK_OK) == fits);
        wpk_selection_free(&answer);
    }
    assert(!remove(lock));
    free(catalog.items);
}

int main(int argc, char **argv) {
    assert(argc == 2);
    generated();
    depth(argv[1]);
    puts("Dependency depth boundary agrees in resolver and lock loader");
}
