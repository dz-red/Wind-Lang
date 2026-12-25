// SPDX-License-Identifier: GPL-3.0-only
#include "codegen/defer.h"
#include "target/target.h"
#include <inttypes.h>
#include <stdlib.h>

void wind_emit_defer_helpers(FILE *out, const WindDeferEmitter *e) {
    for (size_t i = e->plan.site_count; i-- > 0;) {
        const WindDeferSite *site = &e->plan.sites[i];
        for (size_t j = 0; j < site->count; ++j) {
            const WindDeferSlot *slot = &e->plan.slots[site->captures[j]];
            char name[48];
            e->name(name, sizeof name, slot);
            fprintf(out, "#define %s (*((%s volatile (*)", name, e->type(slot));
            if (slot->count) fprintf(out, "[%" PRIu64 "]", slot->count);
            fprintf(out, ")wind$env[%zu]))\n", j);
        }
        fprintf(out, "static void wind$defer%u_%zu(void *context) {\n"
                     "    volatile void *const volatile *wind$env __attribute__((unused)) = context;\n", e->owner, i);
        e->body(out, &site->statement->as.defer.body, 1);
        fputs("}\n", out);
        for (size_t j = 0; j < site->count; ++j) {
            char name[48];
            e->name(name, sizeof name, &e->plan.slots[site->captures[j]]);
            fprintf(out, "#undef %s\n", name);
        }
        if (e->wgc && site->statement->as.defer.function_scope) {
            fprintf(out, "static void wind$defer_trace%u_%zu(const void *p, WindGcVisit visit, void *ctx) {\n"
                         "    volatile void *const volatile *env = p; (void)env; (void)visit; (void)ctx;\n", e->owner, i);
            for (size_t j = 0; j < site->count; ++j) e->trace(out, &e->plan.slots[site->captures[j]], j);
            fputs("}\n", out);
        }
    }
}

void wind_emit_defer_registration(FILE *out, const WindDeferEmitter *e, const Stmt *stmt) {
    size_t i = 0;
    while (i < e->plan.site_count && e->plan.sites[i].statement != stmt) ++i;
    if (i == e->plan.site_count) abort();
    const WindDeferSite *site = &e->plan.sites[i];
    int function = stmt->as.defer.function_scope;
    if (function && site->repeated) {
        fprintf(out, "struct wind$defer_record%zu { %s action; volatile void *env[%zu]; };\n", i,
                e->hosted ? "WindDeferAction" : "struct wind$defer_guard", site->count ? site->count : 1);
        fprintf(out, "    struct wind$defer_record%zu *wind$rec%zu = ", i, i);
        if (e->hosted) fprintf(out, "wind_str_alloc(sizeof *wind$rec%zu);\n", i);
        else {
            fprintf(out, "wind$defer_alloc(&wind$arena, sizeof *wind$rec%zu, _Alignof(*wind$rec%zu)", i, i);
            if (e->site) { fputs(", ", out); e->site(out, stmt); }
            fputs(");\n", out);
        }
    }
    if (!function) fprintf(out, "volatile void *volatile wind$env%zu[] = {", i);
    else {
        if (site->repeated) fprintf(out, "    volatile void **wind$env%zu = wind$rec%zu->env;\n", i, i);
        for (size_t j = 0; j < site->count; ++j) {
            char name[48];
            e->name(name, sizeof name, &e->plan.slots[site->captures[j]]);
            fprintf(out, "    wind$env%zu[%zu] = &(%s);\n", i, j, name);
        }
    }
    if (!function) {
        if (!site->count) fputs("0", out);
        for (size_t j = 0; j < site->count; ++j) {
            char name[48];
            e->name(name, sizeof name, &e->plan.slots[site->captures[j]]);
            fprintf(out, "&(%s), ", name);
        }
    }
    if (function) {
        char action[64];
        if (site->repeated) snprintf(action, sizeof action, "wind$rec%zu->action", i);
        else snprintf(action, sizeof action, "wind$act%zu", i);
        if (e->hosted) {
            fprintf(out, "    %s = (WindDeferAction){.invoke = wind$defer%u_%zu, .context = (void *)wind$env%zu",
                    action, e->owner, i, i);
            if (e->wgc) fprintf(out, ", .trace = wind$defer_trace%u_%zu", e->owner, i);
            if (e->wgc && site->repeated) fprintf(out, ", .allocation = wind$rec%zu", i);
            fprintf(out, "}; wind_defer_push(&wind$function_defers, &%s);\n", action);
        } else {
            fprintf(out, "    %s = (struct wind$defer_guard){wind$defer%u_%zu, (void *)wind$env%zu, wind$function_defers}; "
                         "wind$function_defers = &%s;\n", action, e->owner, i, i, action);
        }
    } else if (e->hosted) {
        fprintf(out, "}; WindDeferAction wind$act%zu = {.invoke = wind$defer%u_%zu, .context = (void *)wind$env%zu}; "
                     "WindDeferStack wind$stack%zu = {0}; WIND_CLEANUP(wind$guard%zu, wind_defer_drain, &wind$stack%zu); "
                     "wind_defer_push(&wind$stack%zu, &wind$act%zu);\n", i, e->owner, i, i, i, i, i, i, i);
    } else {
        fprintf(out, "}; struct wind$defer_guard wind$guard%zu __attribute__((cleanup(wind$defer_leave))) = "
                     "{wind$defer%u_%zu, (void *)wind$env%zu, 0};\n", i, e->owner, i, i);
    }
}

void wind_emit_defer_freestanding_support(FILE *out, int allocator, int memcheck) {
    fputs("struct wind$defer_guard { void (*invoke)(void *); void *context; struct wind$defer_guard *next; };\n"
          "static inline __attribute__((unused)) void wind$defer_leave(struct wind$defer_guard *g) { g->invoke(g->context); }\n"
          "static inline __attribute__((unused)) void wind$defer_finish(struct wind$defer_guard **head) {\n"
          "    while (*head) { struct wind$defer_guard *g = *head; *head = g->next; wind$defer_leave(g); }\n}\n", out);
    if (!allocator) return;
    fputs(
        "extern void *" WIND_FS_ALLOC_SYMBOL "(__SIZE_TYPE__, __SIZE_TYPE__);\n"
        "extern void " WIND_FS_FREE_SYMBOL "(void *, __SIZE_TYPE__, __SIZE_TYPE__);\n"
        "struct wind$chunk { struct wind$chunk *next; __SIZE_TYPE__ size, align; };\n"
        "static inline __attribute__((unused)) void *wind$defer_alloc(struct wind$chunk **arena, __SIZE_TYPE__ size, __SIZE_TYPE__ align", out);
    if (memcheck) fputs(", const WindFsMcSite *site) {\n    wind_fs_mc_before_alloc();\n", out);
    else fputs(") {\n", out);
    fputs(
        "    if (align < _Alignof(struct wind$chunk)) align = _Alignof(struct wind$chunk);\n"
        "    __SIZE_TYPE__ offset = (sizeof(struct wind$chunk) + align - 1) & ~(align - 1);\n"
        "    if (size > (__SIZE_TYPE__)-1 - offset) __builtin_trap();\n"
        "    struct wind$chunk *p = " WIND_FS_ALLOC_SYMBOL "(size + offset, align);\n", out);
    if (memcheck) fputs("    wind_fs_mc_after_alloc(p, size + offset, align, site, WIND_FS_MC_EVENT_INTERNAL);\n", out);
    fputs(
        "    if (!p || (__UINTPTR_TYPE__)p % align) __builtin_trap();\n"
        "    *p = (struct wind$chunk){*arena, size + offset, align}; *arena = p;\n"
        "    return (unsigned char *)p + offset;\n}\n"
        "static inline __attribute__((unused)) void wind$defer_release(struct wind$chunk **arena) {\n", out);
    if (memcheck) fputs("    while (*arena) {\n"
        "        struct wind$chunk *p = *arena; uintptr_t address = (uintptr_t)p; size_t shape[2];\n"
        "        if (!wind_fs_mc_before_free(address, shape, 0, WIND_FS_MC_EVENT_INTERNAL)) { shape[0] = p->size; shape[1] = p->align; }\n"
        "        *arena = p->next; " WIND_FS_FREE_SYMBOL "(p, shape[0], shape[1]);\n"
        "        wind_fs_mc_after_free(address, shape[0], shape[1], 0, WIND_FS_MC_EVENT_INTERNAL);\n"
        "    }\n}\n", out);
    else fputs("    while (*arena) { struct wind$chunk *p = *arena; *arena = p->next; " WIND_FS_FREE_SYMBOL "(p, p->size, p->align); }\n}\n", out);
}

void wind_emit_defer_function_stack(FILE *out, const WindDeferEmitter *e) {
    size_t i = 0;
    while (i < e->plan.site_count && !e->plan.sites[i].statement->as.defer.function_scope) ++i;
    if (i == e->plan.site_count) return;
    if (!e->hosted) {
        int dynamic = 0;
        for (size_t j = i; j < e->plan.site_count; ++j)
            dynamic |= e->plan.sites[j].repeated && e->plan.sites[j].statement->as.defer.function_scope;
        if (dynamic) fputs("    struct wind$chunk *wind$arena __attribute__((cleanup(wind$defer_release))) = 0;\n", out);
    }
    for (size_t j = 0; j < e->plan.slot_count; ++j) {
        const WindDeferSlot *slot = &e->plan.slots[j];
        if (!slot->extended || slot->repeated) continue;
        fprintf(out, "    %s volatile wind$cell%u", e->type(slot), slot->symbol);
        if (slot->count) fprintf(out, "[%" PRIu64 "]", slot->count);
        fputs(e->hosted ? " = {0};\n" : ";\n", out);
    }
    for (size_t j = i; j < e->plan.site_count; ++j) {
        const WindDeferSite *site = &e->plan.sites[j];
        if (site->repeated || !site->statement->as.defer.function_scope) continue;
        /* Clang должен сохранить запись и окружение на пути возврата из longjmp. */
        fprintf(out, "    %s wind$act%zu%s; volatile void *volatile wind$env%zu[%zu]%s;\n",
                e->hosted ? "volatile WindDeferAction" : "struct wind$defer_guard", j, e->hosted ? " = {0}" : "",
                j, site->count ? site->count : 1, e->hosted ? " = {0}" : "");
    }
    if (e->hosted) {
        fputs("    volatile WindDeferStack wind$function_defers = {0};\n", out);
        if (e->wgc) fputs("    WIND_ROOT(&wind$function_defers, func_defer, 1, wind_defer_trace);\n", out);
        fputs("    WIND_CLEANUP(wind$defer_finish, wind_defer_drain, (void *)&wind$function_defers);\n", out);
    } else {
        fputs("    struct wind$defer_guard *wind$function_defers __attribute__((cleanup(wind$defer_finish))) = 0;\n", out);
    }
}

const WindDeferSlot *wind_defer_extended_slot(const WindDeferEmitter *e, SymbolId id) {
    for (size_t i = 0; i < e->plan.slot_count; ++i)
        if (e->plan.slots[i].symbol == id && e->plan.slots[i].extended) return &e->plan.slots[i];
    return NULL;
}

int wind_emit_defer_extend(FILE *out, const WindDeferEmitter *e, SymbolId id) {
    const WindDeferSlot *slot = wind_defer_extended_slot(e, id);
    if (!slot) return 0;
    char name[48], cell[128];
    e->name(name, sizeof name, slot);
    if (slot->repeated) {
        fprintf(out, "    void *volatile wind$cell%u = ", id);
        if (e->hosted) fprintf(out, "wind_str_alloc(sizeof %s);\n", name);
        else {
            fprintf(out, "wind$defer_alloc(&wind$arena, sizeof %s, _Alignof(%s)", name, name);
            if (e->site) { fputs(", ", out); e->site(out, slot->statement); }
            fputs(");\n", out);
        }
        if (e->wgc) fprintf(out, "    WIND_ROOT(&wind$cell%u, defer_cell%u, 1, wind_ref_trace_slots);\n", id, id);
        snprintf(cell, sizeof cell, "(*((__typeof__(%s) *)wind$cell%u))", name, id);
        fprintf(out, "    typedef __typeof__(%s) wind$cell_type%u;\n", name, id);
    } else snprintf(cell, sizeof cell, "wind$cell%u", id);
    if (slot->count) {
        fprintf(out, "    for (__SIZE_TYPE__ wind$j = 0; wind$j < %" PRIu64 "; ++wind$j) %s[wind$j] = %s[wind$j];\n",
                slot->count, cell, name);
    } else fprintf(out, "    %s = %s;\n", cell, name);
    if (slot->repeated) snprintf(cell, sizeof cell, "(*((wind$cell_type%u *)wind$cell%u))", id, id);
    fprintf(out, "#define %s %s\n", name, cell);
    return 1;
}

void wind_emit_defer_function_end(FILE *out, const WindDeferEmitter *e) {
    for (size_t i = 0; i < e->plan.slot_count; ++i) if (e->plan.slots[i].extended) {
        char name[48];
        e->name(name, sizeof name, &e->plan.slots[i]);
        fprintf(out, "#undef %s\n", name);
    }
}
