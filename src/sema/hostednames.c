// SPDX-License-Identifier: GPL-3.0-only

#include <stdlib.h>
#include <string.h>

#include "sema/hostednames.h"

enum { MAX_HOSTED_SYMBOLS = 256 };

struct HostedNames {
    HostedSymbol globals[MAX_HOSTED_SYMBOLS], locals[MAX_HOSTED_SYMBOLS];
    const Stmt *functions[MAX_HOSTED_SYMBOLS];
    int nglobals, nlocals, nfunctions, first_local;
    unsigned module;
};

HostedNames *hosted_names_create(void) {
    HostedNames *names = calloc(1, sizeof *names);
    if (!names) { perror("calloc"); exit(1); }
    return names;
}

void hosted_names_destroy(HostedNames *names) {
    free(names);
}

const Stmt *hosted_names_function(const HostedNames *names, const char *name) {
    for (int i = 0; i < names->nfunctions; i++)
        if ((names->functions[i]->as.func.hosted_visible & hosted_names_module_bit(names)) &&
            !strcmp(names->functions[i]->as.func.name, name)) return names->functions[i];
    return NULL;
}

int hosted_names_function_index(const HostedNames *names, const Stmt *function) {
    for (int i = 0; i < names->nfunctions; i++)
        if (names->functions[i] == function) return i;
    return -1;
}

void hosted_names_set_module(HostedNames *names, unsigned module) { names->module = module; }
uint64_t hosted_names_module_bit(const HostedNames *names) { return UINT64_C(1) << names->module; }

int hosted_names_register_functions(HostedNames *names, const Program *program, WindDiagnostics *diags,
                                    int (*check_signature)(const Stmt *, WindDiagnostics *)) {
    const WindSource *source = NULL;
    for (int i = 0; i < program->body.n; i++) {
        const Stmt *func = program->body.items[i];
        if (func->kind != ST_FUNC) continue;
        if (func->source) source = func->source;
        const char *message = NULL;
        char duplicate[256];
        if (names->nfunctions == MAX_HOSTED_SYMBOLS) message = "too many functions";
        else if (func->as.func.nparams > MAX_HOSTED_SYMBOLS) message = "too many parameters";
        else for (int j = 0; j < names->nfunctions; j++) {
            const Stmt *other = names->functions[j];
            if (!(func->as.func.hosted_visible & other->as.func.hosted_visible) ||
                strcmp(func->as.func.name, other->as.func.name)) continue;
            snprintf(duplicate, sizeof duplicate, func->as.func.hosted_module == other->as.func.hosted_module ?
                     "duplicate function name `%s`" : "name conflict: function `%s` is visible from multiple modules",
                     func->as.func.name);
            message = duplicate;
            break;
        }
        if (message) {
            wind_diag_emit(diags, &(WindDiagnostic){
                .code = WD_CODEGEN, .source = source, .message = message,
                .primary = {.line = func->line, .col = func->col}
            });
            return 0;
        }
        if (!check_signature(func, diags)) return 0;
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

static int add(HostedSymbol *symbols, int *count, const char *name, VType value) {
    if (*count == MAX_HOSTED_SYMBOLS) return 0;
    symbols[(*count)++] = (HostedSymbol){name, value};
    return 1;
}

int hosted_names_add_local(HostedNames *names, const char *name, VType value) {
    return add(names->locals, &names->nlocals, name, value);
}

int hosted_names_add_global(HostedNames *names, const char *name, VType value) {
    return add(names->globals, &names->nglobals, name, value);
}

const HostedSymbol *hosted_names_globals(const HostedNames *names, int *count) {
    *count = names->nglobals;
    return names->globals;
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

VType hosted_names_value(const HostedNames *names, const char *name) {
    const HostedSymbol *symbol = hosted_names_local(names, name);
    if (!symbol) symbol = find(names->globals, names->nglobals, 0, name);
    return symbol ? symbol->value : vt_scalar(WT_UNKNOWN);
}

HostedRefStatus hosted_names_typed(const HostedNames *names, const char *name, WType prefix, VType *value) {
    *value = hosted_names_value(names, name);
    if (value->elem == WT_UNKNOWN) return HOSTED_REF_UNDECLARED;
    return value->elem == prefix ? HOSTED_REF_BOUND : HOSTED_REF_WRONG_TYPE;
}

WType hosted_names_fixed_prefix(const HostedNames *names, const Expr *expr) {
    if (expr->kind != EX_DOT || expr->as.dot.obj->kind != EX_IDENT) return WT_UNKNOWN;
    const char *name = expr->as.dot.obj->as.ident;
    if (hosted_names_value(names, name).elem != WT_UNKNOWN) return WT_UNKNOWN;
    return hosted_base_type(wind_fixed_integer_type(name));
}
