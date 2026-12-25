// SPDX-License-Identifier: GPL-3.0-only
#include "internal.h"
#include <stdlib.h>
#include <string.h>

int wpk_library_name(const char *s) {
    return *s && *s != '-' && *s != '.' && strlen(s) < WPK_NAME &&
           !s[strspn(s, "abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789_+.-")];
}

const char *wpk_capability_library(const char *name) {
#ifdef _WIN64
    if (!strcmp(name, "libc")) return "ucrt";
#endif
    if (!strcmp(name, "libm")) return "m";
    if (!strcmp(name, "libc")) return "c";
    if (!strcmp(name, "zlib")) return "z";
    return name;
}

int wpk_identifier(const char *s) {
    const char *letters = "abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ_";
    return *s && strchr(letters, *s) && strlen(s) < WPK_NAME &&
           !s[strspn(s, "abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ_0123456789")];
}

const char *wpk_c_type(WpkKind k) {
    static const char *const names[] = {"void",
                                        "int",
                                        "double",
                                        "const char*",
                                        "size_t",
                                        "int*",
                                        "const int*",
                                        "double*",
                                        "const double*",
                                        "void*",
                                        "const void*",
                                        "unsigned char*",
                                        "const unsigned char*"};
    return k < WP_RECORD ? names[k] : NULL;
}

int wpk_plan_digest(const WpkPackage *p, char digest[WPK_SHA256]) {
    static const char *const builtin[] = {"math", "time", "random",   "strings", "fs",    "path", "io",
                                          "os",   "json", "terminal", "thread",  "bytes", "file", "http", "console"};
    for (size_t i = 0; i < sizeof builtin / sizeof *builtin; i++)
        if (!strcmp(p->name, builtin[i])) return 0;
    char text[512 + WPK_PATH + WPK_ARTIFACT_PATH + WPK_MAX_ARTIFACTS * (WPK_ARTIFACT_PATH + WPK_SHA256 + 10) +
              WPK_FFI_LIBS * (WPK_NAME + 10)];
    const WpkFfiPlan *f = &p->ffi;
    const char *abi = wpk_target_abi(f->target);
    if (!abi) return 0;
    int n = snprintf(text, sizeof text, "hosted/%s/%s/%s/%s/%s\n", abi, f->target, p->name, f->api, p->entry);
    if (*f->capability) n += snprintf(text + n, sizeof text - n, "capability:%s\n", f->capability);
    if (*f->system_version) n += snprintf(text + n, sizeof text - n, "version:%s\n", f->system_version);
    if (*p->build.system)
        n += snprintf(text + n, sizeof text - n, "recipe-v1:%s:%s:%s\n",
                      p->build.system, p->build.output, p->build.source);
    for (size_t i = 0; i < p->nartifacts; i++) {
        const WpkArtifact *a = &p->artifacts[i];
        const char *role = wpk_shared(a->path) ? "shared" : wpk_import_library(a->path) ? "import" : "static";
        n += snprintf(text + n, sizeof text - n, "%s:%s:%s\n", role, a->path, a->digest);
    }
    for (size_t i = 0; i < f->count; i++) n += snprintf(text + n, sizeof text - n, "system:%s\n", f->libraries[i]);
    return n > 0 && (size_t)n < sizeof text && wpk_digest(NULL, text, digest);
}

static int known(const WpkApi *api, WpkType t) {
    return t.kind < WP_RECORD ? !t.id : t.id < (unsigned)api->ntypes && api->types[t.id].kind == t.kind;
}

static const WpkFunction *function(const WpkApi *api, const char *name) {
    for (int i = 0; i < api->count; i++)
        if (!strcmp(api->functions[i].name, name)) return api->functions + i;
    return NULL;
}

int wpk_api_valid(const WpkApi *api, int hybrid) {
    int public = 0;
    for (int i = 0; i < api->ntypes; i++) {
        const WpkNamedType *t = api->types + i;
        if (!wpk_identifier(t->name) || (i && strcmp(t[-1].name, t->name) >= 0)) return 0;
        if (t->kind == WP_CALLBACK) {
            if (t->count > WPK_API_ARGS || t->result > WP_DOUBLE) return 0;
        } else if (!wpk_identifier(t->c_name))
            return 0;
        for (int j = 0; j < i; j++)
            if (*t->c_name && !strcmp(t->c_name, api->types[j].c_name) &&
                (t->kind == WP_RECORD || api->types[j].kind == WP_RECORD))
                return 0;
        if (t->kind == WP_HANDLE) {
            const WpkFunction *create = function(api, t->create), *close = function(api, t->close);
            if (!create || !close || create->result.kind != WP_HANDLE || create->result.id != (unsigned)i ||
                close->count != 1 || close->args[0].kind != WP_HANDLE || close->args[0].id != (unsigned)i ||
                close->result.kind > WP_INT || t->count)
                return 0;
        }
        int offset = 0, align = 1;
        for (int j = 0; j < t->count; j++) {
            if (t->types[j] != WP_INT && t->types[j] != WP_DOUBLE) return 0;
            if (t->kind != WP_RECORD) continue;
            if (!wpk_identifier(t->fields[j])) return 0;
            for (int k = 0; k < j; k++)
                if (!strcmp(t->fields[j], t->fields[k])) return 0;
            int size = t->types[j] == WP_INT ? 4 : 8;
            if (align < size) align = size;
            offset = (offset + size - 1) / size * size;
            if (offset != t->offsets[j]) return 0;
            offset += size;
        }
        if (t->kind == WP_RECORD &&
            (!t->count || t->alignment != align || t->size != (offset + align - 1) / align * align))
            return 0;
    }
    for (int i = 0; i < api->count; i++) {
        const WpkFunction *f = api->functions + i;
        if (!wpk_identifier(f->name) || !wpk_identifier(f->symbol) || !strncmp(f->symbol, "_wind", 5) ||
            !strncmp(f->symbol, "wind_", 5) || !strcmp(f->symbol, "main") || (i && strcmp(f[-1].name, f->name) >= 0) ||
            !known(api, f->result))
            return 0;
        for (int j = 0; j < i; j++)
            if (!strcmp(f->symbol, api->functions[j].symbol) || (*f->off && !strcmp(f->off, api->functions[j].off)))
                return 0;
        if (f->result.kind == WP_HANDLE) {
            if (strcmp(api->types[f->result.id].create, f->name)) return 0;
        } else if (f->result.kind > WP_CSTR && f->result.kind != WP_RECORD)
            return 0;
        if (*f->off) {
            const WpkFunction *stop = function(api, f->off);
            if (f->result.kind != WP_VOID || f->count != 1 || f->args[0].kind != WP_CALLBACK || !stop || stop->count ||
                stop->result.kind != WP_VOID)
                return 0;
        }
        int unit[WPK_API_ARGS] = {0};
        for (int j = 0; j < f->count; j++) {
            WpkType arg = f->args[j];
            unsigned index = f->lengths[j];
            if (!known(api, arg) || arg.kind == WP_VOID) return 0;
            if (arg.kind >= WP_INTS && arg.kind <= WP_CONST_U8) {
                if (!index || index > (unsigned)f->count) return 0;
                WpkKind len = f->args[--index].kind;
                int bytes = arg.kind >= WP_BYTES ? 2 : 1;
                if ((len != WP_INT && len != WP_SIZE) || (unit[index] && unit[index] != bytes)) return 0;
                unit[index] = bytes;
            } else if (index)
                return 0;
        }
        for (int j = 0; j < f->count; j++)
            if (f->args[j].kind == WP_SIZE && !unit[j]) return 0;
        public += f->exported;
    }
    return api->count && (hybrid || public);
}

enum { API_LIMIT = WPK_API_LIMIT };

char *wpk_api_encode(const WpkApi *api, const char *target) {
    char *s = malloc(API_LIMIT);
    if (!s) return NULL;
    size_t n = 0;
#define PUT(...)                                                                                                       \
    do {                                                                                                               \
        int w = snprintf(s + n, API_LIMIT - n, __VA_ARGS__);                                                           \
        if (w < 0 || (size_t)w >= API_LIMIT - n) {                                                                     \
            free(s);                                                                                                   \
            return NULL;                                                                                               \
        }                                                                                                              \
        n += (size_t)w;                                                                                                \
    } while (0)
    PUT("schema = 1\ntarget = \"%s\"\nabi = \"%s\"\n", target, WPK_API_ABI);
    for (int i = 0; i < api->ntypes; i++) {
        const WpkNamedType *t = api->types + i;
        PUT("[[types]]\nname = \"%s\"\nkind = %d\n", t->name, t->kind);
        if (t->kind == WP_CALLBACK)
            PUT("result = %d\n", t->result);
        else
            PUT("c_name = \"%s\"\n", t->c_name);
        if (t->kind == WP_HANDLE) PUT("create = \"%s\"\nclose = \"%s\"\n", t->create, t->close);
        if (t->kind == WP_RECORD) PUT("tag = %d\nsize = %d\nalign = %d\n", t->is_tag, t->size, t->alignment);
        PUT("fields = [");
        for (int j = 0; j < t->count; j++)
            PUT("%s{ name=\"%s\", type=%d, offset=%d }", j ? "," : "", t->fields[j], t->types[j], t->offsets[j]);
        PUT("]\n");
    }
    for (int i = 0; i < api->count; i++) {
        const WpkFunction *f = api->functions + i;
        PUT("[[functions]]\nname = \"%s\"\nsymbol = \"%s\"\npublic = %d\nresult = %d\nref = %u\n", f->name, f->symbol,
            f->exported, f->result.kind, f->result.id);
        if (*f->off) PUT("unregister = \"%s\"\n", f->off);
        PUT("args = [");
        for (int j = 0; j < f->count; j++)
            PUT("%s{ type=%d, ref=%u, length=%u }", j ? "," : "", f->args[j].kind, f->args[j].id, f->lengths[j]);
        PUT("]\n");
    }
#undef PUT
    return s;
}

static int number(const toml_table_t *t, const char *key, int max) {
    toml_datum_t v = toml_int_in(t, key);
    return v.ok && v.u.i >= 0 && v.u.i <= max ? (int)v.u.i : 0;
}

static void word(const toml_table_t *t, const char *key, char *s) {
    toml_datum_t v = toml_string_in(t, key);
    if (!v.ok) return;
    if (wpk_identifier(v.u.s)) strcpy(s, v.u.s);
    free(v.u.s);
}

static int decode(toml_table_t *t, WpkApi *api) {
    const toml_array_t *a = toml_array_in(t, "types");
    api->ntypes = a ? toml_array_nelem(a) : 0;
    if (api->ntypes > WPK_API_TYPES) return 0;
    for (int i = 0; i < api->ntypes; i++) {
        WpkNamedType *type = api->types + i;
        const toml_table_t *v = toml_table_at(a, i);
        if (!v) return 0;
        word(v, "name", type->name);
        word(v, "c_name", type->c_name);
        word(v, "create", type->create);
        word(v, "close", type->close);
        type->kind = number(v, "kind", WP_CALLBACK);
        if (type->kind < WP_RECORD) return 0;
        type->result = number(v, "result", WP_DOUBLE);
        type->is_tag = number(v, "tag", 1);
        type->size = number(v, "size", 256);
        type->alignment = number(v, "align", 8);
        const toml_array_t *fields = toml_array_in(v, "fields");
        if (!fields || (type->count = toml_array_nelem(fields)) > WPK_API_FIELDS) return 0;
        for (int j = 0; j < type->count; j++) {
            const toml_table_t *field = toml_table_at(fields, j);
            if (!field) return 0;
            word(field, "name", type->fields[j]);
            type->types[j] = number(field, "type", WP_DOUBLE);
            type->offsets[j] = number(field, "offset", 256);
        }
    }
    a = toml_array_in(t, "functions");
    if (!a || (api->count = toml_array_nelem(a)) > WPK_API_FUNCTIONS) return 0;
    for (int i = 0; i < api->count; i++) {
        WpkFunction *f = api->functions + i;
        const toml_table_t *v = toml_table_at(a, i);
        if (!v) return 0;
        word(v, "name", f->name);
        word(v, "symbol", f->symbol);
        word(v, "unregister", f->off);
        f->exported = number(v, "public", 1);
        f->result.kind = number(v, "result", WP_CALLBACK);
        f->result.id = number(v, "ref", WPK_API_TYPES - 1);
        const toml_array_t *args = toml_array_in(v, "args");
        if (!args || (f->count = toml_array_nelem(args)) > WPK_API_ARGS) return 0;
        for (int j = 0; j < f->count; j++) {
            const toml_table_t *arg = toml_table_at(args, j);
            if (!arg) return 0;
            f->args[j].kind = number(arg, "type", WP_CALLBACK);
            f->args[j].id = number(arg, "ref", WPK_API_TYPES - 1);
            f->lengths[j] = number(arg, "length", WPK_API_ARGS);
        }
    }
    return 1;
}

WpkStatus wpk_api_decode(const char *data, const WpkPackage *p, WpkApi *api, WpkError *error) {
    size_t n = strlen(data);
    char digest[WPK_SHA256];
    if (n >= API_LIMIT || !wpk_digest(NULL, data, digest) || strcmp(p->ffi.api, digest) || !wpk_native_target() ||
        strcmp(wpk_native_target(), p->ffi.target))
        return wpk_error(error, "Incompatible or corrupted native interface for '%s'", p->name);
    char *copy = malloc(n + 1);
    if (!copy) return wpk_error(error, "Cannot allocate interface buffer");
    char detail[128];
    toml_table_t *t = toml_parse(memcpy(copy, data, n + 1), detail, sizeof detail);
    memset(api, 0, sizeof *api);
    int ok = t && decode(t, api) && wpk_api_valid(api, *p->entry != 0);
    toml_free(t);
    free(copy);
    /* Повторная сериализация исключает неизвестные поля и неканоничные значения. */
    char *encoded = ok ? wpk_api_encode(api, p->ffi.target) : NULL;
    ok = encoded && !strcmp(encoded, data);
    free(encoded);
    return ok ? WPK_OK : wpk_error(error, "Invalid native interface for '%s'; expected canonical schema 1", p->name);
}
