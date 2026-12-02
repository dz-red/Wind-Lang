// SPDX-License-Identifier: GPL-3.0-only

#ifndef WIND_HOSTEDNAMES_H
#define WIND_HOSTEDNAMES_H

#include "ast/ast.h"

typedef enum {
    WT_INT, WT_FRAC, WT_STR, WT_VOID, WT_BOOL, WT_JSON, WT_UNKNOWN,
    WT_I32, WT_U32, WT_U8, WT_ERROR,
    WT_C_RECORD_BASE = 256, WT_C_RESOURCE_BASE = 512
} WType;

typedef enum { CK_SCALAR, CK_ARRAY, CK_LIST, CK_DICT } CKind;
typedef struct { CKind ck; WType elem; WType key; } VType;
typedef struct { const char *name; VType value; } HostedSymbol;
typedef struct { int first, parent; } HostedScope;
typedef struct HostedNames HostedNames;

typedef enum {
    HOSTED_REF_BOUND, HOSTED_REF_UNDECLARED, HOSTED_REF_WRONG_TYPE
} HostedRefStatus;

static inline VType vt_scalar(WType type) {
    return (VType){CK_SCALAR, type, WT_UNKNOWN};
}

static inline WType hosted_base_type(TokenKind token) {
    switch (token) {
        case TK_TYPE_I32: return WT_I32;
        case TK_TYPE_U32: return WT_U32;
        case TK_TYPE_U8: return WT_U8;
        case TK_KW_INT: return WT_INT;
        case TK_KW_FRAC: return WT_FRAC;
        case TK_KW_STR: return WT_STR;
        case TK_KW_BOOL: return WT_BOOL;
        case TK_KW_VOID: return WT_VOID;
        default: return WT_UNKNOWN;
    }
}

HostedNames *hosted_names_create(void);
void hosted_names_destroy(HostedNames *names);
int hosted_names_register_functions(HostedNames *names, const Program *program, WindDiagnostics *diags,
                                    int (*check_signature)(const Stmt *, WindDiagnostics *));
const Stmt *hosted_names_function(const HostedNames *names, const char *name);
int hosted_names_function_index(const HostedNames *names, const Stmt *function);
void hosted_names_set_module(HostedNames *names, unsigned module);
uint64_t hosted_names_module_bit(const HostedNames *names);

HostedScope hosted_names_enter(HostedNames *names);
void hosted_names_leave(HostedNames *names, HostedScope scope);
int hosted_names_add_local(HostedNames *names, const char *name, VType value);
int hosted_names_add_global(HostedNames *names, const char *name, VType value);
const HostedSymbol *hosted_names_globals(const HostedNames *names, int *count);
const HostedSymbol *hosted_names_local(const HostedNames *names, const char *name);
const HostedSymbol *hosted_names_current(const HostedNames *names, const char *name);
VType hosted_names_value(const HostedNames *names, const char *name);
HostedRefStatus hosted_names_typed(const HostedNames *names, const char *name, WType prefix, VType *value);
WType hosted_names_fixed_prefix(const HostedNames *names, const Expr *expr);

#endif
