// SPDX-License-Identifier: GPL-3.0-only

#ifndef WIND_TYPES_H
#define WIND_TYPES_H

#include "diagnostics/errors.h"
#include <stdint.h>

typedef enum {
    WT_COMPOSITE = -1,
    WT_INT, WT_FRAC, WT_STR, WT_VOID, WT_BOOL, WT_JSON, WT_UNKNOWN,
    WT_I32, WT_U32, WT_U8, WT_ERROR,
    WT_PTR_I32, WT_PTR_U32, WT_PTR_U8, WT_NULL,
    WT_C_RECORD_BASE = 256, WT_C_RESOURCE_BASE = 512
} TypeId;

typedef enum { CK_SCALAR, CK_ARRAY, CK_LIST, CK_DICT } CKind;
typedef struct { CKind ck; TypeId elem, key; } VType;

typedef struct {
    const char *spelling;
    WindRange range;
    int named;
    TypeId resolved;
    unsigned list_depth;
    int dictionary;
    TypeId dict_key;
} TypeSyntax;

typedef enum { WIND_TYPE_LIST, WIND_TYPE_DICT, WIND_TYPE_STRUCT, WIND_TYPE_ARRAY, WIND_TYPE_CLASS, WIND_TYPE_INTERFACE } WindTypeKind;
typedef struct { WindTypeKind kind; TypeId element, key; const void *declaration; uint64_t length; } WindTypeShape;
typedef struct { WindTypeShape *shapes; size_t count, capacity; } WindTypeTable;

TypeId wind_intern_type(WindTypeTable *table, WindTypeShape shape);
const WindTypeShape *wind_type_shape(const WindTypeTable *table, TypeId id);
void wind_type_table_destroy(WindTypeTable *table);

TypeId wind_builtin_type(TypeSyntax syntax);
static inline TypeId wind_signature_type(TypeSyntax syntax) {
    return syntax.resolved < 0 ? syntax.resolved : wind_builtin_type(syntax);
}
const char *wind_builtin_type_name(TypeId type);

static inline int wind_is_fixed_integer(TypeId type) {
    return type == WT_I32 || type == WT_U32 || type == WT_U8;
}

TypeId wind_type_pointer(TypeId element);
TypeId wind_type_pointee(TypeId type);

#endif
