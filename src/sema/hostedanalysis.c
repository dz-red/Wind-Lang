// SPDX-License-Identifier: GPL-3.0-only

#include <stdlib.h>
#include <string.h>
#include "sema/hostedanalysis.h"

typedef struct {
    const void *site;
    HostedFact kind;
    void *value;
} Fact;

struct HostedAnalysis {
    HostedNames *names;
    HostedTypes *types;
    Fact *table;
    size_t count, cap;
};

static void *allocate(size_t n, size_t size) {
    void *ptr = calloc(n, size);
    if (!ptr) { perror("calloc"); exit(1); }
    return ptr;
}

HostedAnalysis *hosted_analysis_create(const Program *program) {
    HostedAnalysis *a = allocate(1, sizeof *a);
    a->names = hosted_names_create();
    a->types = hosted_types_create(program, a->names);
    return a;
}

void hosted_analysis_destroy(HostedAnalysis *a) {
    if (!a) return;
    for (size_t i = 0; i < a->cap; i++) free(a->table[i].value);
    free(a->table);
    hosted_types_destroy(a->types);
    hosted_names_destroy(a->names);
    free(a);
}

HostedNames *hosted_analysis_names(const HostedAnalysis *a) { return a->names; }
HostedTypes *hosted_analysis_types(const HostedAnalysis *a) { return a->types; }

static Fact *slot(Fact *table, size_t cap, HostedFact kind, const void *site) {
    uintptr_t hash = ((uintptr_t)site >> 3) * UINT64_C(0x9e3779b97f4a7c15) + kind;
    size_t i = (hash ^ (hash >> 16)) & (cap - 1);
    while (table[i].site && (table[i].site != site || table[i].kind != kind)) i = (i + 1) & (cap - 1);
    return &table[i];
}

void hosted_analysis_record(HostedAnalysis *a, HostedFact kind, const void *site, const void *value, size_t size) {
    if (a->count * 2 >= a->cap) {
        size_t cap = a->cap ? a->cap * 2 : 64;
        Fact *table = allocate(cap, sizeof *table);
        for (size_t i = 0; i < a->cap; i++) {
            Fact *f = &a->table[i];
            if (f->site) *slot(table, cap, f->kind, f->site) = *f;
        }
        free(a->table);
        a->table = table;
        a->cap = cap;
    }
    Fact *f = slot(a->table, a->cap, kind, site);
    if (!f->site) {
        *f = (Fact){site, kind, allocate(1, size)};
        a->count++;
    }
    memcpy(f->value, value, size);
}

static const void *fact(const HostedAnalysis *a, HostedFact kind, const void *key) {
    return a->cap ? slot(a->table, a->cap, kind, key)->value : NULL;
}

const HostedDeclaration *hosted_analysis_declaration(const HostedAnalysis *a, const Stmt *s) { return fact(a, HA_DECLARATION, s); }
const HostedAssignment *hosted_analysis_assignment(const HostedAnalysis *a, const Stmt *s) { return fact(a, HA_ASSIGNMENT, s); }
const int64_t *hosted_analysis_array_size(const HostedAnalysis *a, const Expr *e) { return fact(a, HA_ARRAY_SIZE, e); }
const HostedConversion *hosted_analysis_conversion(const HostedAnalysis *a, const Expr *e) { return fact(a, HA_CONVERSION, e); }
const HostedBindingCall *hosted_analysis_binding(const HostedAnalysis *a, const Expr *e) { return fact(a, HA_BINDING, e); }
const Stmt *hosted_analysis_function(const HostedAnalysis *a, const Expr *e) {
    const Stmt *const *func = fact(a, HA_FUNCTION, e);
    return func ? *func : NULL;
}
const HostedBinaryType *hosted_analysis_binary(const HostedAnalysis *a, const Expr *e) { return fact(a, HA_BINARY, e); }
const WType *hosted_analysis_unary(const HostedAnalysis *a, const Expr *e) { return fact(a, HA_UNARY, e); }
int hosted_analysis_has_try(const HostedAnalysis *a, const Block *body) { return fact(a, HA_TRY, body) != NULL; }
