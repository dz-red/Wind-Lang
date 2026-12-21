// SPDX-License-Identifier: GPL-3.0-only

#ifndef WIND_HOSTEDNAMES_H
#define WIND_HOSTEDNAMES_H

#include "ast/ast.h"

typedef TypeId WType;

typedef struct { const char *name; VType value; int is_const; SymbolId id; const Stmt *decl; } HostedSymbol;
typedef enum { HR_UNKNOWN, HR_VALUE, HR_TYPE, HR_FFI } HostedReceiverKind;
typedef struct {
    HostedReceiverKind kind;
    const HostedSymbol *value;
    TypeId type;
    const NativeImport *binding;
} HostedReceiver;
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
int hosted_names_register_functions(HostedNames *names, const Program *program, WindDiagnostics *diags);
enum { MAX_HOSTED_SYMBOLS = 256 };
int hosted_names_family(const HostedNames *names, const char *name, const Stmt **result);
int hosted_names_function_index(const HostedNames *names, const Stmt *function);
void hosted_names_set_module(HostedNames *names, unsigned module);
void hosted_names_set_function(HostedNames *names, const Stmt *function);
const Stmt *hosted_names_current_function(const HostedNames *names);
const ModuleAlias *hosted_names_alias(const HostedNames *names, const char *name, size_t len);
uint64_t hosted_names_module_bit(const HostedNames *names);
unsigned hosted_names_module(const HostedNames *names);

HostedScope hosted_names_enter(HostedNames *names);
void hosted_names_leave(HostedNames *names, HostedScope scope);
int hosted_names_add_local(HostedNames *names, const char *name, VType value, int is_const, const Stmt *decl);
int hosted_names_add_global(HostedNames *names, const Stmt *decl, VType value);
HostedSymbol *hosted_names_global(HostedNames *names, const Stmt *decl);
const Stmt *hosted_names_global_slot(const HostedNames *names, const char *name);
const HostedSymbol *hosted_names_local(const HostedNames *names, const char *name);
const HostedSymbol *hosted_names_current(const HostedNames *names, const char *name);
const HostedSymbol *hosted_names_symbol(const HostedNames *names, const char *name);
VType hosted_names_value(const HostedNames *names, const char *name);
HostedRefStatus hosted_names_typed(const HostedNames *names, const char *name, WType prefix, VType *value);
WType hosted_names_fixed_prefix(const HostedNames *names, const Expr *expr);
HostedReceiver hosted_resolve_receiver(const HostedNames *names, const Program *program, const char *name);

#endif
