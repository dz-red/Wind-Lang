// SPDX-License-Identifier: GPL-3.0-only

#include <stdarg.h>
#include <stdlib.h>
#include <string.h>

#include "common/fixedint.h"
#include "sema/hostedtypes.h"
#include "sema/hostedcheck.h"
#include "sema/signature.h"
#include "sema/nominal.h"
#include "sema/expression.h"
#include "sema/hostedstdlib.h"

struct HostedTypes {
    const Program *program;
    const HostedNames *names;
    WindTypeTable *table;
    int has_records, nrecords, nresources;
    const WindCRecord *records[WT_C_RESOURCE_BASE - WT_C_RECORD_BASE];
    const WindCResource *resources[256];
};

HostedTypes *hosted_types_create(const Program *program, const HostedNames *names) {
    HostedTypes *types = calloc(1, sizeof *types);
    if (!types) { perror("calloc"); exit(1); }
    types->program = program;
    types->table = &((Program *)program)->type_table;
    types->names = names;
    for (int i = 0; i < program->nnative; i++)
        if (program->native_imports[i].api->nrecords) types->has_records = 1;
    return types;
}

void hosted_types_destroy(HostedTypes *types) {
    free(types);
}

const Program *hosted_types_program(const HostedTypes *types) { return types->program; }

TypeId hosted_type_id(HostedTypes *types, VType v) {
    if (v.ck != CK_LIST && v.ck != CK_DICT) return v.elem;
    return wind_intern_type(types->table, (WindTypeShape){
        .kind = v.ck == CK_LIST ? WIND_TYPE_LIST : WIND_TYPE_DICT, .element = v.elem,
        .key = v.ck == CK_LIST ? WT_UNKNOWN : v.key});
}

VType hosted_type_view(const HostedTypes *types, TypeId id) {
    const WindTypeShape *shape = wind_type_shape(types->table, id);
    if (!shape || shape->declaration || shape->kind == WIND_TYPE_SHARED) return vt_scalar(id);
    if (shape->kind == WIND_TYPE_ARRAY) return (VType){CK_ARRAY, shape->element, WT_UNKNOWN};
    return (VType){shape->kind == WIND_TYPE_LIST ? CK_LIST : CK_DICT, shape->element, shape->key};
}

static WType type_error(const HostedTypeQuery *q, const char *fmt, ...) {
    char message[256];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(message, sizeof message, fmt, ap);
    va_end(ap);
    wind_diag_emit(q->diags, &(WindDiagnostic){
        .code = WD_CODEGEN, .source = q->source, .primary = hosted_type_range(q), .message = message
    });
    return WT_ERROR;
}

const WindCRecord *hosted_record_type(const HostedTypes *types, WType type) {
    return type >= WT_C_RECORD_BASE && type < (WType)(WT_C_RECORD_BASE + types->nrecords)
        ? types->records[type - WT_C_RECORD_BASE] : NULL;
}

const char *hosted_type_name(const HostedTypes *types, WType type) {
    const WindStruct *s = wind_nominal_by_id(types->program, type);
    if (s) return s->name;
    if (type == WT_NULL) return "null";
    if (type == WT_THREAD) return "Thread";
    if (wind_shared_type(type)) return wind_builtin_type_name(type);
    const WindTypeShape *shape = wind_type_shape(types->table, type);
    if (shape && shape->kind == WIND_TYPE_SHARED) {
        static _Thread_local char names[8][128];
        static _Thread_local unsigned index;
        char *name = names[index++ % (sizeof names / sizeof *names)];
        const char *kind = shape->key == WT_ATOMIC_INT ? "Atomic" : shape->key == WT_MUTEX_INT ? "Mutex" : "Channel";
        const char *ownership = shape->length == WIND_UNIQUE ? "unique<" : shape->length == WIND_FROZEN ? "frozen<" : "";
        snprintf(name, sizeof names[0], "%s<%s%.96s%s>", kind, ownership,
                 hosted_type_name(types, shape->element), *ownership ? ">" : "");
        return name;
    }
    if (type >= WT_C_RESOURCE_BASE && type < (WType)(WT_C_RESOURCE_BASE + types->nresources))
        return wind_c_resource_name(types->resources[type - WT_C_RESOURCE_BASE]);
    const WindCRecord *record = hosted_record_type(types, type);
    if (record) return record->c_type;
    switch (type) {
        case WT_I32: return "i32";
        case WT_U32: return "u32";
        case WT_U8:  return "u8";
        case WT_INT: return "int";
        case WT_FRAC: return "frac";
        case WT_STR: return "str";
        case WT_BOOL: return "bool";
        case WT_JSON: return "json";
        case WT_VOID: return "void";
        default: return "unknown";
    }
}

const WindStruct *hosted_structure(const HostedTypes *types, TypeId id) {
    return wind_struct_by_id(types->program, id);
}

int hosted_structure_field(const HostedTypeQuery *q, const Expr *e, TypeId *type, int *slot, TypeId *owner) {
    *owner = hosted_expr_type(q, e->as.dot.obj, WT_UNKNOWN);
    if (*owner == WT_ERROR) return -1;
    const WindStruct *s = wind_nominal_by_id(q->types->program, *owner);
    if (!s) return 0;
    int status = wind_resolve_field(q->types->program, (Expr *)e, *owner, type);
    if (status < 0) {
        type_error(q, "%s '%s' has no field '%s'", s->kind == WIND_NOMINAL_STRUCT ? "structure" : "type", s->name, e->as.dot.field);
        return -1;
    }
    const WindStruct *decl = wind_nominal_by_id(q->types->program, e->field.owner);
    if (!wind_member_access(q->types->program, hosted_names_current_function(q->types->names), decl->id, *owner,
                            decl->field_access[e->field.slot])) {
        type_error(q, "field '%s' is not accessible", e->as.dot.field);
        return -1;
    }
    *slot = e->field.slot;
    return 1;
}

WType hosted_native_return_type(const char *name) {
    static const char *const names[] = {
        "acos", "asin", "atan", "atan2", "ceil", "cos", "exp", "fabs", "floor",
        "fmod", "hypot", "log", "log10", "pow", "round", "sin", "sqrt", "tan"
    };
    for (size_t i = 0; i < sizeof names / sizeof *names; i++)
        if (!strcmp(names[i], name)) return WT_FRAC;
    return WT_UNKNOWN;
}

const WindCResource *hosted_resource_type(const HostedTypes *types, TypeId type) {
    return type >= WT_C_RESOURCE_BASE && (int)type - WT_C_RESOURCE_BASE < types->nresources ?
        types->resources[type - WT_C_RESOURCE_BASE] : NULL;
}

WType hosted_c_value_type(const HostedTypeQuery *q, TokenKind kind, const WindCRecord *record,
                         const WindCResource *resource) {
    HostedTypes *types = q->types;
    if (resource) {
        int i = 0;
        while (i < types->nresources && types->resources[i] != resource) i++;
        if (i == types->nresources) {
            if (i == (int)(sizeof types->resources / sizeof *types->resources))
                return type_error(q, "too many C resource types");
            types->resources[types->nresources++] = resource;
        }
        return (WType)(WT_C_RESOURCE_BASE + i);
    }
    if (!record) return hosted_base_type(kind);
    int i = 0;
    while (i < types->nrecords && types->records[i] != record) i++;
    if (i == types->nrecords) {
        if (i == (int)(sizeof types->records / sizeof *types->records))
            return type_error(q, "too many C record types");
        types->records[types->nrecords++] = record;
    }
    return (WType)(WT_C_RECORD_BASE + i);
}

WType hosted_c_result_type(const HostedTypeQuery *q, const WindCFunction *function) {
    if (function->discard_result) return WT_VOID;
    if (function->copy_string) return WT_STR;
    return hosted_c_value_type(q, function->result, function->result_record, function->result_resource);
}

static const NativeImport *package_alias_binding(const HostedTypeQuery *q, const char *name, const char *member) {
    const Program *program = q->types->program;
    const ModuleAlias *alias = hosted_names_alias(q->types->names, name, strlen(name));
    if (!program || !alias || alias->member) return NULL;
    for (int i = 0; alias->native_member!=2 && i < program->body.n; ++i) {
        const Stmt *stmt = program->body.items[i];
        if (stmt->kind == ST_FUNC && stmt->as.func.hosted_module == alias->target &&
            !stmt->as.func.member_owner && !strcmp(stmt->as.func.name, member)) return NULL;
    }
    for (int i = 0; i < program->nnative; ++i)
        if (program->native_imports[i].package_module == alias->target && alias->target)
            return &program->native_imports[i];
    return NULL;
}

int hosted_binding_function(const HostedTypeQuery *q, const Expr *callee, const WindCFunction **result) {
    *result = NULL;
    const NativeImport *import = NULL;
    const char *member = NULL;
    if (callee->kind == EX_IDENT) {
        const char *name = callee->as.ident;
        const ModuleAlias *alias = hosted_names_alias(q->types->names, name, strlen(name));
        if (!alias || alias->native_member!=1) return 1;
        member = alias->member;
        const Program *program = q->types->program;
        for (int i = 0; i < program->nnative; ++i)
            if (program->native_imports[i].package_module == alias->target) import = &program->native_imports[i];
    } else if (callee->kind == EX_DOT && callee->as.dot.obj->kind == EX_IDENT) {
        const char *name = callee->as.dot.obj->as.ident;
        member = callee->as.dot.field;
        HostedReceiver owner = hosted_resolve_receiver(q->types->names, q->types->program, name);
        if (owner.value && owner.binding) {
            type_error(q, "ambiguous receiver '%s': both a value and a native package", name);
            return 0;
        }
        import = owner.kind == HR_FFI ? owner.binding : !owner.value ? package_alias_binding(q, name, member) : NULL;
    }
    if (!import) return 1;
    const WindCModule *module = import->api;
    if (!module) return 1;
    WindRange range = q->interpolation.line ? q->interpolation :
        (WindRange){.line = callee->line, .col = callee->col};
    *result = wind_c_function(module, member);
    if (*result && (*result)->private_member) {
        const char *receiver=callee->kind==EX_DOT?callee->as.dot.obj->as.ident:"";
        const ModuleAlias *alias=hosted_names_alias(q->types->names,receiver,strlen(receiver));
        if (!alias || alias->native_member!=2 || alias->target!=import->package_module) {
            *result=NULL;
            type_error(q,"private native function '%s'",member);
            return 0;
        }
    }
    if (*result) return 1;
    char message[256], suggestion[128];
    snprintf(message, sizeof message, "native package `%s` has no function `%.140s`",
             module->name, member);
    snprintf(suggestion, sizeof suggestion, "This package provides `%s.%s()`.",
             module->name, module->functions[0].name);
    wind_diag_emit(q->diags, &(WindDiagnostic){
        .code = WD_NATIVE_CALL, .source = q->source, .primary = range,
        .message = message, .suggestions = suggestion
    });
    return 0;
}

VType hosted_typed_ref(const HostedTypeQuery *q, const char *name, WType prefix) {
    VType value;
    HostedRefStatus status = hosted_names_typed(q->types->names, name, prefix, &value);
    if (status == HOSTED_REF_BOUND) return value;
    const char *expected = hosted_type_name(q->types, prefix);
    if (status == HOSTED_REF_UNDECLARED)
        return vt_scalar(type_error(q, "typed reference '%s.%s': variable '%s' is not declared",
                                    expected, name, name));
    return vt_scalar(type_error(q, "typed reference '%s.%s': '%s' has %stype '%s'",
                                expected, name, name, value.ck == CK_SCALAR ? "" : "element ",
                                hosted_type_name(q->types, value.elem)));
}

static int has_value(const void *ctx, const char *name) { return hosted_names_symbol(ctx, name) != NULL; }

const Stmt *hosted_global_reference(const HostedTypeQuery *q, const Expr *e) {
    if (e->global_slot) return e->global_slot;
    const HostedNames *names = q->types->names;
    const char *name = e->kind == EX_IDENT ? e->as.ident : e->kind == EX_TYPED ? e->as.typed.name : NULL;
    if (name) return hosted_names_local(names, name) ? NULL : hosted_names_global_slot(names, name);
    if (e->kind != EX_DOT) return NULL;
    if (wind_resolve_static(q->types->program, q->source, hosted_names_current_function(names), (Expr *)e, has_value, names) > 0)
        return e->global_slot;
    if (hosted_is_fixed(hosted_names_fixed_prefix(names, e))) {
        name = e->as.dot.field;
        return hosted_names_local(names, name) ? NULL : hosted_names_global_slot(names, name);
    }
    char path[1024];
    return ast_qualified_name(e, path, sizeof path) ? hosted_names_global_slot(names, path) : NULL;
}

VType hosted_collection_type(const HostedTypeQuery *q, const Expr *expr) {
    if (expr->sem_checked) return expr->resolved_view;
    while (expr->kind == EX_GROUP) expr = expr->as.group.inner;
    if (expr->kind == EX_IDENT) return hosted_names_value(q->types->names, expr->as.ident);
    if (expr->kind == EX_TYPED) return hosted_typed_ref(q, expr->as.typed.name,
                                                        wind_builtin_type(expr->as.typed.type));
    if (expr->kind == EX_CALL) return hosted_type_view(q->types, hosted_expr_type(q, expr, WT_UNKNOWN));
    if (expr->kind == EX_INDEX) {
        VType receiver = hosted_collection_type(q, expr->as.index.coll);
        return hosted_type_view(q->types, receiver.elem);
    }
    WType prefix = hosted_names_fixed_prefix(q->types->names, expr);
    if (hosted_is_fixed(prefix)) return hosted_typed_ref(q, expr->as.dot.field, prefix);
    if (expr->kind == EX_DOT) {
        HostedSymbol *binding = hosted_names_global((HostedNames *)q->types->names, hosted_global_reference(q, expr));
        if (binding) return binding->value;
        TypeId type, owner;
        int slot;
        int field = hosted_structure_field(q, expr, &type, &slot, &owner);
        if (field) return field > 0 ? hosted_type_view(q->types, type) : vt_scalar(WT_ERROR);
    }
    return vt_scalar(WT_UNKNOWN);
}

int hosted_record_field(const HostedTypeQuery *q, const Expr *expr, WType *type) {
    if (!q->types->has_records) return 0;
    WType object = hosted_expr_type(q, expr->as.dot.obj, WT_UNKNOWN);
    if (object == WT_ERROR) return -1;
    const WindCRecord *record = hosted_record_type(q->types, object);
    if (!record) return 0;
    for (int i = 0; i < record->nfields; i++) {
        const WindCField *field = &record->fields[i];
        if (strcmp(field->name, expr->as.dot.field)) continue;
        *type = hosted_base_type(field->type);
        return 1;
    }
    type_error(q, "C record `%.110s` has no field `%.100s`", record->c_type, expr->as.dot.field);
    return -1;
}

HostedLiteral hosted_integer_literal(const HostedTypeQuery *q, const Expr *expr, WType expected) {
    TypeId type;
    int64_t value;
    switch (wind_scalar_literal(expr, expected, &type, &value)) {
        case WIND_LITERAL_NONE: return (HostedLiteral){HOSTED_LITERAL_NONE, 0};
        case WIND_LITERAL_VALUE: return (HostedLiteral){wind_is_fixed_integer(type) ? HOSTED_LITERAL_FIXED : HOSTED_LITERAL_INT, value};
        case WIND_LITERAL_RANGE: break;
    }
    type_error(q, "integer literal does not fit in `%s`", hosted_type_name(q->types, type));
    return (HostedLiteral){HOSTED_LITERAL_ERROR, 0};
}

static TypeId infer_operand(void *context, const Expr *e, TypeId expected) {
    return hosted_expr_type(context, e, expected);
}

HostedBinaryType hosted_binary_type(const HostedTypeQuery *q, const Expr *expr, WType expected) {
    TokenKind op = expr->as.binary.op;
    HostedBinaryType result = {WT_ERROR, WT_UNKNOWN, WT_UNKNOWN};
    HostedTypeQuery query = *q;
    if (!wind_binary_operands(expr, expected, 0, infer_operand,
                              &query, &result.left, &result.right)) return result;
    result.type = wind_binary_type(result.left, result.right, op);
    return result;
}

static WType scalar_part(VType value) {
    return value.ck == CK_SCALAR ? value.elem : WT_UNKNOWN;
}

static WType member_type(const HostedTypeQuery *q, const Expr *expr) {
    WType prefix = hosted_names_fixed_prefix(q->types->names, expr);
    if (hosted_is_fixed(prefix)) return scalar_part(hosted_typed_ref(q, expr->as.dot.field, prefix));
    HostedSymbol *binding = hosted_names_global((HostedNames *)q->types->names, hosted_global_reference(q, expr));
    if (binding) return scalar_part(binding->value);
    WType field, owner;
    int slot;
    int structure = hosted_structure_field(q, expr, &field, &slot, &owner);
    if (structure) return structure > 0 ? field : WT_ERROR;
    int record = hosted_record_field(q, expr, &field);
    if (record < 0) return WT_ERROR;
    if (record) return field;
    VType object = hosted_collection_type(q, expr->as.dot.obj);
    if (object.elem == WT_ERROR) return WT_ERROR;
    if (!strcmp(expr->as.dot.field, "len") &&
        (object.ck == CK_LIST || object.ck == CK_DICT ||
         (object.ck == CK_SCALAR && object.elem == WT_STR))) return WT_INT;
    return WT_UNKNOWN;
}

WType hosted_scalar_conversion(const char *name) {
    if (!strcmp(name, "int")) return WT_INT;
    if (!strcmp(name, "frac")) return WT_FRAC;
    if (!strcmp(name, "str")) return WT_STR;
    if (!strcmp(name, "bool")) return WT_BOOL;
    return WT_UNKNOWN;
}

static TypeId infer_overload_leaf(void *context, const Expr *arg, int *null_literal) {
    const HostedTypeQuery *q = context;
    VType view = hosted_collection_type(q, arg);
    if (view.ck == CK_LIST || view.ck == CK_DICT) return hosted_type_id(q->types, view);
    TypeId type = hosted_expr_type(context, arg, WT_UNKNOWN);
    *null_literal = type == WT_NULL;
    return type;
}

static int resolve_call(const HostedTypeQuery *q, const Expr *call, WindCallableName name, const Stmt **result) {
    HostedTypeQuery context = *q;
    WindCallStatus status = wind_choose_call(q->types->program, hosted_names_module(q->types->names),
        hosted_names_current_function(q->types->names), name, call, infer_overload_leaf, &context, result);
    if (status == WIND_CALL_BAD_ARGUMENT) return 0;
    if (status == WIND_CALL_AMBIGUOUS || status == WIND_CALL_NO_MATCH) {
        type_error(q, status == WIND_CALL_AMBIGUOUS ? "ambiguous overload for '%s'" : "no matching overload for '%s'",
                   name.name ? name.name : hosted_type_name(q->types, name.owner));
        return 0;
    }
    return 1;
}

int hosted_resolve_call(const HostedTypeQuery *q, const Expr *call, const char *name, const Stmt **result) {
    return resolve_call(q, call, (WindCallableName){WT_UNKNOWN, name}, result);
}

int hosted_resolve_qualified_call(const HostedTypeQuery *q, const Expr *call, const Stmt **result) {
    char name[1024];
    *result = NULL;
    if (!ast_qualified_name(call->as.call.callee, name, sizeof name)) return 1;
    const char *dot = strchr(name, '.');
    if (!dot) return 1;
    const ModuleAlias *alias = hosted_names_alias(q->types->names, name, (size_t)(dot - name));
    if (!hosted_resolve_call(q, call, name, result)) return 0;
    if (!alias && !*result) return 1;
    char owner[1024];
    memcpy(owner, name, (size_t)(dot - name));
    owner[dot - name] = '\0';
    HostedReceiver receiver = hosted_resolve_receiver(q->types->names, q->types->program, owner);
    if (receiver.value || receiver.binding || stdlib_function(owner, dot + 1) ||
        !strcmp(owner, "json") || !strcmp(owner, "file") ||
        !strcmp(owner, "http") || !strcmp(owner, "time") || !strcmp(owner, "console")) {
        type_error(q, "ambiguous qualifier '%s'", owner);
        return 0;
    }
    if (!*result && !wind_find_struct(q->types->program, name, q->source) &&
        !package_alias_binding(q, owner, dot + 1)) {
        type_error(q, "unknown qualified function '%s'", name); return 0;
    }
    return 1;
}

static int member_prefix_value(void *context, const char *name) {
    HostedTypeQuery *q = context;
    HostedReceiver r = hosted_resolve_receiver(q->types->names, q->types->program, name);
    return r.value || r.binding;
}

static TypeId member_receiver_type(void *context, const Expr *e) {
    return hosted_expr_type(context, e, WT_UNKNOWN);
}

int hosted_resolve_member_call(const HostedTypeQuery *q, const Expr *call, const Stmt **result, WindMemberCall *out) {
    *result = NULL;
    HostedTypeQuery context = *q;
    WindMemberCall member;
    const Stmt *scope = hosted_names_current_function(q->types->names);
    unsigned module = hosted_names_module(q->types->names);
    WindMemberStatus status = wind_member_call(q->types->program, q->source, module, scope, call->as.call.callee,
                                              member_prefix_value, member_receiver_type, &context, &member);
    if (status == WIND_MEMBER_NONE) return 1;
    if (status == WIND_MEMBER_AMBIGUOUS) {
        type_error(q, member.name.owner != WT_UNKNOWN ? "ambiguous constructor qualifier" : "ambiguous qualifier");
        return 0;
    }
    if (status == WIND_MEMBER_ERROR) return 0;
    if (member.super_call && member.name.owner == WT_UNKNOWN) { type_error(q, "super requires a base class"); return 0; }
    if (!resolve_call(q, call, member.name, result)) return 0;
    if (!*result) { type_error(q, member.receiver ? "unknown structure method '%s'" : "structure '%s' has no constructor",
                               member.receiver ? member.name.name : hosted_type_name(q->types, member.name.owner)); return 0; }
    if (out) *out = member;
    return 1;
}

static WType identifier_call_type(const HostedTypeQuery *q, const Expr *call, const char *name) {
    const HostedTypes *types = q->types;
    if (hosted_names_symbol(types->names, name)) return type_error(q, "a variable cannot be called as a function");
    if (call->as.call.nargs == 1 && (!strcmp(name, "move") || !strcmp(name, "freeze"))) {
        const Stmt *existing = NULL;
        if (!hosted_resolve_call(q, call, name, &existing)) return WT_ERROR;
        if (!existing) return hosted_expr_type(q, call->as.call.args[0], WT_UNKNOWN);
    }
    WType conversion = hosted_scalar_conversion(name);
    if (conversion != WT_UNKNOWN) return conversion;
    if (!strcmp(name, "len")) return WT_INT;
    if (!strcmp(name, "to_str")) return WT_STR;
    const Stmt *func = call->call_plan.target;
    if (!func && !hosted_resolve_call(q, call, name, &func)) return WT_ERROR;
    WType result = func ? func->as.func.result_type : WT_UNKNOWN;
    if (result != WT_UNKNOWN) return result;
    const WindCFunction *binding;
    if (!hosted_binding_function(q, call->as.call.callee, &binding)) return WT_ERROR;
    if (binding) return hosted_c_result_type(q, binding);
    if (hosted_names_value(types->names, name).elem == WT_UNKNOWN) {
        WType cast = hosted_base_type(wind_fixed_integer_type(name));
        if (hosted_is_fixed(cast)) return cast;
    }
    WType native = hosted_native_return_type(name);
    return native != WT_UNKNOWN ? native : type_error(q, "unknown function '%s'", name);
}

static WType method_type(const HostedTypeQuery *q, const Expr *callee) {
    const WindCFunction *binding;
    if (!hosted_binding_function(q, callee, &binding)) return WT_ERROR;
    if (binding) return hosted_c_result_type(q, binding);
    const Expr *receiver = callee->as.dot.obj;
    const char *method = callee->as.dot.field;
    if (receiver->kind == EX_IDENT) {
        const char *name = receiver->as.ident;
        const HostedSymbol *symbol = hosted_names_local(q->types->names, name);
        const WindTypeShape *shape = symbol ? wind_type_shape(q->types->table, symbol->value.elem) : NULL;
        int typed = shape && shape->kind == WIND_TYPE_SHARED;
        const StdlibFunction *shared = symbol ? shared_method(typed ? shape->key : symbol->value.elem, method) : NULL;
        if (shared && typed && shared->result == WT_INT) return shape->element;
        if (shared) return shared->result;
        if (symbol && symbol->decl && symbol->decl->task_worker) {
            if (!strcmp(method, "join")) return symbol->decl->task_worker->as.func.result_type;
            if (!strcmp(method, "is_finished")) return WT_BOOL;
            if (!strcmp(method, "request_stop")) return WT_VOID;
        }
        const StdlibFunction *standard = stdlib_function(name, method);
        if (standard) {
            HostedReceiver resolved = hosted_resolve_receiver(q->types->names, q->types->program, name);
            if (!resolved.value && !resolved.binding) return standard->result;
        }
        if (!strcmp(name, "console")) return !strcmp(method, "input") ? WT_STR : WT_VOID;
        if (!strcmp(name, "file")) {
            if (!strcmp(method, "read")) return WT_STR;
            if (!strcmp(method, "exists")) return WT_BOOL;
            return WT_VOID;
        }
        if (!strcmp(name, "time")) {
            if (!strcmp(method, "now")) return WT_INT;
            if (!strcmp(method, "clock")) return WT_FRAC;
            return WT_VOID;
        }
        if (!strcmp(name, "json")) {
            if (!strcmp(method, "parse") || !strcmp(method, "decode")) return WT_JSON;
            if (!strcmp(method, "encode")) return WT_STR;
            return WT_UNKNOWN;
        }
        if (!strcmp(name, "http")) {
            if (!strcmp(method, "get") || !strcmp(method, "post")) return WT_STR;
            return WT_UNKNOWN;
        }
    }
    WType object = hosted_expr_type(q, receiver, WT_UNKNOWN);
    if (object == WT_ERROR) return WT_ERROR;
    if (object == WT_JSON) {
        if (!strcmp(method, "get") || !strcmp(method, "at")) return WT_JSON;
        if (!strcmp(method, "str") || !strcmp(method, "type")) return WT_STR;
        if (!strcmp(method, "int") || !strcmp(method, "len")) return WT_INT;
        if (!strcmp(method, "frac")) return WT_FRAC;
        if (!strcmp(method, "bool") || !strcmp(method, "has")) return WT_BOOL;
        return WT_UNKNOWN;
    }
    WType conversion = hosted_scalar_conversion(method);
    if (conversion != WT_UNKNOWN && (hosted_is_integer(object) || object == WT_FRAC || object == WT_STR))
        return conversion;
    if (!strcmp(method, "len")) return WT_INT;
    if (!strcmp(method, "has")) return WT_BOOL;
    return WT_VOID;
}

WType hosted_expr_type(const HostedTypeQuery *q, const Expr *expr, WType expected) {
    if (!expr) return WT_UNKNOWN;
    if (expr->sync_type < 0 && !expr->call_plan.receiver) return expr->sync_type;
    if (expr->sem_checked) return expr->resolved_type;
    TypeId literal_type;
    int64_t ignored;
    switch (wind_scalar_literal(expr, expected, &literal_type, &ignored)) {
        case WIND_LITERAL_VALUE: return literal_type;
        case WIND_LITERAL_RANGE: return type_error(q, "integer literal does not fit in `%s`", hosted_type_name(q->types, literal_type));
        case WIND_LITERAL_NONE: break;
    }
    switch (expr->kind) {
        case EX_INT: return expr->integer.is_bool ? WT_BOOL : WT_INT;
        case EX_FRAC: return WT_FRAC;
        case EX_STR: case EX_INTERP: return WT_STR;
        case EX_IDENT: case EX_TYPED:
            if (expr->kind == EX_IDENT && !strcmp(expr->as.ident, "null") &&
                !hosted_names_symbol(q->types->names, "null")) return WT_NULL;
            return hosted_type_id(q->types, hosted_collection_type(q, expr));
        case EX_GROUP: return hosted_expr_type(q, expr->as.group.inner, expected);
        case EX_LIST: return type_error(q, "expected a scalar value, found a list literal");
        case EX_STRUCT:
            if (hosted_structure(q->types, expected)) return expected;
            return type_error(q, "structure literal requires an expected structure type");
        case EX_UNARY: {
            WType type = hosted_expr_type(q, expr->as.unary.e, expected);
            return wind_unary_type(type);
        }
        case EX_BINARY: return hosted_binary_type(q, expr, expected).type;
        case EX_INDEX: return hosted_collection_type(q, expr->as.index.coll).elem;
        case EX_DOT: return member_type(q, expr);
        case EX_CALL: {
            const Expr *callee = expr->as.call.callee;
            if (expr->call_plan.target) return expr->call_plan.target->as.func.result_type;
            const Stmt *member;
            if (!hosted_resolve_member_call(q, expr, &member, NULL)) return WT_ERROR;
            if (member) return member->as.func.result_type;
            if (callee->kind == EX_DOT) {
                const Stmt *function;
                if (!hosted_resolve_qualified_call(q, expr, &function)) return WT_ERROR;
                return function ? function->as.func.result_type : method_type(q, callee);
            }
            if (callee->kind == EX_IDENT) return identifier_call_type(q, expr, callee->as.ident);
            return WT_UNKNOWN;
        }
        default: return WT_UNKNOWN;
    }
}
