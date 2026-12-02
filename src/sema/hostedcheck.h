// SPDX-License-Identifier: GPL-3.0-only

#ifndef WIND_HOSTEDCHECK_H
#define WIND_HOSTEDCHECK_H

#include "sema/hostedtypes.h"

typedef struct {
    WType type;
    int normalize_bool;
} HostedValuePlan;

typedef enum {
    HOSTED_STORE_VARIABLE, HOSTED_STORE_INTEGER, HOSTED_STORE_FIELD, HOSTED_STORE_INDEX
} HostedStoreKind;

typedef struct {
    HostedStoreKind kind;
    WType type;
    VType collection;
} HostedAssignment;

typedef struct {
    WType operand;
    WType expected;
} HostedConversion;

typedef struct {
    int arg_index[WIND_C_MAX_PARAMS], callback[WIND_C_MAX_PARAMS];
    unsigned source_buffers[WIND_C_MAX_PARAMS];
    int has_callback, has_resources;
} HostedBindingPlan;

int wind_check_hosted_imported_unit(const Program *program, WindDiagnostics *diags);
int wind_check_hosted_unit(const Program *program, WindDiagnostics *diags, int wgc);
int hosted_check_error(const HostedTypeQuery *q, const char *format, ...)
#if defined(__GNUC__)
    __attribute__((format(printf, 2, 3)))
#endif
    ;
int hosted_check_plain_value(const HostedTypeQuery *q, WType type, const char *context);
int hosted_check_binding_call(const HostedTypeQuery *q, const HostedNames *names,
                              const Expr *call, const WindCFunction *binding, int in_try, HostedBindingPlan *plan);
int hosted_check_interpolation(const HostedTypeQuery *q, const HostedNames *names, const Expr *expr, WType type);
int hosted_printable(WType type);
int hosted_block_has_try(const Block *block);
int hosted_array_size(const HostedTypeQuery *q, const Expr *expr, int64_t *size);
int hosted_register_globals(HostedTypes *types, HostedNames *names, const Program *program, WindDiagnostics *diags);
int hosted_local_decl_type(const HostedTypeQuery *q, const HostedNames *names, const Stmt *stmt,
                           int check_bindings, VType *type, int *redeclared);
int hosted_member_decl(const HostedTypeQuery *q, const HostedNames *names, const Stmt *stmt,
                       Expr *owner, Expr *member, Stmt *replacement);
int wind_check_hosted_signature(const Stmt *func, WindDiagnostics *diags);
int wind_check_hosted_call(const HostedTypeQuery *q, const Stmt *func, int nargs);
int wind_check_hosted_argument(const HostedTypeQuery *q, const Stmt *func, int index,
                               const Expr *arg, HostedValuePlan *plan);
int wind_check_hosted_return(const HostedTypeQuery *q, const Stmt *func, const Stmt *stmt,
                             HostedValuePlan *plan);
int hosted_check_fixed_match(const HostedTypeQuery *q, WType want, WType have);
int hosted_check_collection_value(const HostedTypeQuery *q, WType want, WType have, const char *role);
int hosted_check_dictionary_value(const HostedTypeQuery *q, WType want, const Expr *expr, const char *role);
int hosted_check_index(const HostedTypeQuery *q, const Expr *index, CKind kind);
int hosted_check_unary(const HostedTypeQuery *q, const Expr *expr, WType operand);
int hosted_check_binary(const HostedTypeQuery *q, const Expr *expr, HostedBinaryType type);
int hosted_check_conversion(const HostedTypeQuery *q, const Expr *call, WType target,
                            HostedConversion *plan);
int hosted_check_initializer(const HostedTypeQuery *q, const Expr *expr, WType want);
int hosted_check_assignment(const HostedTypeQuery *q, const Stmt *stmt, HostedAssignment *plan);
int hosted_value_compatible(WType want, WType have);

#endif
