// SPDX-License-Identifier: GPL-3.0-only

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "ffi/cimports.h"
#include "ast/ast.h"
#include "ffi/typed.h"

struct WindCResource {
    char *name, *open, *close, *qualified;
    char tag[WIND_C_RECORD_NAME];
    TokenKind close_result;
    WindCResource *next;
};

const WindCFunction *wind_c_function(const WindCModule *module, const char *name) {
    for (const WindCFunction *f = module->functions; f->name; f++)
        if (!strcmp(f->name, name)) return f;
    return NULL;
}

TokenKind wind_c_buffer_element(TokenKind type) {
    switch (type) {
        case TK_C_INT_BUFFER: case TK_C_CONST_INT_BUFFER: return TK_KW_INT;
        case TK_C_FRAC_BUFFER: case TK_C_CONST_FRAC_BUFFER: return TK_KW_FRAC;
        default: return TK_BAD;
    }
}

int wind_c_byte_buffer(TokenKind type) {
    return type == TK_C_VOID_BUFFER || type == TK_C_CONST_VOID_BUFFER ||
           type == TK_C_UCHAR_BUFFER || type == TK_C_CONST_UCHAR_BUFFER;
}

int wind_c_has_callbacks(const WindCModule *module) {
    if (module->subscriptions) return 1;
    for (const WindCFunction *f = module->functions; f->name; f++)
        for (int j = 0; j < f->nargs; j++) if (f->args[j] == TK_C_CALLBACK) return 1;
    return 0;
}

const char *wind_c_resource_name(const WindCResource *resource) {
    return resource->qualified;
}

const char *wind_c_resource_close(const WindCResource *resource) { return resource->close; }

static const char *c_type(TokenKind type) {
    switch (type) {
        case TK_KW_INT: case TK_KW_BOOL: return "int";
        case TK_KW_FRAC: return "double";
        case TK_TYPE_U32: return "unsigned int";
        case TK_TYPE_U8: return "unsigned char";
        case TK_KW_STR: return "const char *";
        case TK_C_MUT_CSTR: return "char *";
        case TK_C_NULL_CSTR_OUT: return "const char **";
        case TK_C_INT_BUFFER: return "int *";
        case TK_C_CONST_INT_BUFFER: return "const int *";
        case TK_C_FRAC_BUFFER: return "double *";
        case TK_C_CONST_FRAC_BUFFER: return "const double *";
        case TK_C_VOID_BUFFER: return "void *";
        case TK_C_CONST_VOID_BUFFER: return "const void *";
        case TK_C_UCHAR_BUFFER: return "unsigned char *";
        case TK_C_CONST_UCHAR_BUFFER: return "const unsigned char *";
        case TK_C_SIZE: return "size_t";
        default: return "void";
    }
}

static void emit_interface(FILE *out,const WindCModule *module);

void wind_c_emit_header(FILE *out, const WindCModule *module, int import_index) {
    fprintf(out, "#line 1 \"wind-ffi-header-%d\"\n", import_index);
    emit_interface(out, module);
    if (module->runtime_header) fprintf(out, "#include \"%s\"\n", module->runtime_header);
    fputs("#line 1 \"output_ast.c\"\n", out);
}

static void emit_c_type(FILE *out, TokenKind kind, const WindCPointer *ptr, const WindCRecord *record) {
    if (record) fputs(record->c_type, out);
    else if (kind == TK_C_RESOURCE) fprintf(out, "%sstruct %s *", ptr->read_only ? "const " : "", ptr->tag);
    else if (kind == TK_C_RESOURCE_OUT) fprintf(out, "struct %s **", ptr->tag);
    else fputs(c_type(kind), out);
}

static void emit_callback_type(FILE *out, const WindCCallback *callback) {
    fprintf(out, "%s (*)(", c_type(callback->result));
    if (!callback->nargs) fputs("void", out);
    for (int i = 0; i < callback->nargs; i++)
        fprintf(out, "%s%s", i ? ", " : "", c_type(callback->args[i]));
    fputc(')', out);
}

static void emit_interface(FILE *out, const WindCModule *module) {
    fputs("#include <stddef.h>\n_Static_assert(__CHAR_BIT__==8 && sizeof(int)==4 && sizeof(double)==8 && "
          "sizeof(size_t)==8 && sizeof(void*)==8,\"Unsupported native ABI\");\n",
          out);
    for (const WindCResource *r = module->resources; r; r = r->next)
        fprintf(out, "struct %s;\n", r->tag);
    for (int i = 0; i < module->nrecords; i++) {
        const WindCRecord *r = &module->records[i];
        int tag = !strncmp(r->c_type, "struct ", 7);
        if (tag)
            fprintf(out, "%s {\n", r->c_type);
        else
            fputs("typedef struct {\n", out);
        for (int j = 0; j < r->nfields; j++)
            fprintf(out, "%s %s;\n", c_type(r->fields[j].type), r->fields[j].name);
        fprintf(out, "} %s;\n", tag ? "" : r->c_type);
    }
    for (const WindCFunction *f = module->functions; f->name; f++) {
        fputs("extern ", out);
        emit_c_type(out, f->result, &f->result_pointer, f->result_record);
        fprintf(out, " %s(", f->symbol);
        if (!f->nargs) fputs("void", out);
        for (int i = 0; i < f->nargs; i++) {
            if (i) fputs(", ", out);
            if (f->args[i] == TK_C_CALLBACK)
                emit_callback_type(out, &f->callbacks[i]);
            else
                emit_c_type(out, f->args[i], &f->arg_pointers[i], f->arg_records[i]);
        }
        fputs(");\n", out);
    }
}

static void emit_record_check(FILE *out, const WindCRecord *record) {
    if (!record) return;
    const char *type = record->c_type;
    fprintf(out, "    _Static_assert(sizeof(%s) == %lld && _Alignof(%s) == %lld, \"C record layout differs\");\n",
            type, record->size, type, record->alignment);
    for (int i = 0; i < record->nfields; i++) {
        const WindCField *field = &record->fields[i];
        fprintf(out, "    _Static_assert(__builtin_offsetof(%s, %s) * __CHAR_BIT__ == %lld && "
                     "__builtin_types_compatible_p(__typeof__(&((%s *)0)->%s), %s *), \"C field layout or type differs\");\n",
                type, field->name, field->offset, type, field->name, c_type(field->type));
    }
}

void wind_c_emit_checks(FILE *out, const WindCModule *module, int import_index) {
    if (!module->functions[0].name) return;
    fputs("#pragma GCC diagnostic push\n"
          "#pragma GCC diagnostic error \"-Wincompatible-pointer-types\"\n", out);
    for (int i = 0; module->functions[i].name; i++) {
        const WindCFunction *f = &module->functions[i];
        fprintf(out, "#line 1 \"wind-ffi-signature-%d-%d\"\n"
                     "static inline void _wind_ffi_check_%d_%d(void) {\n    ",
                import_index, i, import_index, i);
        emit_c_type(out, f->result, &f->result_pointer, f->result_record);
        fputs(" (*prototype)(", out);
        if (!f->nargs) fputs("void", out);
        for (int j = 0; j < f->nargs; j++) {
            if (j) fputs(", ", out);
            if (f->args[j] != TK_C_CALLBACK)
                emit_c_type(out, f->args[j], &f->arg_pointers[j], f->arg_records[j]);
            else emit_callback_type(out, &f->callbacks[j]);
        }
        fprintf(out, ") = &%s;\n    (void)prototype;\n", f->symbol);
        if (f->result_resource) {
            const WindCResource *r = f->result_resource;
            fprintf(out, "    %s (*release)(struct %s *) = &%s;\n    (void)release;\n",
                    c_type(r->close_result), r->tag, r->close);
        }
        if (f->subscription) {
            const WindCSubscription *sub = f->subscription;
            if (f->stops_subscription) {
                fputs("    void (*register_callback)(", out);
                emit_callback_type(out, &sub->callback);
                fprintf(out, ") = &%s;\n    (void)register_callback;\n", sub->start);
            } else {
                fprintf(out, "    void (*unregister_callback)(void) = &%s;\n    (void)unregister_callback;\n", sub->stop);
            }
        }
        emit_record_check(out, f->result_record);
        for (int j = 0; j < f->nargs; j++) {
            const WindCRecord *record = f->arg_records[j];
            if (!record || record == f->result_record) continue;
            int first = 0;
            while (f->arg_records[first] != record) first++;
            if (first == j) emit_record_check(out, record);
        }
        fputs("}\n", out);
    }
    fputs("#pragma GCC diagnostic pop\n#line 1 \"output_ast.c\"\n", out);
}

static void *checked(void *p) {
    if (!p) { perror("malloc"); exit(1); }
    return p;
}

static char *copy_n(const char *s, size_t n) {
    char *r = checked(malloc(n + 1));
    memcpy(r, s, n);
    r[n] = '\0';
    return r;
}

void wind_c_free(const WindCModule *module) {
    if (!module || !module->source) return;
    for (WindCResource *r = module->resources; r;) {
        WindCResource *next = r->next;
        free(r->name);
        free(r->open);
        free(r->close);
        free(r->qualified);
        free(r);
        r = next;
    }
    for (WindCSubscription *sub = module->subscriptions; sub;) {
        WindCSubscription *next = sub->next;
        free(sub->start);
        free(sub->stop);
        free(sub);
        sub = next;
    }
    for (const WindCFunction *f = module->functions; f->name; f++) {
        free((void *)f->name);
        free((void *)f->symbol);
    }
    free((void *)module->functions);
    free(module->records);
    for (int i = 0; i < module->nlinks; i++) free(module->links[i].name);
    free(module->links);
    free((void *)module);
}

static void use_ffi_runtime(WindCModule *module) {
    module->runtime_header = "ffi_runtime.h";
    module->runtime_source = "ffi_runtime.c";
}

static TokenKind typed_token(WpkKind kind) {
    _Static_assert((int)WPK_API_FIELDS <= WIND_C_RECORD_FIELDS && (int)WPK_NAME <= WIND_C_RECORD_NAME &&
                       (int)WPK_API_ARGS <= WIND_C_MAX_PARAMS,
                   "Native interface exceeds Wind limits");
    static const TokenKind kinds[] = {TK_KW_VOID,
                                      TK_KW_INT,
                                      TK_KW_FRAC,
                                      TK_KW_STR,
                                      TK_C_SIZE,
                                      TK_C_INT_BUFFER,
                                      TK_C_CONST_INT_BUFFER,
                                      TK_C_FRAC_BUFFER,
                                      TK_C_CONST_FRAC_BUFFER,
                                      TK_C_VOID_BUFFER,
                                      TK_C_CONST_VOID_BUFFER,
                                      TK_C_UCHAR_BUFFER,
                                      TK_C_CONST_UCHAR_BUFFER,
                                      TK_C_RECORD,
                                      TK_C_RESOURCE,
                                      TK_C_CALLBACK,
                                      TK_TYPE_U32,
                                      TK_TYPE_U8,
                                      TK_C_RESOURCE,
                                      TK_C_MUT_CSTR,
                                      TK_C_RESOURCE_OUT,
                                      TK_C_NULL_CSTR_OUT};
    _Static_assert(sizeof kinds / sizeof *kinds == WP_KIND_COUNT, "Missing C FFI type");
    return kinds[kind];
}

static char *duplicate(const char *s) { return copy_n(s, strlen(s)); }

static void typed_functions(WindCModule *m, const WpkApi *api) {
    WindCRecord *records[WPK_API_TYPES] = {0};
    WindCResource *resources[WPK_API_TYPES] = {0};
    m->records = checked(calloc(WPK_API_TYPES, sizeof *m->records));
    for (int i = 0; i < api->ntypes; i++) {
        const WpkNamedType *t = &api->types[i];
        if (t->kind == WP_RECORD) {
            WindCRecord *r = records[i] = &m->records[m->nrecords++];
            snprintf(r->c_type, sizeof r->c_type, "%s%s", t->is_tag ? "struct " : "", t->c_name);
            r->nfields = t->count;
            r->size = t->size;
            r->alignment = t->alignment;
            for (int j = 0; j < t->count; j++) {
                strcpy(r->fields[j].name, t->fields[j]);
                r->fields[j].type = typed_token(t->types[j]);
                r->fields[j].offset = t->offsets[j] * 8;
            }
        } else if (t->kind == WP_HANDLE) {
            WindCResource *r = resources[i] = checked(calloc(1, sizeof *r));
            r->next = m->resources;
            m->resources = r;
            r->name = duplicate(t->name);
            size_t len = strlen(m->name) + strlen(t->name) + 2;
            r->qualified = checked(malloc(len));
            snprintf(r->qualified, len, "%s.%s", m->name, t->name);
            strcpy(r->tag, t->c_name);
            for (int j = 0; j < api->count; j++) {
                const WpkFunction *fn = api->functions + j;
                if (!strcmp(fn->name, t->create)) r->open = duplicate(fn->symbol);
                if (!strcmp(fn->name, t->close)) {
                    r->close = duplicate(fn->symbol);
                    r->close_result = typed_token(fn->result.kind);
                }
            }
        }
    }
    WindCFunction *functions = checked(calloc(api->count + 1, sizeof *functions));
    m->functions = functions;
    for (int i = 0; i < api->count; i++) {
        const WpkFunction *src = &api->functions[i];
        WindCFunction *f = functions + i;
        f->name = duplicate(src->name);
        f->symbol = duplicate(src->symbol);
        f->worker_safe = src->threading != WPK_MAIN_ONLY;
        f->serialized = src->threading == WPK_SERIALIZED;
        f->transferable = src->threading == WPK_TRANSFERABLE;
        f->private_member = !src->exported;
        f->result = typed_token(src->result.kind);
        f->copy_string = src->result.kind == WP_CSTR || src->result.kind == WP_MUT_CSTR;
        f->discard_result = src->discard_result;
        if (src->result.kind == WP_RECORD) f->result_record = records[src->result.id];
        if (wpk_is_handle(src->result.kind)) {
            const WindCResource *resource = resources[src->result.id];
            if (!f->discard_result) f->result_resource = resource;
            strcpy(f->result_pointer.tag, resource->tag);
            f->result_pointer.read_only = src->result.kind == WP_CONST_HANDLE;
        }
        f->nargs = src->count;
        for (int j = 0; j < src->count; j++) {
            WpkType arg = src->args[j];
            f->args[j] = typed_token(arg.kind);
            f->buffer_lengths[j] = src->lengths[j];
            if (arg.kind == WP_RECORD) f->arg_records[j] = records[arg.id];
            if (arg.kind == WP_OUT_HANDLE) {
                f->out_handle = j + 1;
                f->result_resource = resources[arg.id];
                strcpy(f->arg_pointers[j].tag, resources[arg.id]->tag);
            }
            if (wpk_is_handle(arg.kind)) {
                f->arg_resources[j] = resources[arg.id];
                strcpy(f->arg_pointers[j].tag, resources[arg.id]->tag);
                f->arg_pointers[j].read_only = arg.kind == WP_CONST_HANDLE;
                f->consumes_resource = arg.kind == WP_HANDLE && !strcmp(resources[arg.id]->close, f->symbol);
            }
            if (arg.kind == WP_CALLBACK) {
                const WpkNamedType *t = api->types + arg.id;
                f->callbacks[j].result = typed_token(t->result);
                f->callbacks[j].nargs = t->count;
                for (int k = 0; k < t->count; k++)
                    f->callbacks[j].args[k] = typed_token(t->types[k]);
            }
        }
    }
    for (int i = 0; i < api->count; i++) {
        const char *off = api->functions[i].off;
        if (!*off) continue;
        WindCSubscription *s = checked(calloc(1, sizeof *s));
        s->next = m->subscriptions;
        m->subscriptions = s;
        s->start = duplicate(functions[i].symbol);
        s->callback = functions[i].callbacks[0];
        functions[i].subscription = s;
        for (int j = 0; j < api->count; j++)
            if (!strcmp(functions[j].name, off)) {
                s->stop = duplicate(functions[j].symbol);
                functions[j].subscription = s;
                functions[j].stops_subscription = 1;
            }
    }
    if (m->resources || m->subscriptions) use_ffi_runtime(m);
}

enum { LINK_FILES = WIND_MAX_NATIVE_IMPORTS * WPK_MAX_ARTIFACTS };
typedef struct {
    WindCModule *module;
    const WpkSelection *selection;
    const WpkArtifact *files[LINK_FILES];
    unsigned char visiting[LINK_FILES];
    WpkError *error;
} Closure;

typedef struct {
    const WpkSelection *selection;
    const WpkPackage *owner;
    const WpkPackage *providers[LINK_FILES];
    const WpkArtifact *needed[LINK_FILES];
    size_t count;
} Dependencies;

static int shared_dependency(const char *name, void *context) {
    Dependencies *graph = context;
    const WpkPackage *owner = graph->owner, *provider = NULL;
    const WpkArtifact *file = NULL;
    for (size_t i = 0; i <= owner->ndeps; ++i) {
        const WpkPackage *p = i ? wpk_selection_find(graph->selection, owner->deps[i - 1].name) : owner;
        if (!p || strcmp(p->ffi.target, owner->ffi.target)) continue;
        for (size_t j = 0; j < p->nartifacts; ++j) {
            const WpkArtifact *a = &p->artifacts[j];
            if (!wpk_shared(a->path) || strcmp(a->path + 4, name)) continue;
            if (file) return 0;
            provider = p;
            file = a;
        }
    }
    if (!file || graph->count == LINK_FILES) return 0;
    graph->providers[graph->count] = provider;
    graph->needed[graph->count++] = file;
    return 1;
}

static int inspect_library(Closure *graph, Dependencies *deps, const WpkArtifact *file) {
    char root[WPK_PATH], path[WPK_PATH];
    FILE *stream;
    if (wpk_package_root(graph->selection, deps->owner, root, graph->error) != WPK_OK ||
        wpk_artifact_open(root, file, path, &stream, graph->error) != WPK_OK) return 0;
    WindCModule *m = graph->module;
    int i = m->nlinks++;
    graph->files[i] = file;
    m->links[i] = (WindNativeLink){.kind = WIND_LINK_ARTIFACT, .name = duplicate(path)};
    strcpy(m->links[i].digest, file->digest);
    int ok = (!wpk_shared(file->path) || wpk_check_shared(stream, file, shared_dependency, deps)) &&
             wpk_check_digest(stream, file->digest);
    fclose(stream);
    return ok;
}

static int add_library(Closure *graph, const WpkPackage *owner, const WpkArtifact *file) {
    int index = graph->module->nlinks;
    for (int i = 0; i < index; ++i)
        if (graph->files[i] == file) return !graph->visiting[i];
    if (index == LINK_FILES) return 0;
    Dependencies *deps = checked(calloc(1, sizeof *deps));
    deps->owner = owner;
    deps->selection = graph->selection;
    graph->visiting[index] = 1;
    int ok = inspect_library(graph, deps, file);
    for (size_t j = 0; ok && j < deps->count; ++j)
        ok = add_library(graph, deps->providers[j], deps->needed[j]);
    graph->visiting[index] = 0;
    free(deps);
    return ok;
}

const WindCModule *wind_typed_module(const char *name, const WindSource *source, const WpkPackage *p,
                                     const WpkSelection *selection, WpkError *error) {
    WpkApi *api = checked(calloc(1, sizeof *api));
    if (wpk_api_decode(source->text, p, api, error) != WPK_OK) {
        free(api);
        return NULL;
    }
    WindCModule *m = checked(calloc(1, sizeof *m));
    m->name = name;
    m->source = source;
    typed_functions(m, api);
    free(api);
    m->links = checked(calloc(WPK_FFI_LIBS + LINK_FILES, sizeof *m->links));
    Closure graph = {.module = m, .selection = selection, .error = error};
    for (size_t j = 0; j < p->nartifacts; j++) {
        if (!add_library(&graph, p, &p->artifacts[j])) {
            snprintf(error->text, sizeof error->text, "Missing or corrupted archive in '%s', or invalid runtime dependency", name);
            wind_c_free(m);
            return NULL;
        }
    }
    for (size_t i = 0; i < p->ffi.count; i++)
        m->links[m->nlinks++] = (WindNativeLink){.kind = WIND_LINK_SYSTEM, .name = duplicate(p->ffi.libraries[i])};
    return m;
}
