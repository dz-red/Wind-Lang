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
    WType target;
} HostedConversion;

typedef struct {
    int arg_index[WIND_C_MAX_PARAMS], callback[WIND_C_MAX_PARAMS];
    unsigned source_buffers[WIND_C_MAX_PARAMS];
    int has_callback, has_resources;
} HostedBindingPlan;

typedef struct HostedAnalysis HostedAnalysis;
typedef struct {
    VType type;
    int redeclared, member;
} HostedDeclaration;

typedef struct {
    WindCFunction function;
    HostedBindingPlan plan;
} HostedBindingCall;

HostedAnalysis *wind_analyze_hosted(const Program *program, WindDiagnostics *diags, int wgc);
void hosted_analysis_destroy(HostedAnalysis *analysis);
HostedNames *hosted_analysis_names(const HostedAnalysis *analysis);
HostedTypes *hosted_analysis_types(const HostedAnalysis *analysis);
const HostedDeclaration *hosted_analysis_declaration(const HostedAnalysis *analysis, const Stmt *stmt);
const HostedAssignment *hosted_analysis_assignment(const HostedAnalysis *analysis, const Stmt *stmt);
const int64_t *hosted_analysis_array_size(const HostedAnalysis *analysis, const Expr *expr);
const HostedConversion *hosted_analysis_conversion(const HostedAnalysis *analysis, const Expr *call);
const HostedBindingCall *hosted_analysis_binding(const HostedAnalysis *analysis, const Expr *call);
const Stmt *hosted_analysis_function(const HostedAnalysis *analysis, const Expr *call);
const HostedBinaryType *hosted_analysis_binary(const HostedAnalysis *analysis, const Expr *expr);
const WType *hosted_analysis_unary(const HostedAnalysis *analysis, const Expr *expr);
int hosted_analysis_has_try(const HostedAnalysis *analysis, const Block *body);

int wind_check_hosted_imported_unit(const Program *program, WindDiagnostics *diags);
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
void hosted_member_stmt(const Stmt *stmt, Expr *owner, Expr *member, Stmt *replacement);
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
