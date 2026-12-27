// SPDX-License-Identifier: GPL-3.0-only

#ifndef WIND_AST_H
#define WIND_AST_H

#include <stdio.h>
#include "lexer/lexer.h"
#include "diagnostics/errors.h"
#include "ffi/cimports.h"
#include "common/types.h"
#include "common/nameindex.h"

typedef unsigned SymbolId;

/* Visibility sets are owned by the merged entry Program, not AST nodes. */
typedef struct WindVisibility WindVisibility;

typedef enum {
    EX_INT,
    EX_FRAC,
    EX_STR,
    EX_INTERP,
    EX_IDENT,
    EX_TYPED,
    EX_DOT,
    EX_CALL,
    EX_INDEX,
    EX_LIST,
    EX_DICT,
    EX_STRUCT,
    EX_GROUP,
    EX_UNARY,
    EX_BINARY,
} ExprKind;

typedef struct Expr Expr;
typedef struct Stmt Stmt;
typedef enum { WIND_CONVERT_NONE, WIND_CONVERT_BOOL, WIND_CONVERT_FRAC_TO_INT } WindConversion;
typedef struct { TypeId type; WindConversion result_conversion; } WindStorePlan;
typedef struct { TypeId owner; int slot; int reference; } WindFieldRef;

typedef enum { WIND_PLACE_NONE, WIND_PLACE_SLOT, WIND_PLACE_FIELD, WIND_PLACE_ELEMENT, WIND_PLACE_INDIRECT } WindPlaceKind;
typedef struct {
    WindPlaceKind kind;
    const Expr *root;
    const Expr *list_slot;
    int read_only;
} WindPlace;

typedef struct {
    const Stmt *target;
    const Expr *receiver;
    const char *runtime;
    int nargs;
    SymbolId dispatch;
    enum { WIND_CALL_DIRECT, WIND_CALL_LIST_ADD, WIND_CALL_DICT_HAS, WIND_CALL_JSON_ENCODE, WIND_CALL_CONSOLE,
           WIND_CALL_FIXED_CAST, WIND_CALL_ADDR, WIND_CALL_DEREF, WIND_CALL_OBJECT_NEW,
           WIND_CALL_OBJECT, WIND_CALL_SUPER, WIND_CALL_DISPATCH, WIND_CALL_RELEASE } form;
} WindCallPlan;

struct Expr {
    ExprKind kind;
    int line, col;
    SymbolId symbol;
    WindCallPlan call_plan;
    WindPlace place;
    const Stmt *global_slot;
    WindOwnership ownership;
    TypeId sync_type;
    SymbolId consumed_resource;
    int move, freeze;
    const Stmt *task_worker;
    uint64_t array_bound;
    TypeId resolved_type;
    WindConversion implicit_conversion;
    VType resolved_view;
    int sem_checked, record_field, null_literal;
    int binding_const;
    WindFieldRef field;
    struct { uint64_t magnitude; int overflow, is_bool; } integer;
    struct {
        int constant, place_depth, address_depth, self;
        int64_t value;
    } scalar;
    union {
        long   ival;
        double fval;
        char  *sval;
        struct { char **lits; Expr **exprs; WindRange *ranges; int n; } interp;
        char  *ident;
        struct { TypeSyntax type; char *name; } typed;
        struct { Expr *obj; char *field; } dot;
        struct { Expr *callee; Expr **args; int nargs; } call;
        struct { Expr *coll; Expr *idx; } index;
        struct { Expr **items; int n; } list;
        struct { Expr **keys; Expr **vals; int n; } dict;
        struct { char **names; Expr **values; int *slots; int n; } structure;
        struct { Expr *inner; } group;
        struct { TokenKind op; Expr *e; } unary;
        struct { TokenKind op; Expr *l, *r; } binary;
    } as;
};

typedef enum {
    DT_SCALAR,
    DT_LIST,
    DT_DICT,
    DT_ARRAY,
    DT_INFER,
} DeclKind;

typedef struct {
    DeclKind  kind;
    TypeSyntax base;
    TypeSyntax key;
    TypeSyntax val;
    Expr     *array_size;
    unsigned list_depth;
    TypeId nominal;
    TypeId canonical;
} DeclType;

typedef struct { Stmt **items; int n; WindRange range; } Block;
typedef struct { TypeSyntax type; char *name; WindRange range; TypeId resolved; SymbolId symbol; } Param;
typedef enum { WIND_NOMINAL_STRUCT, WIND_NOMINAL_CLASS, WIND_NOMINAL_INTERFACE } WindNominalKind;
typedef enum { WIND_PUBLIC, WIND_PRIVATE, WIND_PROTECTED } WindAccess;
typedef enum { WIND_STATIC = 1, WIND_VIRTUAL = 2, WIND_OVERRIDE = 4, WIND_ABSTRACT = 8 } WindMemberFlags;
typedef enum { WIND_FUNC_INTERNAL, WIND_FUNC_EXTERN, WIND_FUNC_EXPORT } WindFuncLinkage;
typedef struct { Expr *path; Expr *handler; } Route;
typedef struct { Expr *cond; Block body; } IfClause;

typedef enum {
    ST_VAR_DECL,
    ST_ASSIGN,
    ST_IF,
    ST_LOCK,
    ST_WHILE,
    ST_REPEAT,
    ST_LOOP,
    ST_FOR,
    ST_FUNC,
    ST_RETURN,
    ST_BREAK,
    ST_CONTINUE,
    ST_TRY,
    ST_THROW,
    ST_DEFER,
    ST_HTTP_SERVE,
    ST_EXPR,
} StmtKind;

struct Stmt {
    StmtKind kind;
    int line, col;
    const WindSource *source;
    SymbolId symbol;
    unsigned module;
    WindVisibility *visible;
    TypeId scalar_type;
    const Stmt *task_worker;
    uint64_t scalar_count;
    union {
        struct { int is_global, is_const; DeclType dtype; char *name; Expr *init; VType view; } decl;
        struct { Expr *target; TokenKind op; Expr *value; WindStorePlan plan; } assign;
        struct { IfClause *clauses; int nclauses; Block else_b; int has_else; } iff;
        struct { Expr *cond; Block body; } whilel;
        struct { Expr *count; Block body; } repeatl;
        struct { char *var; Expr *coll; Block body; } loopl;
        struct { char *var; Expr *from; Expr *to; Block body; } forr;
        struct {
            char *name;
            Param *params;
            int nparams;
            TypeSyntax ret;
            TypeId result_type;
            Block body;
            WindRange name_range;
            WindFuncLinkage linkage;
            unsigned hosted_module;
            WindVisibility *hosted_visible;
            char *member_owner;
            TypeId owner_type;
            int constructor;
            WindAccess access;
            unsigned flags;
            int object_receiver, no_body;
            int worker, worker_reachable;
            unsigned receiver_required, receiver_checked, lock_reachable;
            SymbolId virtual_slot;
            SymbolId self_symbol;
            uint64_t address_result;
            uint64_t address_capture;
        } func;
        struct { Expr *value; WindRange range; int constructor_result; } ret;
        struct { Block body; char *catch_var; Block catch_b; } tryc;
        struct { Expr *value; } throwc;
        struct { Block body; int function_scope; } defer;
        struct { Expr *port; Route *routes; int nroutes; Block body; } serve;
        struct { Expr *expr; } expr;
    } as;
};

typedef struct {
    char *module;
    char **names;
    int    nnames;
    WindRange range;
    char *alias;
} Import;

typedef struct { char *name, *member; unsigned owner, target; int native_member; } ModuleAlias;

typedef struct {
    Param *fields;
    int nfields;
    char *name;
    const WindSource *source;
    WindRange range;
    TypeId id;
    int order;
    size_t leaves;
    int equatable, graph_visiting;
    char c_name[48];
    unsigned module;
    WindVisibility *visible;
    WindNominalKind kind;
    int abstract;
    TypeSyntax *parents;
    int nparents;
    TypeId base;
    WindAccess *field_access;
    Stmt **static_fields;
    WindAccess *static_access;
    int nstatic;
    const Stmt **dispatch;
} WindStruct;

enum { WIND_MAX_NATIVE_IMPORTS = 16 };

typedef struct {
    char *name;
    const WindSource *source;
    WindRange range;
    const WindCModule *api;
    WindVisibility *hosted_visible;
    unsigned package_module;
} NativeImport;

typedef enum {
    WIND_TARGET_UNSPECIFIED = 0,
    WIND_TARGET_HOSTED,
    WIND_TARGET_FREESTANDING,
} WindTargetMode;

typedef struct {
    WindTargetMode mode;
    WindRange range;
} WindTargetDecl;

enum { WIND_FS_ALLOC = 1, WIND_FS_FREE = 2, WIND_FS_DEFER_ALLOC = 4 };

typedef struct {
    WindTargetDecl target;
    Block body;
    NativeImport native_imports[WIND_MAX_NATIVE_IMPORTS];
    int nnative;
    Import *imports;
    int nimports;
    ModuleAlias *aliases;
    int naliases;
    WindStruct *structures;
    int nstructures;
    unsigned freestanding_services;
    int freestanding_memcheck;
    int threads;
    WindTypeTable type_table;
    const WindSource **module_sources;
    unsigned nmodules;
    WindVisibility *visibility_sets;
    Stmt **globals;
    int nglobals;
    WindNameIndex function_names, nominal_names;
} Program;

int wind_visibility_has(const WindVisibility *set, unsigned module);
int wind_visibility_intersects(const WindVisibility *a, const WindVisibility *b);
void wind_visibility_add(Program *p, WindVisibility **set, unsigned module);
void wind_visibility_union(Program *p, WindVisibility **dst, const WindVisibility *src);
unsigned wind_module_for_source(const Program *p, const WindSource *source);

int ast_qualified_name(const Expr *expr, char *out, size_t capacity);

Expr *ast_int   (long v,   int line, int col);
Expr *ast_frac  (double v, int line, int col);
Expr *ast_str   (char *raw,int line, int col);
Expr *ast_interp(char **lits, Expr **exprs, WindRange *ranges, int n, int line, int col);
Expr *ast_ident (char *nm, int line, int col);
Expr *ast_typed (TypeSyntax t, char *nm, int line, int col);
Expr *ast_dot   (Expr *obj, char *field, int line, int col);
Expr *ast_call  (Expr *callee, Expr **args, int nargs, int line, int col);
Expr *ast_index (Expr *coll, Expr *idx, int line, int col);
Expr *ast_list  (Expr **items, int n, int line, int col);
Expr *ast_dict  (Expr **keys, Expr **vals, int n, int line, int col);
Expr *ast_group (Expr *inner, int line, int col);
Expr *ast_unary (TokenKind op, Expr *e, int line, int col);
Expr *ast_binary(TokenKind op, Expr *l, Expr *r, int line, int col);

Stmt *ast_stmt(StmtKind kind, int line, int col);

void block_push(Block *b, Stmt *s);
void exprvec_push(Expr ***arr, int *n, int *cap, Expr *e);

void ast_free_expr(Expr *e);
void ast_free_stmt(Stmt *s);
void ast_free_block(Block *b);
int ast_block_returns(const Block *block);
void ast_free_program(Program *p);

void ast_dump_program(const Program *p, FILE *out);

#endif
