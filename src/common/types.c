// SPDX-License-Identifier: GPL-3.0-only

#include <string.h>
#include <limits.h>
#include <stdlib.h>
#include "common/typebridge.h"

TypeId wind_intern_type(WindTypeTable *table, WindTypeShape shape) {
    for (size_t i = 0; i < table->count; i++) {
        WindTypeShape old = table->shapes[i];
        if (old.kind == shape.kind && old.element == shape.element && old.key == shape.key &&
            old.declaration == shape.declaration && old.length == shape.length)
            return (TypeId)(-1 - (int)i);
    }
    if (table->count == INT_MAX || table->count >= SIZE_MAX / sizeof *table->shapes / 2) return WT_ERROR;
    if (table->count == table->capacity) {
        size_t cap = table->capacity ? table->capacity * 2 : 16;
        WindTypeShape *items = realloc(table->shapes, cap * sizeof *items);
        if (!items) { perror("realloc"); exit(1); }
        table->shapes = items;
        table->capacity = cap;
    }
    table->shapes[table->count] = shape;
    return (TypeId)(-1 - (int)table->count++);
}

const WindTypeShape *wind_type_shape(const WindTypeTable *table, TypeId id) {
    if (id >= 0) return NULL;
    size_t i = (size_t)(-1 - (int)id);
    return i < table->count ? &table->shapes[i] : NULL;
}

void wind_type_table_destroy(WindTypeTable *table) {
    free(table->shapes);
    *table = (WindTypeTable){0};
}

static const struct { TypeId id; TokenKind token; const char *name; } builtins[] = {
    {WT_MUTEX_INT, TK_BAD, "Mutex<int>"}, {WT_CONDVAR, TK_BAD, "Condvar"},
    {WT_ATOMIC_INT, TK_BAD, "Atomic<int>"}, {WT_CHANNEL_INT, TK_BAD, "Channel<int>"},
    {WT_INT, TK_KW_INT, "int"}, {WT_FRAC, TK_KW_FRAC, "frac"},
    {WT_STR, TK_KW_STR, "str"}, {WT_VOID, TK_KW_VOID, "void"},
    {WT_BOOL, TK_KW_BOOL, "bool"}, {WT_JSON, TK_BAD, "json"},
    {WT_I32, TK_TYPE_I32, "i32"}, {WT_U32, TK_TYPE_U32, "u32"}, {WT_U8, TK_TYPE_U8, "u8"},
    {WT_PTR_I32, TK_TYPE_PTR_I32, "ptr[i32]"}, {WT_PTR_U32, TK_TYPE_PTR_U32, "ptr[u32]"},
    {WT_PTR_U8, TK_TYPE_PTR_U8, "ptr[u8]"},
};

TypeId wind_builtin_type(TypeSyntax syntax) {
    if (syntax.shared) return syntax.resolved < 0 ? syntax.resolved : syntax.shared;
    if (syntax.spelling && !syntax.named)
        for (size_t i = 0; i < sizeof builtins / sizeof *builtins; i++)
            if (!strcmp(syntax.spelling, builtins[i].name)) return builtins[i].id;
    return WT_UNKNOWN;
}

const char *wind_builtin_type_name(TypeId type) {
    for (size_t i = 0; i < sizeof builtins / sizeof *builtins; i++)
        if (builtins[i].id == type) return builtins[i].name;
    return "?";
}

TypeSyntax wind_type_syntax(TokenKind token, WindRange range) {
    if (token != TK_BAD)
        for (size_t i = 0; i < sizeof builtins / sizeof *builtins; i++)
            if (builtins[i].token == token) return (TypeSyntax){.spelling = builtins[i].name, .range = range};
    return (TypeSyntax){.range = range};
}

TokenKind wind_abi_type_token(TypeId type) {
    for (size_t i = 0; i < sizeof builtins / sizeof *builtins; i++)
        if (builtins[i].id == type) return builtins[i].token;
    return TK_BAD;
}

TypeId wind_type_pointer(TypeId element) {
    switch (element) {
        case WT_I32: return WT_PTR_I32;
        case WT_U32: return WT_PTR_U32;
        case WT_U8: return WT_PTR_U8;
        default: return WT_UNKNOWN;
    }
}

TypeId wind_type_pointee(TypeId type) {
    switch (type) {
        case WT_PTR_I32: return WT_I32;
        case WT_PTR_U32: return WT_U32;
        case WT_PTR_U8: return WT_U8;
        default: return WT_UNKNOWN;
    }
}
