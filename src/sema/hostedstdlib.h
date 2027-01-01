// SPDX-License-Identifier: GPL-3.0-only
#ifndef WIND_STDLIB_TYPES_H
#define WIND_STDLIB_TYPES_H

#include "common/types.h"

typedef struct {
    const char *module, *name, *entry;
    TypeId result;
    int nargs;
    TypeId args[3];
} StdlibFunction;

typedef enum {
    HOSTED_NO_MODULE, HOSTED_TIME, HOSTED_FILE, HOSTED_HTTP, HOSTED_JSON, HOSTED_JSON_VALUE
} HostedBuiltinModule;

typedef struct {
    HostedBuiltinModule module;
    const char *name, *entry;
    TypeId result;
    int nargs;
} HostedBuiltin;

const StdlibFunction *hosted_shared_method(TypeId type, const char *name);
const StdlibFunction *hosted_stdlib_function(const char *module, const char *name);
HostedBuiltinModule hosted_builtin_module(const char *name);
const HostedBuiltin *hosted_builtin_method(HostedBuiltinModule module, const char *name);

#endif
