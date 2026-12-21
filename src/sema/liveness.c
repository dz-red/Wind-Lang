// SPDX-License-Identifier: GPL-3.0-only
#include "sema/liveness.h"
#include "sema/operands.h"
#include <stdlib.h>

static int slot_order(const void *a, const void *b) {
    SymbolId x = ((const WindLiveSlot *)a)->symbol, y = ((const WindLiveSlot *)b)->symbol;
    return (x > y) - (x < y);
}

static size_t slot(const WindLiveness *plan, SymbolId symbol) {
    WindLiveSlot key = {.symbol = symbol};
    if (!plan->slot_count) return WIND_CFG_NONE;
    const WindLiveSlot *found = bsearch(&key, plan->slots, plan->slot_count, sizeof key, slot_order);
    return found ? (size_t)(found - plan->slots) : WIND_CFG_NONE;
}

static int drop_order(const void *a, const void *b) {
    uintptr_t x = (uintptr_t)((const WindLiveDrop *)a)->statement;
    uintptr_t y = (uintptr_t)((const WindLiveDrop *)b)->statement;
    return (x > y) - (x < y);
}

static int add_drop(WindLiveness *plan, const Stmt *statement, SymbolId symbol) {
    if (plan->drop_count == plan->drop_capacity) {
        size_t capacity = plan->drop_capacity ? plan->drop_capacity * 2 : 32;
        if (capacity > 65536) return 0;
        WindLiveDrop *drops = realloc(plan->drops, capacity * sizeof *drops);
        if (!drops) return 0;
        plan->drops = drops;
        plan->drop_capacity = capacity;
    }
    plan->drops[plan->drop_count++] = (WindLiveDrop){statement, symbol};
    return 1;
}

typedef struct {
    const WindLiveness *plan;
    uint64_t *reads;
} ReadWalk;

static void read_slot(const Expr *e, void *context) {
    if (!e) return;
    ReadWalk *walk = context;
    if (!e->global_slot && (e->kind == EX_IDENT || e->kind == EX_TYPED || e->kind == EX_DOT)) {
        size_t id = slot(walk->plan, e->symbol);
        if (id != WIND_CFG_NONE) walk->reads[id / 64] |= UINT64_C(1) << (id % 64);
    }
    wind_visit_operands(e, read_slot, context);
}

static SymbolId plain_store(const Stmt *s) {
    if (!s || s->kind != ST_ASSIGN || s->as.assign.op != TK_ASSIGN) return 0;
    const Expr *e = s->as.assign.target;
    while (e->kind == EX_GROUP) e = e->as.group.inner;
    return !e->global_slot && e->place.kind == WIND_PLACE_SLOT ? e->symbol : 0;
}

static size_t definition(const WindLiveness *plan, const WindCfgNode *node) {
    if (!node->statement) return WIND_CFG_NONE;
    const Stmt *s = node->statement;
    if (node->kind == WIND_CFG_CATCH || (node->kind == WIND_CFG_EXEC && s->kind == ST_VAR_DECL))
        return slot(plan, s->symbol);
    if (node->kind == WIND_CFG_EXEC) return slot(plan, plain_store(s));
    return WIND_CFG_NONE;
}

typedef struct {
    const uint64_t *live;
    uint64_t *next;
    size_t words, killed, normal;
} Merge;

static void merge_live(size_t target, void *context) {
    Merge *m = context;
    const uint64_t *live = m->live + target * m->words;
    for (size_t w = 0; w < m->words; ++w) {
        uint64_t bits = live[w];
        if (target == m->normal && w == m->killed / 64)
            bits &= ~(UINT64_C(1) << (m->killed % 64));
        m->next[w] |= bits;
    }
}

void wind_liveness_build(WindLiveness *plan, const WindCfg *g, const WindDeferPlan *defer) {
    *plan = (WindLiveness){0};
    size_t count = 0;
    for (size_t i = 0; i < defer->slot_count; ++i) {
        VType v = defer->slots[i].view;
        count += v.ck == CK_SCALAR && v.elem == WT_STR;
    }
    size_t words = (count + 63) / 64;
    if (!words || g->node_count > 262144 / words) return;
    size_t cells = words * g->node_count;
    uint64_t *storage = calloc(2 * cells + 3 * words, sizeof *storage);
    plan->slots = calloc(count, sizeof *plan->slots);
    if (!storage || !plan->slots) goto fail;
    uint64_t *reads = storage, *live = reads + cells;
    uint64_t *pinned = live + cells, *used = pinned + words, *next = used + words;
    for (size_t i = 0; i < defer->slot_count; ++i) {
        const WindDeferSlot *s = &defer->slots[i];
        if (s->view.ck == CK_SCALAR && s->view.elem == WT_STR)
            plan->slots[plan->slot_count++].symbol = s->symbol;
    }
    qsort(plan->slots, count, sizeof *plan->slots, slot_order);
    for (size_t i = 0; i < defer->site_count; ++i) {
        const WindDeferSite *site = &defer->sites[i];
        for (size_t j = 0; j < site->count; ++j) {
            size_t id = slot(plan, defer->slots[site->captures[j]].symbol);
            if (id != WIND_CFG_NONE) pinned[id / 64] |= UINT64_C(1) << (id % 64);
        }
    }
    for (size_t i = 0; i < g->node_count; ++i) {
        const WindCfgNode *n = &g->nodes[i];
        uint64_t *row = reads + i * words;
        if (n->kind != WIND_CFG_PLACE || !plain_store(n->statement))
            read_slot(n->expression, &(ReadWalk){plan, row});
        for (size_t w = 0; w < words; ++w) {
            used[w] |= row[w];
            if (n->effects & (WIND_CFG_ALIAS | WIND_CFG_FOREIGN | WIND_CFG_DISPATCH)) pinned[w] |= row[w];
        }
    }
    for (unsigned pass = 0;; ++pass) {
        int changed = 0;
        for (size_t i = 0; i < g->node_count; ++i) {
            const WindCfgNode *n = &g->nodes[i];
            for (size_t w = 0; w < words; ++w) next[w] = reads[i * words + w];
            Merge merge = {live, next, words, definition(plan, n), n->next};
            wind_cfg_successors(g, i, merge_live, &merge);
            for (size_t w = 0; w < words; ++w) {
                uint64_t *value = &live[i * words + w];
                changed |= *value != next[w];
                *value = next[w];
            }
        }
        if (!changed) break;
        if (pass == 31) goto fail;
    }
    for (size_t i = 0; i < count; ++i)
        plan->slots[i].omit_root = !((used[i / 64] | pinned[i / 64]) & (UINT64_C(1) << (i % 64)));
    for (size_t i = 0; i < g->node_count; ++i) {
        const WindCfgNode *n = &g->nodes[i];
        if (n->kind != WIND_CFG_EXEC || n->next == WIND_CFG_NONE || !n->statement) continue;
        StmtKind kind = n->statement->kind;
        if (kind != ST_VAR_DECL && kind != ST_ASSIGN && kind != ST_EXPR) continue;
        size_t defined = definition(plan, n);
        for (size_t w = 0; w < words; ++w) {
            uint64_t touched = n->input == WIND_CFG_NONE ? 0 : reads[n->input * words + w];
            if (n->place != WIND_CFG_NONE) touched |= reads[n->place * words + w];
            if (defined / 64 == w) touched |= UINT64_C(1) << (defined % 64);
            uint64_t dead = touched & ~pinned[w] & ~live[n->next * words + w];
            while (dead) {
                unsigned bit = __builtin_ctzll(dead);
                const WindLiveSlot *s = &plan->slots[w * 64 + bit];
                if (!s->omit_root && !add_drop(plan, n->statement, s->symbol)) goto fail;
                dead &= dead - 1;
            }
        }
    }
    if (plan->drop_count) qsort(plan->drops, plan->drop_count, sizeof *plan->drops, drop_order);
    free(storage);
    return;
fail:
    free(storage);
    wind_liveness_destroy(plan);
}

int wind_liveness_needs_root(const WindLiveness *plan, SymbolId symbol) {
    size_t i = slot(plan, symbol);
    return i == WIND_CFG_NONE || !plan->slots[i].omit_root;
}

size_t wind_liveness_first_drop(const WindLiveness *plan, const Stmt *s) {
    size_t lo = 0, hi = plan->drop_count;
    while (lo < hi) {
        size_t mid = lo + (hi - lo) / 2;
        if ((uintptr_t)plan->drops[mid].statement < (uintptr_t)s) lo = mid + 1;
        else hi = mid;
    }
    return lo;
}

void wind_liveness_destroy(WindLiveness *plan) {
    free(plan->drops);
    free(plan->slots);
    *plan = (WindLiveness){0};
}
