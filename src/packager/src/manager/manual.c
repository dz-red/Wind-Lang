// SPDX-License-Identifier: GPL-3.0-only
#include "internal.h"
#include "build/platform.h"
#include "reader.h"
#include "remote.h"
#include <stdlib.h>
#include <string.h>

static int keys(const toml_table_t *t, const char *allowed) {
    if (!t) return 0;
    for (int i = 0;; i++) {
        const char *k = toml_key_in(t, i);
        if (!k) return 1;
        const char *s = allowed;
        while (*s) {
            size_t n = strcspn(s, " ");
            if (strlen(k) == n && !memcmp(s, k, n)) break;
            s += n + (s[n] != 0);
        }
        if (!*s) return 0;
    }
}

static int text(toml_datum_t v, const char *raw, char *s, size_t cap) {
    if (!v.ok) return 0;
    int ok = raw && !strchr(raw, '\\') && *v.u.s && strlen(v.u.s) < cap;
    if (ok) strcpy(s, v.u.s);
    free(v.u.s);
    return ok;
}

#define GET(t, k, s) text(toml_string_in(t, k), toml_raw_in(t, k), s, sizeof(s))
#define AT(a, i, s) text(toml_string_at(a, i), toml_raw_at(a, i), s, sizeof(s))
static int id(const toml_table_t *t, const char *key, char *out) {
    return text(toml_string_in(t, key), toml_raw_in(t, key), out, WPK_NAME) && wpk_identifier(out);
}

static int array(const toml_table_t *t, const char *key, int max, const toml_array_t **a) {
    *a = toml_array_in(t, key);
    if (!*a) return toml_key_exists(t, key) ? -1 : 0;
    int n = toml_array_nelem(*a);
    return n <= max ? n : -1;
}

static int type(const WpkApi *api, const char *name, WpkType *out) {
    for (int i = WP_VOID; i < WP_RECORD; i++) {
        if (!strcmp(name, wpk_c_type(i))) {
            out->kind = i;
            return 1;
        }
    }
    const char *sep = strchr(name, ':');
    if (!sep) return 0;
    for (int i = 0; i < api->ntypes; i++) {
        const WpkNamedType *t = api->types + i;
        if (strcmp(t->name, sep + 1)) continue;
        const char *prefix = t->kind == WP_RECORD ? "record:" : t->kind == WP_HANDLE ? "handle:" : "callback:";
        if (strncmp(name, prefix, strlen(prefix))) return 0;
        *out = (WpkType){t->kind, (unsigned)i};
        return 1;
    }
    return 0;
}

static int named_types(const toml_table_t *native, WpkApi *api) {
    const char *lists[] = {"records", "resources", "callbacks"};
    const char *fields[] = {"name c_name kind fields", "name c_name create close", "name params result"};
    for (int group = 0; group < 3; group++) {
        const toml_array_t *list;
        int n = array(native, lists[group], WPK_API_TYPES - api->ntypes, &list);
        if (n < 0) return 0;
        for (int i = 0; i < n; i++) {
            const toml_table_t *v = toml_table_at(list, i);
            WpkNamedType *t = api->types + api->ntypes++;
            t->kind = WP_RECORD + group;
            if (!keys(v, fields[group]) || !id(v, "name", t->name)) return 0;
            if (group != 2 && !id(v, "c_name", t->c_name)) return 0;
            if (group == 1) {
                if (!id(v, "create", t->create) || !id(v, "close", t->close)) return 0;
                continue;
            }
            char value[WPK_NAME];
            const toml_array_t *a;
            if (group == 0) {
                if (!GET(v, "kind", value) || (strcmp(value, "tag") && strcmp(value, "typedef"))) return 0;
                t->is_tag = !strcmp(value, "tag");
                t->count = array(v, "fields", WPK_API_FIELDS, &a);
                if (t->count < 1) return 0;
            } else {
                WpkType result = {0};
                if (!GET(v, "result", value) || !type(api, value, &result) || result.kind > WP_DOUBLE) return 0;
                t->result = result.kind;
                t->count = array(v, "params", WPK_API_ARGS, &a);
                if (t->count < 0 || !a) return 0;
            }
            for (int j = 0; j < t->count; j++) {
                if (!group) {
                    const toml_table_t *field = toml_table_at(a, j);
                    if (!keys(field, "name type") || !id(field, "name", t->fields[j]) ||
                        !GET(field, "type", value))
                        return 0;
                } else if (!AT(a, j, value))
                    return 0;
                if (strcmp(value, "int") && strcmp(value, "double")) return 0;
                t->types[j] = !strcmp(value, "int") ? WP_INT : WP_DOUBLE;
                if (!group) {
                    int size = t->types[j] == WP_INT ? 4 : 8;
                    if (t->alignment < size) t->alignment = size;
                    t->offsets[j] = (t->size + size - 1) / size * size;
                    t->size = t->offsets[j] + size;
                }
            }
            if (!group) t->size = (t->size + t->alignment - 1) / t->alignment * t->alignment;
        }
    }
    return 1;
}

static int policies(const toml_table_t *v, const WpkApi *api, WpkFunction *f) {
    const toml_array_t *a;
    int n = array(v, "args", f->count, &a);
    if (n < 0) return 0;
    int seen[WPK_API_ARGS] = {0};
    for (int j = 0; j < n; j++) {
        const toml_table_t *r = toml_table_at(a, j);
        if (!keys(r, "index policy length type")) return 0;
        toml_datum_t index = toml_int_in(r, "index");
        if (!index.ok || index.u.i < 1 || index.u.i > f->count) return 0;
        int k = (int)index.u.i - 1;
        char policy[WPK_NAME], ref[WPK_NAME];
        if (seen[k]++ || !GET(r, "policy", policy)) return 0;
        WpkType arg = f->args[k];
        if (arg.kind >= WP_INTS && arg.kind <= WP_CONST_U8) {
            toml_datum_t len = toml_int_in(r, "length");
            if (!len.ok || len.u.i < 1 || len.u.i > f->count || toml_key_exists(r, "type") ||
                strcmp(policy, arg.kind >= WP_BYTES ? "borrow_bytes" : "borrow_buffer"))
                return 0;
            f->lengths[k] = (unsigned)len.u.i;
        } else if (arg.kind == WP_HANDLE || arg.kind == WP_CALLBACK) {
            if (toml_key_exists(r, "length") || !GET(r, "type", ref) || strcmp(ref, api->types[arg.id].name) ||
                strcmp(policy, arg.kind == WP_HANDLE ? "borrow_handle" : "borrow_callback"))
                return 0;
        } else if (arg.kind != WP_CSTR || strcmp(policy, "borrow_cstr") || !keys(r, "index policy"))
            return 0;
    }
    for (int j = 0; j < f->count; j++) {
        WpkType t = f->args[j];
        if (t.kind == WP_HANDLE && !strcmp(api->types[t.id].close, f->name)) {
            if (seen[j]) return 0;
        } else if (t.kind == WP_CALLBACK && *f->off) {
            if (seen[j]) return 0;
        } else if ((t.kind == WP_HANDLE || t.kind == WP_CALLBACK || t.kind == WP_CSTR) && !seen[j])
            return 0;
    }
    return 1;
}

static int by_name(const void *a, const void *b) { return strcmp(a, b); }

static int scalar_kind(TokenKind token) {
    switch (token) {
    case TK_KW_VOID:
        return WP_VOID;
    case TK_KW_INT:
        return WP_INT;
    case TK_KW_FRAC:
        return WP_DOUBLE;
    case TK_KW_STR:
        return WP_CSTR;
    case TK_C_SIZE:
        return WP_SIZE;
    case TK_C_INT_BUFFER:
        return WP_INTS;
    case TK_C_CONST_INT_BUFFER:
        return WP_CONST_INTS;
    case TK_C_FRAC_BUFFER:
        return WP_DOUBLES;
    case TK_C_CONST_FRAC_BUFFER:
        return WP_CONST_DOUBLES;
    case TK_C_VOID_BUFFER:
        return WP_BYTES;
    case TK_C_CONST_VOID_BUFFER:
        return WP_CONST_BYTES;
    case TK_C_UCHAR_BUFFER:
        return WP_U8;
    case TK_C_CONST_UCHAR_BUFFER:
        return WP_CONST_U8;
    default:
        return -1;
    }
}

static int matches(const WpkNamedType *t, TokenKind token, const WindCRecord *r, const WindCPointer *ptr,
                   const WindCCallback *cb) {
    if (token == TK_C_RESOURCE)
        return t->kind == WP_HANDLE && !ptr->read_only && !strncmp(t->c_name, ptr->tag, sizeof ptr->tag);
    if (token == TK_C_CALLBACK && cb && t->kind == WP_CALLBACK) {
        if (t->count != cb->nargs || (int)t->result != scalar_kind(cb->result)) return 0;
        for (int j = 0; j < t->count; j++)
            if ((int)t->types[j] != scalar_kind(cb->args[j])) return 0;
        return 1;
    }
    if (token != TK_C_RECORD || t->kind != WP_RECORD || t->count != r->nfields || r->size != t->size ||
        r->alignment != t->alignment)
        return 0;
    char name[WPK_NAME + 8];
    snprintf(name, sizeof name, "%s%s", t->is_tag ? "struct " : "", t->c_name);
    if (strncmp(name, r->c_type, sizeof r->c_type)) return 0;
    for (int j = 0; j < t->count; j++)
        if ((int)t->types[j] != scalar_kind(r->fields[j].type) || t->offsets[j] * 8 != r->fields[j].offset ||
            strncmp(t->fields[j], r->fields[j].name, sizeof r->fields[j].name))
            return 0;
    return 1;
}

static int infer_type(const WpkApi *api, const WindReaderSignature *s, int index, WpkType *out,
                      int explicit_type) {
    TokenKind token = index < 0 ? s->result : s->args[index];
    int kind = scalar_kind(token);
    if (kind >= 0) {
        if (explicit_type && (int)out->kind != kind) return 0;
        *out = (WpkType){kind, 0};
        return 1;
    }
    int id = -1;
    for (int i = 0; i < api->ntypes; i++) {
        if (explicit_type && out->id != (unsigned)i) continue;
        const WpkNamedType *t = api->types + i;
        if (!matches(t, token, index < 0 ? &s->record : s->records + index,
                     index < 0 ? &s->pointer : s->pointers + index, index < 0 ? NULL : s->callbacks + index))
            continue;
        if (id >= 0 || (explicit_type && out->kind != t->kind)) return 0;
        id = i;
    }
    if (id < 0) return 0;
    *out = (WpkType){api->types[id].kind, (unsigned)id};
    return 1;
}

static int mode_of(const toml_table_t *v, const char *fallback) {
    char mode[16];
    if (toml_key_exists(v, "mode")) {
        if (!GET(v, "mode", mode)) return -1;
        fallback = mode;
    }
    return !strcmp(fallback, "clang") ? 1 : !strcmp(fallback, "manual") ? 0 : -1;
}

static int declarations(const toml_table_t *native, WpkApi *api, int hybrid, const char *mode, FILE *ast) {
    if (!named_types(native, api)) return 0;
    qsort(api->types, api->ntypes, sizeof *api->types, by_name);
    const toml_array_t *functions, *subs;
    api->count = array(native, "functions", WPK_API_FUNCTIONS, &functions);
    int ns = array(native, "subscriptions", WPK_API_TYPES, &subs);
    if (api->count < 1 || ns < 0) return 0;
    int matched = 0;
    for (int i = 0; i < api->count; i++) {
        WpkFunction *f = api->functions + i;
        const toml_table_t *v = toml_table_at(functions, i);
        char s[WPK_NAME + 16];
        if (!keys(v, "name symbol params result public mode result_policy args") || !id(v, "name", f->name) ||
            !id(v, "symbol", f->symbol))
            return 0;
        int automatic = mode_of(v, mode);
        int result = toml_key_exists(v, "result");
        if (automatic < 0 || (result && (!GET(v, "result", s) || !type(api, s, &f->result)))) return 0;
        const toml_array_t *args;
        f->count = array(v, "params", WPK_API_ARGS, &args);
        if (f->count < 0 || (!automatic && (!args || !result))) return 0;
        for (int j = 0; j < f->count; j++)
            if (!AT(args, j, s) || !type(api, s, &f->args[j])) return 0;
        if (automatic) {
            WindReaderSignature sig = {.status = C_HEADER_INVALID};
            int ok = ast && fread(&sig, sizeof sig, 1, ast) == 1 && sig.status == C_HEADER_OK && sig.count >= 0 &&
                     sig.count <= WPK_API_ARGS && (!args || f->count == sig.count) &&
                     infer_type(api, &sig, -1, &f->result, result);
            for (int j = 0; ok && j < sig.count; j++) ok = infer_type(api, &sig, j, &f->args[j], args != NULL);
            if (!ok) {
                const char *reason = sig.status == C_HEADER_NO_FUNCTION ? "no function declaration"
                                     : sig.status == C_HEADER_OK
                                         ? "signature or layout conflicts with the declared interface"
                                         : "unsupported function type, qualifiers or calling convention";
                fprintf(stderr, "wndpkg: '%s': unsupported C ABI: %s\n", f->symbol, reason);
                return 0;
            }
            f->count = sig.count;
        }
        if (f->result.kind == WP_CSTR) {
            if (!GET(v, "result_policy", s) || strcmp(s, "copy_cstr")) return 0;
        } else if (toml_key_exists(v, "result_policy"))
            return 0;
        toml_datum_t pub = toml_bool_in(v, "public");
        if (!pub.ok && toml_key_exists(v, "public")) return 0;
        f->exported = pub.ok ? pub.u.b : !hybrid;
        for (int j = 0; j < ns; j++) {
            const toml_table_t *sub = toml_table_at(subs, j);
            if (!keys(sub, "register unregister callback") || !GET(sub, "register", s)) return 0;
            if (strcmp(s, f->name)) continue;
            if (*f->off || !id(sub, "unregister", f->off) || !GET(sub, "callback", s) || f->count != 1 ||
                f->args[0].kind != WP_CALLBACK || strcmp(s, api->types[f->args[0].id].name))
                return 0;
            matched++;
        }
        if (!policies(v, api, f)) return 0;
    }
    qsort(api->functions, api->count, sizeof *api->functions, by_name);
    return (!ast || (fgetc(ast) == EOF && !ferror(ast))) && matched == ns && wpk_api_valid(api, hybrid);
}

static const toml_table_t *select_provider(const toml_table_t *native, const WpkPackage *p) {
    const toml_array_t *providers;
    int count = array(native, "providers", 32, &providers);
    const toml_table_t *selected = NULL;
    int priority = 0, seen = 0;
    char name[WPK_NAME];
    for (int i = 0; i < count; i++) {
        const toml_table_t *v = toml_table_at(providers, i);
        if (!keys(v, "target kind capability system_version files libraries") || !GET(v, "target", name)) return 0;
        if (strcmp(name, p->ffi.target)) continue;
        if (!GET(v, "kind", name)) return 0;
        if (toml_key_exists(v, "system_version") && strcmp(name, "system")) return NULL;
        int rank = !strcmp(name, "static") ? 3 : !strcmp(name, "shared") ? 2 :
                   !strcmp(name, "system") ? 4 : !strcmp(name, "source") ? 1 : 0;
        if (!rank || (seen & (1 << rank)) || (seen && (rank == 4 || priority == 4))) return NULL;
        seen |= 1 << rank;
        if (rank < priority) continue;
        priority = rank;
        selected = v;
    }
    return selected;
}

WpkStatus wpk_select_build(const char *root, WpkPackage *p, int signed_source, WpkError *error) {
    char path[WPK_PATH], kind[WPK_NAME];
    toml_table_t *table = NULL;
    if (!wpk_join(path, root, "wind.toml") || wpk_read_toml(path, &table, error) != WPK_OK)
        return wpk_error(error, "Cannot read build metadata");
    const toml_table_t *native = toml_table_in(table, "native");
    const toml_table_t *selected = native ? select_provider(native, p) : NULL;
    int valid = selected && GET(selected, "kind", kind);
    if (valid && !strcmp(kind, "source"))
        valid = !toml_key_exists(selected, "files") && !toml_key_exists(selected, "capability");
    else if (valid && !signed_source && strcmp(kind, "system"))
        p->build = (WpkSourceBuild){0};
    else valid = 0;
    toml_free(table);
    return valid ? WPK_OK : wpk_error(error, "Invalid or unavailable provider for %s", p->ffi.target);
}

static int provider(const toml_table_t *native, WpkPackage *p) {
    const toml_table_t *selected = select_provider(native, p);
    char name[WPK_NAME];
    if (!selected || !GET(selected, "kind", name)) return 0;
    if (!strcmp(name, "source")) {
        size_t outputs = 1 + (wpk_shared(p->build.output) && strstr(p->ffi.target, "-windows-"));
        if (!*p->build.system || p->nartifacts != (*p->build.source ? outputs : 0) ||
            toml_key_exists(selected, "files") || toml_key_exists(selected, "capability")) return 0;
    } else if (*p->build.system || p->nartifacts) {
        return 0;
    } else if (!strcmp(name, "system")) {
        if (toml_key_exists(selected, "files") || !GET(selected, "capability", name)) return 0;
        const char *lib = wpk_capability_library(name);
        if (!wpk_library_name(lib)) return 0;
        strcpy(p->ffi.capability, name);
        if (toml_key_exists(selected, "system_version") &&
            (!GET(selected, "system_version", p->ffi.system_version) ||
             !wpk_library_name(p->ffi.system_version))) return 0;
        strcpy(p->ffi.libraries[p->ffi.count++], lib);
    } else if (!strcmp(name, "static") || !strcmp(name, "shared")) {
        int shared = !strcmp(name, "shared");
        const toml_array_t *files;
        int n = array(selected, "files", WPK_MAX_ARTIFACTS, &files);
        if (n < 1 || toml_key_exists(selected, "capability")) return 0;
        for (int i = 0; i < n; i++) {
            const toml_table_t *v = toml_table_at(files, i);
            WpkArtifact *a = p->artifacts + p->nartifacts++;
            strcpy(a->target, p->ffi.target);
            if (!keys(v, "role path sha256") || !GET(v, "role", name) ||
                !GET(v, "path", a->path) || !GET(v, "sha256", a->digest) || !wpk_artifact_valid(a) ||
                strcmp(name, wpk_import_library(a->path) ? "import" : shared ? "shared" : "archive") ||
                (!i && wpk_import_library(a->path)) || (wpk_shared(a->path) || wpk_import_library(a->path)) != shared)
                return 0;
            for (int j = 0; j < i; ++j) if (!strcmp(p->artifacts[j].path, a->path)) return 0;
        }
    } else
        return 0;
    if (!wpk_artifact_set(p)) return 0;
    const toml_array_t *libs;
    int n = array(selected, "libraries", WPK_FFI_LIBS - (int)p->ffi.count, &libs);
    if (n < 0) return 0;
    for (int i = 0; i < n; i++) {
        if (!AT(libs, i, name) || !wpk_library_name(name)) return 0;
        strcpy(p->ffi.libraries[p->ffi.count++], name);
    }
    return 1;
}

static void c_type(FILE *out, const WpkApi *api, WpkType t) {
    const WpkNamedType *type = api->types + t.id;
    if (t.kind == WP_RECORD)
        fprintf(out, "%s%s", type->is_tag ? "struct " : "", type->c_name);
    else if (t.kind == WP_HANDLE)
        fprintf(out, "struct %s *", type->c_name);
    else if (t.kind == WP_CALLBACK) {
        fprintf(out, "%s (*)(", wpk_c_type(type->result));
        if (!type->count) fputs("void", out);
        for (int i = 0; i < type->count; i++) fprintf(out, "%s%s", i ? "," : "", wpk_c_type(type->types[i]));
        fputc(')', out);
    } else
        fputs(wpk_c_type(t.kind), out);
}

static int probe_source(FILE *out, const toml_table_t *native, const WpkApi *api) {
    const toml_array_t *headers;
    int n = array(native, "headers", 16, &headers);
    if (n < 1) return 0;
    fputs("#include <stddef.h>\n", out);
    char names[16][256];
    for (int i = 0; i < n; i++) {
        const char *h = names[i];
        if (!AT(headers, i, names[i]) || *h == '/' || *h == '.' || strstr(h, "..") || strstr(h, "//") ||
            strstr(h, "/./") || h[strlen(h) - 1] == '/' ||
            h[strspn(h, "abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789_./-")])
            return 0;
        for (int j = 0; j < i; j++)
            if (!wpk_case_order(names[j], h)) return 0;
        fprintf(out, "#include <%s>\n", h);
    }
    if (!api) return !ferror(out);
    fputs(
        "_Static_assert(sizeof(int)==4 && sizeof(double)==8 && sizeof(size_t)==8 && sizeof(void*)==8,\"ABI\");\n",
        out);
    for (int i = 0; i < api->ntypes; i++) {
        const WpkNamedType *t = api->types + i;
        if (t->kind != WP_RECORD) continue;
        fprintf(out, "typedef %s%s WpkRec%d;\n", t->is_tag ? "struct " : "", t->c_name, i);
        fprintf(out, "_Static_assert(sizeof(WpkRec%d)==%d && _Alignof(WpkRec%d)==%d,\"layout: %s\");\n", i,
                t->size, i, t->alignment, t->c_name);
        for (int j = 0; j < t->count; j++) {
            fprintf(out, "_Static_assert(offsetof(WpkRec%d,%s)==%d,\"offset: %s.%s\");\n", i, t->fields[j],
                    t->offsets[j], t->c_name, t->fields[j]);
            fprintf(out,
                    "_Static_assert(__builtin_types_compatible_p(__typeof__(&((WpkRec%d*)0)->%s),%s*),\"field "
                    "type\");\n",
                    i, t->fields[j], wpk_c_type(t->types[j]));
        }
    }
#ifdef __APPLE__
    fputs("const unsigned long long layout[] __attribute__((section(\"__DATA,__wpk_layout\")))={1", out);
#else
    fputs("const unsigned long long layout[] __attribute__((section(\".wpk_layout\")))={1", out);
#endif
    for (int i = 0; i < api->ntypes; i++) {
        const WpkNamedType *t = api->types + i;
        if (t->kind != WP_RECORD) continue;
        fprintf(out, ",sizeof(WpkRec%d),_Alignof(WpkRec%d)", i, i);
        for (int j = 0; j < t->count; j++) fprintf(out, ",offsetof(WpkRec%d,%s)", i, t->fields[j]);
    }
    fputs("};\n", out);
    for (int i = 0; i < api->count; i++) {
        const WpkFunction *f = api->functions + i;
        c_type(out, api, f->result);
        fprintf(out, " (*volatile ref%d)(", i);
        if (!f->count) fputs("void", out);
        for (int j = 0; j < f->count; j++) {
            if (j) fputc(',', out);
            c_type(out, api, f->args[j]);
        }
        fprintf(out, ")=&%s;\n#ifdef %s\n#error Macro cannot be exported: %s\n#endif\n", f->symbol, f->symbol,
                f->symbol);
    }
    fputs("int main(void){return 0;}\n", out);
    return !ferror(out);
}

static int probe(const char *root, const char *source, const WpkPackage *p, const WpkApi *api, FILE *ast) {
#if defined(__linux__)
    char paths[WPK_MAX_ARTIFACTS][WPK_PATH], libs[WPK_FFI_LIBS][WPK_NAME + 2];
    char *argv[96 + 4 * WPK_MAX_ARTIFACTS + WPK_FFI_LIBS + WPK_API_FUNCTIONS] = {"/usr/bin/prlimit",
                                                                                 "--fsize=67108864:67108864",
                                                                                 "--as=1610612736:1610612736",
                                                                                 "--nofile=128:128",
                                                                                 "--",
                                                                                 "/usr/bin/timeout",
                                                                                 "--kill-after=3",
                                                                                 "45",
                                                                                 "/usr/bin/bwrap",
                                                                                 "--unshare-user",
                                                                                 "--unshare-pid",
                                                                                 "--unshare-net",
                                                                                 "--unshare-ipc",
                                                                                 "--disable-userns",
                                                                                 "--cap-drop",
                                                                                 "ALL",
                                                                                 "--die-with-parent",
                                                                                 "--new-session",
                                                                                 "--clearenv",
                                                                                 "--setenv",
                                                                                 "PATH",
                                                                                 "/usr/bin:/bin",
                                                                                 "--setenv",
                                                                                 "LC_ALL",
                                                                                 "C",
                                                                                 "--ro-bind",
                                                                                 "/usr",
                                                                                 "/usr",
                                                                                 "--tmpfs",
                                                                                 "/usr/local",
                                                                                 "--remount-ro",
                                                                                 "/usr/local",
                                                                                 "--ro-bind-try",
                                                                                 "/bin",
                                                                                 "/bin",
                                                                                 "--ro-bind-try",
                                                                                 "/lib",
                                                                                 "/lib",
                                                                                 "--ro-bind-try",
                                                                                 "/lib64",
                                                                                 "/lib64",
                                                                                 "--proc",
                                                                                 "/proc",
                                                                                 "--dev",
                                                                                 "/dev",
                                                                                 "--size",
                                                                                 "67108864",
                                                                                 "--tmpfs",
                                                                                 "/tmp",
                                                                                 "--ro-bind",
                                                                                 (char *)source,
                                                                                 "/probe.c",
                                                                                 "--chdir",
                                                                                 "/tmp"};
    int n = 0;
    while (argv[n]) n++;
    char include[WPK_PATH], archives[WPK_MAX_ARTIFACTS][WPK_PATH];
    if (p->nartifacts) {
        if (!wpk_join(include, root, "include") || wpk_kind(include) != WPK_DIR) return 0;
        argv[n++] = "--ro-bind";
        argv[n++] = include;
        argv[n++] = "/source/include";
        for (size_t i = 0; i < p->nartifacts; i++) {
            if (!wpk_join(archives[i], root, p->artifacts[i].path) ||
                !wpk_join(paths[i], "/source", p->artifacts[i].path))
                return 0;
            argv[n++] = "--ro-bind";
            argv[n++] = archives[i];
            argv[n++] = paths[i];
        }
    }
    char *environment[] = {NULL};
    if (ast) {
        char exe[WIND_PATH_CAP], reader[WPK_PATH];
        if (!wind_executable_path(exe) || !wpk_parent(exe) || !wpk_join(reader, exe, "wndpkg-clang") ||
            wpk_kind(reader) != WPK_FILE)
            return 0;
        char *args[] = {"--ro-bind", reader,    "/reader", "--remount-ro", "/",
                        "--",        "/reader", "package", "/probe.c",     (char *)p->ffi.target};
        memcpy(argv + n, args, sizeof args);
        n += sizeof args / sizeof *args;
        for (int i = 0; i < api->count; i++) argv[n++] = (char *)api->functions[i].symbol;
        argv[n] = NULL;
        WindReaderReply r;
        if (wind_spawn_env(argv, ast, NULL, environment) || fseek(ast, 0, SEEK_SET) ||
            fread(&r, sizeof r, 1, ast) != 1 || r.magic != WIND_READER_MAGIC)
            return 0;
        if (r.status == C_HEADER_UNAVAILABLE)
            fprintf(
                stderr,
                "wndpkg: libclang is unavailable; use a libclang-enabled wndpkg-clang or manual declarations\n");
        else if (r.status != C_HEADER_OK && *r.detail)
            fprintf(stderr, "wndpkg: %.*s\n", (int)sizeof r.detail, r.detail);
        return r.status == C_HEADER_OK;
    }
    char object[WPK_PATH], layout[WPK_PATH];
    if (snprintf(object, sizeof object, "%s.o", source) >= (int)sizeof object ||
        snprintf(layout, sizeof layout, "%s.bin", source) >= (int)sizeof layout)
        return 0;
    FILE *out = wpk_open_new(object);
    if (!out || fclose(out)) return 0;
    out = wpk_open_new(layout);
    if (!out || fclose(out)) return 0;
    int object_mount = n;
    argv[n++] = "--bind";
    argv[n++] = object;
    argv[n++] = "/probe.o";
    int mounts_end = n;
    argv[n++] = "--remount-ro";
    argv[n++] = "/";
    argv[n++] = "--";
    char *compile[] = {"/usr/bin/gcc", "-std=gnu11", "-Werror", "-fno-lto", "-I/source/include",
                       "-c",           "/probe.c",   "-o",      "/probe.o", NULL};
    memcpy(argv + n, compile, sizeof compile);
    if (wind_spawn_env(argv, NULL, NULL, environment)) return 0;
    argv[object_mount] = "--ro-bind";
    char *symbols[] = {"/usr/bin/nm", "-u", "-P", "/probe.o", NULL};
    memcpy(argv + n, symbols, sizeof symbols);
    char symbols_path[WPK_PATH];
    if (snprintf(symbols_path, sizeof symbols_path, "%s.refs", source) >= (int)sizeof symbols_path) return 0;
    FILE *refs = wpk_open_new(symbols_path);
    if (!refs) return 0;
    int found[WPK_API_FUNCTIONS] = {0};
    char line[256];
    int valid = !wind_spawn_env(argv, refs, NULL, environment);
    if (fclose(refs) || !valid || !(refs = wpk_open_read(symbols_path))) return 0;
    while (valid && fgets(line, sizeof line, refs)) {
        char *space = strchr(line, ' ');
        if (!space || space[1] != 'U') continue;
        *space = 0;
        for (int i = 0; i < api->count; i++)
            if (!strcmp(api->functions[i].symbol, line)) found[i] = 1;
    }
    valid = valid && !ferror(refs);
    fclose(refs);
    if (!valid) return 0;
    for (int i = 0; i < api->count; i++)
        if (!found[i]) {
            fprintf(stderr, "wndpkg: Missing external C reference for '%s'\n", api->functions[i].symbol);
            return 0;
        }
    argv[n++] = "/usr/bin/gcc";
    argv[n++] = "/probe.o";
    argv[n++] = "-o";
    argv[n++] = "/tmp/probe";
    if (p->ndeps && p->nartifacts && wpk_shared(p->artifacts[0].path))
        argv[n++] = "-Wl,--allow-shlib-undefined";
    for (size_t i = 0; i < p->nartifacts; i++) argv[n++] = paths[i];
    for (size_t i = 0; i < p->ffi.count; i++) {
        snprintf(libs[i], sizeof libs[i], "-l%s", p->ffi.libraries[i]);
        argv[n++] = libs[i];
    }
    argv[n] = NULL;
    if (wind_spawn_env(argv, NULL, NULL, environment)) return 0;
    char *extract[] = {"--bind", layout,   "/layout", "--remount-ro", "/",        "--",      "/usr/bin/objcopy",
                       "-O",     "binary", "-j",      ".wpk_layout",  "/probe.o", "/layout", NULL};
    memcpy(argv + mounts_end, extract, sizeof extract);
    if (wind_spawn_env(argv, NULL, NULL, environment)) return 0;
    FILE *log = wpk_open_read(layout);
    if (!log) return 0;
    unsigned long long value;
    int ok = fread(&value, sizeof value, 1, log) == 1 && value == 1;
    for (int i = 0; ok && i < api->ntypes; i++) {
        const WpkNamedType *t = api->types + i;
        if (t->kind != WP_RECORD) continue;
        for (int j = -2; ok && j < t->count; j++) {
            unsigned expected = j == -2 ? t->size : j == -1 ? t->alignment : t->offsets[j];
            ok = fread(&value, sizeof value, 1, log) == 1 && value == expected;
        }
    }
    ok = ok && fgetc(log) == EOF && !ferror(log);
    fclose(log);
    return ok;
#else
    char *args[8 + WPK_MAX_ARTIFACTS + WPK_FFI_LIBS + WPK_API_FUNCTIONS] = {
        ast ? "reader" : "probe", (char *)root, (char *)source};
    int n = 3;
    for (size_t i = 0; i < p->nartifacts; i++) args[n++] = (char *)p->artifacts[i].path;
    args[n++] = "--libs";
    for (size_t i = 0; i < p->ffi.count; i++) args[n++] = (char *)p->ffi.libraries[i];
    args[n++] = "--symbols";
    for (int i = 0; i < api->count; i++) args[n++] = (char *)api->functions[i].symbol;
    FILE *result = ast ? ast : wind_temp_stream();
    int ok = result && wpk_vm(args, result) && !fseek(result, 0, SEEK_SET);
    if (ast) {
        WindReaderReply r;
        return ok && fread(&r, sizeof r, 1, ast) == 1 && r.magic == WIND_READER_MAGIC && r.status == C_HEADER_OK;
    }
    if (ok) ok = fgetc(result) == '1' && fgetc(result) == EOF;
    if (result) fclose(result);
    return ok;
#endif
}

static int write_api(const char *root, const char *dir, const char *encoded, int check, const WpkPackage *p) {
    char path[WPK_PATH], dest[WPK_PATH];
    if (!wpk_join(path, dir, WPK_API_FILE) || !wpk_join(dest, root, WPK_API_FILE)) return 0;
    if (check) {
        FILE *in = wpk_open_read(dest);
        if (!in) return 0;
        int ok = wpk_check_digest(in, p->ffi.api);
        fclose(in);
        return ok;
    }
    FILE *out = wpk_open_new(path);
    if (!out) return 0;
    int ok = fputs(encoded, out) >= 0 && wpk_flush(out);
    return !fclose(out) && ok && wpk_publish(path, dest, 1) && wpk_sync_directory(root);
}

static WpkStatus prepare(const char *root, const toml_table_t *native, WpkPackage *p, int check, WpkError *error) {
    char mode[16];
    if (!keys(native, "schema mode headers functions providers records resources callbacks subscriptions") ||
        !toml_int_in(native, "schema").ok || toml_int_in(native, "schema").u.i != 1 ||
        !GET(native, "mode", mode) || (strcmp(mode, "manual") && strcmp(mode, "clang")))
        return wpk_error(error, "Expected a manual or clang native interface (schema 1)");
    if (!provider(native, p)) return wpk_error(error, "Invalid or unavailable provider for %s", p->ffi.target);
    if (*p->build.system && !p->nartifacts && check != WPK_API_DRY_RUN)
        return wpk_error(error, "Use wndpkg install to prepare a source provider in isolation");
    WpkApi *api = calloc(1, sizeof *api);
    if (!api) return wpk_error(error, "Cannot allocate native interface");
    WpkStatus status = WPK_ERROR;
    char dir[WPK_PATH] = {0}, path[WPK_PATH];
    char *encoded = NULL;
    FILE *ast = NULL;
    if (wpk_check_package_entries(root, p, error) != WPK_OK) goto done;
    if (check != WPK_API_DRY_RUN && wpk_stage_directory(root, dir, error) != WPK_OK) goto done;
    const toml_array_t *functions;
    int count = array(native, "functions", WPK_API_FUNCTIONS, &functions);
    for (int i = 0; i < count; i++) {
        const toml_table_t *v = toml_table_at(functions, i);
        if (!v || mode_of(v, mode) != 1) continue;
        if (!id(v, "symbol", api->functions[api->count++].symbol)) {
            wpk_error(error, "Invalid C symbol in '%s'", p->name);
            goto done;
        }
    }
    if (api->count) {
        if (check == WPK_API_DRY_RUN) {
            wpk_error(error, "Clang preparation is unavailable in dry-run mode");
            goto done;
        }
        FILE *headers = wpk_join(path, dir, "headers.c") ? wpk_open_new(path) : NULL;
        int valid = headers && probe_source(headers, native, NULL);
        if (headers && fclose(headers)) valid = 0;
        ast = wind_temp_stream();
        if (!valid || !ast || !probe(root, path, p, api, ast)) {
            wpk_error(error, "Clang generation failed for '%s': check wndpkg-clang, libclang, sandbox and headers",
                      p->name);
            goto done;
        }
        memset(api, 0, sizeof *api);
    }
    if (!declarations(native, api, *p->entry != 0, mode, ast)) {
        wpk_error(error, "Invalid C signature, ownership or lifetime in '%s'", p->name);
        goto done;
    }
    FILE *out = check == WPK_API_DRY_RUN         ? wind_temp_stream()
                : wpk_join(path, dir, "probe.c") ? wpk_open_new(path)
                                                 : NULL;
    int ok = out && probe_source(out, native, api);
    if (out && fclose(out)) ok = 0;
    if (!ok || (check != WPK_API_DRY_RUN && !probe(root, path, p, api, NULL))) {
        char hint[128];
        const char *suggestion = p->nartifacts ? NULL : wpk_system_hint(p->ffi.libraries[0], hint);
        wpk_error(error,
                  "Isolated C ABI check failed for '%s': check sandbox, headers, layout and link dependencies%s%s",
                  p->name, suggestion ? ". If development files are missing, try: " : "",
                  suggestion ? suggestion : "");
        goto done;
    }
    encoded = wpk_api_encode(api, p->ffi.target);
    int pending_build = check == WPK_API_DRY_RUN && *p->build.system;
    if (!encoded || !wpk_sha256(encoded, strlen(encoded), p->ffi.api) || !wpk_plan_digest(p, p->ffi.plan) ||
        (!pending_build && !write_api(root, dir, encoded, check, p))) {
        wpk_error(error, "Cannot write or verify native interface for '%s'", p->name);
        goto done;
    }
    status = WPK_OK;
done:
    if (ast) fclose(ast);
    if (*dir) wpk_discard_tree(dir);
    free(encoded);
    free(api);
    return status;
}

WpkStatus wpk_prepare_api(const char *root, WpkPackage *pkg, int check, WpkError *error) {
    char path[WPK_PATH];
    toml_table_t *table = NULL;
    if (!wpk_join(path, root, "wind.toml") || wpk_read_toml(path, &table, error) != WPK_OK)
        return wpk_error(error, "Cannot read native package metadata");
    WpkStatus status = prepare(root, toml_table_in(table, "native"), pkg, check, error);
    toml_free(table);
    return status;
}

static WpkStatus prepared_plan(const char *root, WpkPackage *p, int check, WpkError *error) {
    char dest[WPK_PATH], dir[WPK_PATH], path[WPK_PATH];
    if (!wpk_join(dest, root, "wind.plan.toml")) return wpk_error(error, "Package path too long");
    if (check) {
        WpkPackage saved = {0};
        if (wpk_read_prepared(root, &saved, error) != WPK_OK || strcmp(saved.ffi.plan, p->ffi.plan) ||
            strcmp(saved.entry, p->entry))
            return wpk_error(error, "Prepared link plan differs");
        return WPK_OK;
    }
    if (wpk_stage_directory(root, dir, error) != WPK_OK) return WPK_ERROR;
    FILE *out = wpk_join(path, dir, "plan") ? wpk_open_new(path) : NULL;
    strcpy(p->digest, p->ffi.api);
    WpkSelection plan = {.items = p, .count = 1};
    int ok = out && wpk_catalog_write(out, &plan, error) == WPK_OK && wpk_flush(out);
    if (out && fclose(out)) ok = 0;
    if (ok) ok = wpk_publish(path, dest, 1) && wpk_sync_directory(root);
    wpk_discard_tree(dir);
    return ok ? WPK_OK : wpk_error(error, "Cannot write prepared link plan");
}

WpkStatus wpk_read_prepared(const char *root, WpkPackage *p, WpkError *error) {
    WpkEnvironment env = {0};
    WpkSelection plan = {0};
    if (!wpk_join(env.lock, root, "wind.plan.toml")) return wpk_error(error, "Package path too long");
    WpkStatus status = wpk_catalog_load(&plan, &env, error);
    if (status != WPK_OK) return status;
    if (plan.count != 1 || !*plan.items[0].ffi.target || *plan.items[0].source ||
        (*p->name && strcmp(p->name, plan.items[0].name)) || strcmp(plan.items[0].digest, plan.items[0].ffi.api) ||
        !wpk_native_target() || strcmp(plan.items[0].ffi.target, wpk_native_target()))
        status = wpk_error(error, "Invalid prepared native link plan");
    else
        *p = plan.items[0];
    wpk_selection_free(&plan);
    return status;
}

int wpk_generate_cli(int argc, char **argv) {
    const char *spec = NULL, *target = NULL;
    int check = 0;
    if (argc < 3 || strcmp(argv[2], "generate")) goto usage;
    for (int i = 3; i < argc; i++) {
        if (!strcmp(argv[i], "--check") && !check)
            check = 1;
        else if (!strcmp(argv[i], "--spec") && !spec && i + 1 < argc)
            spec = argv[++i];
        else if (!strcmp(argv[i], "--target") && !target && i + 1 < argc)
            target = argv[++i];
        else
            goto usage;
    }
    if (!target) goto usage;
    if (!wpk_native_target() || strcmp(target, wpk_native_target())) {
        fputs("wndpkg: No isolated ABI probe for this target\n", stderr);
        return 1;
    }
    char root[WPK_PATH];
    WpkPackage p = {0};
    WpkError error = {0};
    if (wpk_fullpath(".", root, &error) != WPK_OK) goto fail;
    if (!spec) {
        if (wpk_manifest(root, wpk_leaf(root), &p, &error) != WPK_OK || !*p.ffi.target ||
            wpk_prepare_api(root, &p, check, &error) != WPK_OK)
            goto fail;
    } else {
        const char *name = wpk_leaf(root);
        if (wpk_kind("wind.toml") != WPK_ABSENT || !wpk_package_name(name)) {
            fputs("wndpkg: --spec requires a manifest-free directory named after the package\n", stderr);
            return 1;
        }
        strcpy(p.name, name);
        strcpy(p.ffi.target, target);
        snprintf(p.entry, sizeof p.entry, "%s.wnd", name);
        if (wpk_kind(p.entry) == WPK_ABSENT) *p.entry = 0;
        toml_table_t *table = NULL;
        if (wpk_read_toml(spec, &table, &error) != WPK_OK) goto fail;
        int ok =
            keys(table, "native") && prepare(root, toml_table_in(table, "native"), &p, check, &error) == WPK_OK;
        toml_free(table);
        if (!ok || prepared_plan(root, &p, check, &error) != WPK_OK) goto fail;
    }
    printf("%s %s: interface %s, plan %s\n", p.name, target, p.ffi.api, p.ffi.plan);
    return 0;
fail:
    fprintf(stderr, "wndpkg: %s\n", *error.text ? error.text : "Invalid or missing native specification");
    return 1;
usage:
    fputs("Usage: wndpkg ffi generate --target TRIPLE [--spec FILE] [--check]\n", stderr);
    return 1;
}
