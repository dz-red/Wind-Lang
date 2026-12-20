// SPDX-License-Identifier: GPL-3.0-only

#include <stdlib.h>
#include <string.h>

#include "sema/hostednames.h"
#include "sema/signature.h"
#include "sema/expression.h"
#include "modules/modules.h"

struct HostedNames {
    HostedSymbol globals[MAX_HOSTED_SYMBOLS], locals[MAX_HOSTED_SYMBOLS];
    const Stmt *functions[MAX_HOSTED_SYMBOLS];
    int nglobals, nlocals, nfunctions, first_local;
    unsigned module;
    SymbolId next_id;
    const Program *program;
    const Stmt *function;
};

HostedNames *hosted_names_create(void) {
    HostedNames *names = calloc(1, sizeof *names);
    if (!names) { perror("calloc"); exit(1); }
    return names;
}

void hosted_names_destroy(HostedNames *names) {
    free(names);
}

int hosted_names_family(const HostedNames *names, const char *name, const Stmt **result) {
    return wind_function_family(names->program, names->module, names->function, name, result, MAX_HOSTED_SYMBOLS);
}

int hosted_names_function_index(const HostedNames *names, const Stmt *function) {
    for (int i = 0; i < names->nfunctions; i++)
        if (names->functions[i] == function) return i;
    return -1;
}

void hosted_names_set_module(HostedNames *names, unsigned module) { names->module = module; }
void hosted_names_set_function(HostedNames *names, const Stmt *function) { names->function = function; }
const Stmt *hosted_names_current_function(const HostedNames *names) { return names->function; }
uint64_t hosted_names_module_bit(const HostedNames *names) { return UINT64_C(1) << names->module; }
unsigned hosted_names_module(const HostedNames *names) { return names->module; }

const ModuleAlias *hosted_names_alias(const HostedNames *names, const char *name, size_t len) {
    return wind_module_alias(names->program, names->module, name, len);
}

int hosted_names_register_functions(HostedNames *names, const Program *program, WindDiagnostics *diags) {
    if (!wind_check_function_names(program, diags, 1)) return 0;
    names->program = program;
    names->next_id = (SymbolId)program->body.n;
    const WindSource *source = NULL;
    for (int i = 0; i < program->body.n; i++) {
        const Stmt *func = program->body.items[i];
        if (func->kind != ST_FUNC) continue;
        if (func->source) source = func->source;
        const char *message = NULL;
        if (names->nfunctions == MAX_HOSTED_SYMBOLS) message = "too many functions";
        else if (func->as.func.nparams > MAX_HOSTED_SYMBOLS) message = "too many parameters";
        if (message) {
            wind_diag_emit(diags, &(WindDiagnostic){
                .code = WD_CODEGEN, .source = source, .message = message,
                .primary = {.line = func->line, .col = func->col}
            });
            return 0;
        }
        if (!wind_check_signature(func, diags, WD_CODEGEN, WD_RETURN)) return 0;
        names->functions[names->nfunctions++] = func;
    }
    return 1;
}

HostedScope hosted_names_enter(HostedNames *names) {
    HostedScope scope = {names->nlocals, names->first_local};
    names->first_local = scope.first;
    return scope;
}

void hosted_names_leave(HostedNames *names, HostedScope scope) {
    names->nlocals = scope.first;
    names->first_local = scope.parent;
}

static int add(HostedNames *names, HostedSymbol *symbols, int *count, const char *name, VType value, int is_const) {
    if (*count == MAX_HOSTED_SYMBOLS) return 0;
    symbols[(*count)++] = (HostedSymbol){name, value, is_const, ++names->next_id};
    return 1;
}

int hosted_names_add_local(HostedNames *names, const char *name, VType value, int is_const) {
    return add(names, names->locals, &names->nlocals, name, value, is_const);
}

int hosted_names_add_global(HostedNames *names, const Stmt *decl, VType value) {
    if (names->nglobals == MAX_HOSTED_SYMBOLS) return 0;
    names->globals[names->nglobals++] = (HostedSymbol){decl->as.decl.name, value, decl->as.decl.is_const, decl->symbol};
    return 1;
}

HostedSymbol *hosted_names_global(HostedNames *names, const Stmt *decl) {
    for (int i = 0; decl && i < names->nglobals; i++)
        if (names->globals[i].id == decl->symbol) return &names->globals[i];
    return NULL;
}

const Stmt *hosted_names_global_slot(const HostedNames *names, const char *name) {
    return names->program ? wind_find_global(names->program, names->module, name) : NULL;
}

static const HostedSymbol *find(const HostedSymbol *symbols, int count, int first, const char *name) {
    for (int i = count; i-- > first;)
        if (!strcmp(symbols[i].name, name)) return &symbols[i];
    return NULL;
}

const HostedSymbol *hosted_names_local(const HostedNames *names, const char *name) {
    return find(names->locals, names->nlocals, 0, name);
}

const HostedSymbol *hosted_names_current(const HostedNames *names, const char *name) {
    return find(names->locals, names->nlocals, names->first_local, name);
}

const HostedSymbol *hosted_names_symbol(const HostedNames *names, const char *name) {
    const HostedSymbol *symbol = hosted_names_local(names, name);
    if (symbol) return symbol;
    const Stmt *decl = hosted_names_global_slot(names, name);
    for (int i = 0; decl && i < names->nglobals; i++)
        if (names->globals[i].id == decl->symbol) return &names->globals[i];
    return NULL;
}

VType hosted_names_value(const HostedNames *names, const char *name) {
    const HostedSymbol *symbol = hosted_names_symbol(names, name);
    return symbol ? symbol->value : vt_scalar(WT_UNKNOWN);
}

HostedRefStatus hosted_names_typed(const HostedNames *names, const char *name, WType prefix, VType *value) {
    *value = hosted_names_value(names, name);
    if (value->elem == WT_UNKNOWN) return HOSTED_REF_UNDECLARED;
    return wind_typed_reference(*value, prefix) ? HOSTED_REF_BOUND : HOSTED_REF_WRONG_TYPE;
}

static int has_value(const void *ctx, const char *name) { return hosted_names_symbol(ctx, name) != NULL; }

WType hosted_names_fixed_prefix(const HostedNames *names, const Expr *expr) {
    return wind_fixed_prefix(expr, has_value, names);
}

HostedReceiver hosted_resolve_receiver(const HostedNames *names, const Program *program, const char *name) {
    HostedReceiver result = {.type = WT_UNKNOWN, .value = hosted_names_symbol(names, name)};
    uint64_t scope = hosted_names_module_bit(names);
    if (program)
        for (int i = 0; i < program->nc_imports; i++) {
            const CImport *im = &program->c_imports[i];
            if ((((im->hosted_visible & scope) && !strcmp(im->name, name)) ||
                 ((im->package_visible & scope) && !strcmp(im->package_local_name, name))) &&
                (!result.binding || !im->package_module)) {
                result.binding = im;
                if (!im->package_module) break;
            }
        }
    if (result.value) result.kind = HR_VALUE;
    else if (result.binding) result.kind = HR_FFI;
    else {
        TypeId type = wind_builtin_type((TypeSyntax){.spelling = name});
        if (wind_is_fixed_integer(type)) {
            result.kind = HR_TYPE;
            result.type = type;
        }
    }
    return result;
}
