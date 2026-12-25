// SPDX-License-Identifier: GPL-3.0-only
#include "remote.h"
#include <cjson/cJSON.h>
#include <openssl/evp.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

enum { HEX_KEY = 64, RAW_SIGNATURE = 64, CACHE_HEADER = HEX_KEY + RAW_SIGNATURE };
#ifdef WPK_OFFICIAL_CONFIG
#include WPK_OFFICIAL_CONFIG
#else
#define WPK_OFFICIAL_URL ""
#define WPK_OFFICIAL_KEY ""
#define WPK_OFFICIAL_FLOOR "0"
#endif

WpkStatus wpk_official(const WpkEnvironment *env, WpkError *error) {
    if (!*WPK_OFFICIAL_KEY) return wpk_error(error, "This build has no official trust anchor");
    return wpk_registry_cli(env, WPK_REG_ADD, "official", WPK_OFFICIAL_URL, WPK_OFFICIAL_KEY,
                            WPK_OFFICIAL_FLOOR, NULL, 1, 0, error);
}
typedef struct {
    char id[WPK_NAME], directory[WPK_PATH], url[WPK_REMOTE_URL], key[HEX_KEY + 1], digest[WPK_SHA256];
    uint64_t floor, generation;
    int disabled;
} Registry;
typedef struct { WpkRemotes packages; uint64_t generation, expires; } Index;
typedef struct { const Registry *registry; const WpkBytes *json, *signature; } Cached;

static int decimal(const char *text, uint64_t *value) {
    *value = 0;
    if (!text || !*text || (text[0] == '0' && text[1])) return 0;
    for (const char *p = text; *p; ++p) {
        if (*p < '0' || *p > '9' || *value > (UINT64_MAX - (unsigned)(*p - '0')) / 10) return 0;
        *value = *value * 10 + (unsigned)(*p - '0');
    }
    return 1;
}

static int key_valid(const char *key) { return key && strlen(key) == HEX_KEY && strspn(key, "0123456789abcdef") == HEX_KEY; }

static unsigned char nybble(char c) { return (unsigned char)(c <= '9' ? c - '0' : c - 'a' + 10); }

static int verify(const char *key, const unsigned char *data, size_t n, const unsigned char *signature) {
    if (!key_valid(key)) return 0;
    unsigned char bytes[32];
    for (size_t i = 0; i < sizeof bytes; ++i) bytes[i] = (unsigned char)(nybble(key[2 * i]) * 16 + nybble(key[2 * i + 1]));
    EVP_PKEY *pub = EVP_PKEY_new_raw_public_key(EVP_PKEY_ED25519, NULL, bytes, sizeof bytes);
    EVP_MD_CTX *ctx = EVP_MD_CTX_new();
    int ok = pub && ctx && EVP_DigestVerifyInit(ctx, NULL, NULL, NULL, pub) == 1 &&
        EVP_DigestVerify(ctx, signature, RAW_SIGNATURE, data, n) == 1;
    EVP_MD_CTX_free(ctx);
    EVP_PKEY_free(pub);
    return ok;
}

static int registry_path(const char *store, const char *id, char out[WPK_PATH]) {
    char base[WPK_PATH];
    return id && wpk_package_name(id) && wpk_join(base, store, "registries") && wpk_join(out, base, id);
}

static WpkStatus load_registry(const char *store, const char *id, Registry *registry, WpkError *error) {
    *registry = (Registry){0};
    char path[WPK_PATH];
    if (!registry_path(store, id, registry->directory) || !wpk_join(path, registry->directory, "trust"))
        return wpk_error(error, "Invalid registry identifier or path");
    if (wpk_kind(path) == WPK_ABSENT) return WPK_MISSING;
    WpkDir dir;
    if (wpk_dir_open(registry->directory, &dir, error) != WPK_OK) return WPK_ERROR;
    wpk_dir_close(&dir);
    WpkBytes data;
    if (wpk_read_bytes(path, 512, &data, error) != WPK_OK) return WPK_ERROR;
    char *fields[6], *p = (char *)data.data;
    int ok = !memchr(data.data, 0, data.length);
    for (size_t i = 0; ok && i < sizeof fields / sizeof *fields; ++i) {
        fields[i] = p;
        p = strchr(p, '\n');
        if (!p) ok = 0;
        else *p++ = '\0';
    }
    ok = ok && !*p && wpk_https_url(fields[0]) && key_valid(fields[1]) &&
         decimal(fields[2], &registry->floor) && registry->floor > 0 &&
         decimal(fields[3], &registry->generation) &&
         (registry->generation ? wpk_digest_valid(fields[4]) : !strcmp(fields[4], "-")) &&
         (!strcmp(fields[5], "0") || !strcmp(fields[5], "1"));
    if (ok) {
        strcpy(registry->id, id);
        strcpy(registry->url, fields[0]);
        strcpy(registry->key, fields[1]);
        if (registry->generation) strcpy(registry->digest, fields[4]);
        registry->disabled = fields[5][0] == '1';
    }
    if (ok && !strcmp(id, "official")) {
        uint64_t minimum;
        ok = decimal(WPK_OFFICIAL_FLOOR, &minimum) && minimum && registry->floor >= minimum &&
            !strcmp(registry->key, WPK_OFFICIAL_KEY) && !strcmp(registry->url, WPK_OFFICIAL_URL);
    }
    free(data.data);
    return ok ? WPK_OK : wpk_error(error, "Invalid registry trust record for '%s'", id);
}

static WpkStatus write_registry(FILE *file, const void *value, WpkError *error) {
    const Registry *r = value;
    if (fprintf(file, "%s\n%s\n%llu\n%llu\n%s\n%d\n", r->url, r->key, (unsigned long long)r->floor,
                (unsigned long long)r->generation, *r->digest ? r->digest : "-", r->disabled) < 0)
        return wpk_error(error, "Cannot write registry trust record");
    return WPK_OK;
}

static WpkStatus commit_registry(const Registry *r, WpkError *error) {
    char path[WPK_PATH];
    if (!wpk_join(path, r->directory, "trust")) return wpk_error(error, "Registry trust path is too long");
    return wpk_atomic_write(path, write_registry, r, error);
}

static const char *string(const cJSON *item, const char *key) {
    const cJSON *value = cJSON_GetObjectItemCaseSensitive(item, key);
    return cJSON_IsString(value) ? value->valuestring : NULL;
}

static int keys(const cJSON *item, const char *const *allowed, size_t count) {
    if (!cJSON_IsObject(item) || count > 16) return 0;
    unsigned seen = 0;
    const cJSON *value;
    cJSON_ArrayForEach(value, item) {
        size_t i = 0;
        while (i < count && strcmp(value->string, allowed[i])) ++i;
        if (i == count || (seen & (1u << i))) return 0;
        seen |= 1u << i;
    }
    return 1;
}

#define KEYS(item, allowed) keys(item, allowed, sizeof allowed / sizeof *allowed)

static const char *limited_string(const cJSON *item, const char *key, size_t cap) {
    const char *value = string(item, key);
    return value && *value && strlen(value) < cap ? value : NULL;
}

static int index_deps(const cJSON *item, WpkPackage *package, const char *id) {
    const cJSON *deps = cJSON_GetObjectItemCaseSensitive(item, "dependencies");
    if (!deps) return 1;
    if (!cJSON_IsObject(deps)) return 0;
    const cJSON *value;
    cJSON_ArrayForEach(value, deps) {
        if (package->ndeps == WPK_MAX_DEPS || !wpk_package_name(value->string) || !cJSON_IsString(value) ||
            !wpk_requirement_valid(value->valuestring) || strchr(value->valuestring, ':') ||
            wpk_has_requirement(package->deps, package->ndeps, value->string)) return 0;
        WpkRequirement *req = &package->deps[package->ndeps++];
        strcpy(req->name, value->string);
        int n = snprintf(req->range, sizeof req->range, "registry:%s:%s", id, value->valuestring);
        if (n < 0 || n >= (int)sizeof req->range) return 0;
    }
    if (package->ndeps > 1) qsort(package->deps, package->ndeps, sizeof *package->deps, wpk_requirement_compare);
    return 1;
}

static int index_build(const cJSON *item, WpkPackage *package) {
    const cJSON *build = cJSON_GetObjectItemCaseSensitive(item, "build");
    if (!build) return 1;
    const char *const fields[] = {"system", "output"};
    const char *system = limited_string(build, "system", sizeof package->build.system);
    const char *output = limited_string(build, "output", sizeof package->build.output);
    if (!*package->ffi.target || !KEYS(build, fields) || !system || !output) return 0;
    strcpy(package->build.system, system);
    strcpy(package->build.output, output);
    return wpk_build_valid(&package->build);
}

static int parse_remote(const cJSON *item, const Registry *registry, WpkRemote *remote) {
    const char *const allowed[] = {"name", "version", "entry", "wind", "dependencies", "archive", "sha256", "snapshot", "target",
                                   "build"};
    if (!KEYS(item, allowed)) return 0;
    const char *name = limited_string(item, "name", WPK_NAME), *version = limited_string(item, "version", WPK_VERSION);
    const char *entry = limited_string(item, "entry", WPK_PATH), *target = string(item, "target");
    const char *archive = limited_string(item, "archive", WPK_REMOTE_URL), *sha = string(item, "sha256");
    const char *snapshot = string(item, "snapshot"), *wind = limited_string(item, "wind", WPK_RANGE);
    if (!name || !wpk_package_name(name) || !version || !wpk_semver_valid(version) ||
        (!entry && (!target || !strcmp(target, "any") || cJSON_GetObjectItemCaseSensitive(item, "entry"))) ||
        (entry && !wpk_entry_path(entry)) ||
        !target ||
        !archive || !wpk_https_url(archive) || !sha || !wpk_digest_valid(sha) || !snapshot || !wpk_digest_valid(snapshot) ||
        (cJSON_GetObjectItemCaseSensitive(item, "wind") && (!wind || strchr(wind, ':') || !wpk_requirement_valid(wind))))
        return 0;
    WpkPackage *p = &remote->package;
    strcpy(p->name, name);
    strcpy(p->version, version);
    if (entry) strcpy(p->entry, entry);
    if (!strcmp(target, "native") || !strcmp(target, "ffi")) {
        if (!wpk_native_target()) return 0;
        strcpy(p->ffi.target, wpk_native_target());
    }
    strcpy(p->digest, snapshot);
    if (wind) strcpy(p->wind, wind);
    strcpy(remote->archive_url, archive);
    strcpy(remote->archive_digest, sha);
    snprintf(p->source, sizeof p->source, "registry:%s:sha256:%s", registry->id, sha);
    return index_build(item, p) && !strcmp(target, *p->build.system ? "native" : *p->ffi.target ? "ffi" : "any") &&
           index_deps(item, p, registry->id);
}

static int json_profile(const unsigned char *data, size_t size) {
    unsigned depth = 0;
    int string_mode = 0;
    for (size_t i = 0; i < size; ++i) {
        unsigned char c = data[i];
        if (c == '\\' || c > 126 || (c < 32 && (string_mode || !strchr("\n\r\t", c) || !c))) return 0;
        if (c == '"') string_mode = !string_mode;
        if (string_mode) continue;
        if ((c == '{' || c == '[') && ++depth > 16) return 0;
        if (c == '}' || c == ']') {
            if (!depth) return 0;
            --depth;
        }
    }
    return size && !depth && !string_mode;
}

static char *proposal(const WpkPackage *p, const char *url, const char *hash, WpkRemote *result) {
    cJSON *item = cJSON_CreateObject();
    char *json = NULL;
    Registry preview = {.id = "preview"};
    if (!item || !cJSON_AddStringToObject(item, "name", p->name) ||
        !cJSON_AddStringToObject(item, "version", p->version) ||
        (*p->entry && !cJSON_AddStringToObject(item, "entry", p->entry)) ||
        (*p->wind && !cJSON_AddStringToObject(item, "wind", p->wind)) ||
        !cJSON_AddStringToObject(item, "target", *p->build.system ? "native" : "any") ||
        !cJSON_AddStringToObject(item, "archive", url) ||
        !cJSON_AddStringToObject(item, "sha256", hash) ||
        !cJSON_AddStringToObject(item, "snapshot", p->digest)) goto done;
    if (*p->build.system) {
        cJSON *build = cJSON_AddObjectToObject(item, "build");
        if (!build || !cJSON_AddStringToObject(build, "system", p->build.system) ||
            !cJSON_AddStringToObject(build, "output", p->build.output)) goto done;
    }
    cJSON *deps = cJSON_AddObjectToObject(item, "dependencies");
    if (!deps) goto done;
    for (size_t i = 0; i < p->ndeps; i++)
        if (!strcmp(p->name, p->deps[i].name) ||
            !cJSON_AddStringToObject(deps, p->deps[i].name, p->deps[i].range)) goto done;
    if (parse_remote(item, &preview, result)) json = cJSON_PrintUnformatted(item);
done:
    cJSON_Delete(item);
    return json;
}

WpkStatus wpk_publish_preview(const char *archive, const char *url, WpkError *error) {
    char cwd[WPK_PATH], root[WPK_PATH], tree[WPK_PATH], file[WPK_PATH], stage[WPK_PATH] = "";
    char hash[WPK_SHA256];
    WpkBytes bytes = {0};
    WpkPackage p = {0}, installed;
    WpkRemote result = {0};
    char *json = NULL;
    if (!wpk_https_url(url) || strlen(url) >= WPK_REMOTE_URL ||
        strpbrk(url, "?#")) return wpk_error(error, "Expected a fixed HTTPS archive URL");
    if (wpk_fullpath(".", cwd, error) != WPK_OK || wpk_stage_directory(cwd, root, error) != WPK_OK)
        return WPK_ERROR;
    WpkStatus status = WPK_ERROR;
    if (wpk_read_bytes(archive, WPK_DOWNLOAD_BYTES, &bytes, error) != WPK_OK) goto done;
    const char *path = strchr(url + 8, '/');
    if (!wpk_sha256(bytes.data, bytes.length, hash) || !path || !strstr(path, hash) ||
        strstr(path, "/../") || strstr(path, "/./")) {
        wpk_error(error, "Include the archive SHA-256 in the HTTPS path");
        goto done;
    }
    FILE *out = wpk_join(file, root, "archive") ? wpk_open_new(file) : NULL;
    int ok = out && fwrite(bytes.data, 1, bytes.length, out) == bytes.length;
    if (!out || fclose(out) || !ok) {
        wpk_error(error, "Cannot stage the publication archive");
        goto done;
    }
    if (wpk_stage_directory(root, tree, error) != WPK_OK || wpk_unpack(file, tree, error) != WPK_OK ||
        wpk_manifest(tree, "", &p, error) != WPK_OK || wpk_snapshot_digest(tree, p.digest, error) != WPK_OK) goto done;
    if (!*p.version || (*p.ffi.target && !*p.build.system) ||
        !(json = proposal(&p, url, hash, &result)) || !json_profile((unsigned char *)json, strlen(json))) {
        wpk_error(error, "Expected a versioned Pure Wind or source package with registry-compatible metadata");
        goto done;
    }
    if (wpk_stage_registry(tree, root, stage, &result.package, &installed, error) != WPK_OK) goto done;
    status = puts(json) < 0 ? wpk_error(error, "Cannot write registry entry") : WPK_OK;
done:
    cJSON_free(json);
    free(bytes.data);
    wpk_discard_tree(root);
    return status;
}

static int version_order(const void *a, const void *b) {
    const WpkRemote *left = a, *right = b;
    int order = strcmp(left->package.name, right->package.name);
    return order ? order : strcmp(left->package.version, right->package.version);
}

static WpkStatus parse_index(const Registry *r, const unsigned char *data, size_t length, Index *index, WpkError *error) {
    *index = (Index){0};
    if (!json_profile(data, length)) return wpk_error(error, "Invalid registry JSON encoding for '%s'", r->id);
    const char *const allowed[] = {"schema", "id", "generation", "expires", "packages"};
    cJSON *json = cJSON_ParseWithLengthOpts((const char *)data, length + 1, NULL, 1);
    const cJSON *schema = cJSON_GetObjectItemCaseSensitive(json, "schema");
    const char *id = string(json, "id");
    const cJSON *packages = cJSON_GetObjectItemCaseSensitive(json, "packages");
    int count = cJSON_GetArraySize(packages);
    int ok = KEYS(json, allowed) && cJSON_IsNumber(schema) && schema->valuedouble == 1 && id &&
        !strcmp(id, r->id) && decimal(string(json, "generation"), &index->generation) && index->generation &&
        decimal(string(json, "expires"), &index->expires) && index->expires && cJSON_IsArray(packages) &&
        count >= 0 && count <= WPK_MAX_PACKAGES;
    if (ok && count) index->packages.items = calloc((size_t)count, sizeof *index->packages.items);
    if (count && !index->packages.items) ok = 0;
    const cJSON *item;
    cJSON_ArrayForEach(item, packages) {
        if (!ok) break;
        ok = parse_remote(item, r, &index->packages.items[index->packages.count]);
        if (ok) ++index->packages.count;
    }
    if (ok && count > 1) {
        qsort(index->packages.items, index->packages.count, sizeof *index->packages.items, version_order);
        for (size_t i = 1; i < index->packages.count; ++i)
            if (!version_order(&index->packages.items[i - 1], &index->packages.items[i])) ok = 0;
    }
    cJSON_Delete(json);
    if (ok) return WPK_OK;
    free(index->packages.items);
    *index = (Index){0};
    return wpk_error(error, "Invalid or ambiguous signed registry index for '%s'", r->id);
}

WpkStatus wpk_check_index(const char *path, WpkError *error) {
    WpkBytes data;
    if (wpk_read_bytes(path, WPK_INDEX_BYTES, &data, error) != WPK_OK) return WPK_ERROR;
    Registry r = {.id = "official"};
    Index index = {0};
    WpkStatus status = parse_index(&r, data.data, data.length, &index, error);
    free(data.data);
    free(index.packages.items);
    if (status == WPK_OK) puts("Unsigned registry schema OK; no trust granted");
    return status;
}

static int cache_path(const Registry *r, const char *digest, char out[WPK_PATH]) {
    char suffix[sizeof "index-" + WPK_SHA256];
    snprintf(suffix, sizeof suffix, "index-%s", digest);
    return wpk_join(out, r->directory, suffix);
}

static WpkStatus cached_index(const Registry *r, Index *index, int *trusted, WpkError *error) {
    *index = (Index){0};
    *trusted = 0;
    if (!r->generation) return WPK_MISSING;
    char path[WPK_PATH], key[HEX_KEY + 1], digest[WPK_SHA256];
    WpkBytes file;
    if (!cache_path(r, r->digest, path)) return wpk_error(error, "Registry cache path is too long");
    if (wpk_read_bytes(path, CACHE_HEADER + WPK_INDEX_BYTES, &file, error) != WPK_OK) return WPK_ERROR;
    WpkStatus status = WPK_ERROR;
    if (file.length > CACHE_HEADER) {
        memcpy(key, file.data, HEX_KEY);
        key[HEX_KEY] = '\0';
        const unsigned char *json = file.data + CACHE_HEADER;
        size_t n = file.length - CACHE_HEADER;
        if (wpk_sha256(json, n, digest) && !strcmp(r->digest, digest) && verify(key, json, n, file.data + HEX_KEY)) {
            status = parse_index(r, json, n, index, error);
            if (status == WPK_OK && index->generation == r->generation) {
                time_t now = time(NULL);
                *trusted = !r->disabled && !strcmp(r->key, key) && index->generation >= r->floor &&
                    now >= 0 && index->expires > (uint64_t)now;
            } else status = wpk_error(error, "Cached generation does not match trust record for '%s'", r->id);
        } else status = wpk_error(error, "Cached index failed verification for '%s'", r->id);
    } else status = wpk_error(error, "Cached index is truncated for '%s'", r->id);
    free(file.data);
    if (status != WPK_OK) { free(index->packages.items); *index = (Index){0}; }
    return status;
}

static WpkStatus write_index(FILE *file, const void *value, WpkError *error) {
    const Cached *cache = value;
    return fwrite(cache->registry->key, 1, HEX_KEY, file) == HEX_KEY &&
           fwrite(cache->signature->data, 1, RAW_SIGNATURE, file) == RAW_SIGNATURE &&
           fwrite(cache->json->data, 1, cache->json->length, file) == cache->json->length ?
        WPK_OK : wpk_error(error, "Cannot write signed registry index");
}

static int immutable(const Index *old, const Index *next) {
    size_t i = 0, j = 0;
    while (i < old->packages.count && j < next->packages.count) {
        const WpkRemote *a = &old->packages.items[i], *b = &next->packages.items[j];
        int order = version_order(a, b);
        if (order < 0 || (!order && (memcmp(&a->package, &b->package, sizeof a->package) ||
                                     strcmp(a->archive_url, b->archive_url)))) return 0;
        if (!order) ++i;
        ++j;
    }
    return i == old->packages.count;
}

static WpkStatus sync_registry(Registry *r, int offline, int dry_run, WpkError *error) {
    if (r->disabled) return wpk_error(error, "Registry '%s' is disabled", r->id);
    Index old, next = {0};
    int trusted;
    WpkStatus status = cached_index(r, &old, &trusted, error);
    if (status == WPK_ERROR) return status;
    if (offline || dry_run) {
        free(old.packages.items);
        if (dry_run) {
            printf("Would synchronize '%s' from %s (no network or writes)\n", r->id, r->url);
            return WPK_OK;
        }
        return trusted ? WPK_OK : wpk_error(error, "No current verified offline index for '%s'", r->id);
    }
    WpkBytes json = {0}, signature = {0};
    char url[WPK_PATH], signature_url[WPK_PATH], digest[WPK_SHA256], path[WPK_PATH];
    int ok = wpk_join(url, r->url, "index.json") && wpk_join(signature_url, r->url, "index.sig");
    status = ok ? wpk_http_bytes(url, WPK_INDEX_BYTES, &json, error) :
                  wpk_error(error, "Registry index URL is too long");
    if (status == WPK_OK) status = wpk_http_bytes(signature_url, RAW_SIGNATURE, &signature, error);
    if (status == WPK_OK && (signature.length != RAW_SIGNATURE || !json.data ||
        !verify(r->key, json.data, json.length, signature.data) || !wpk_sha256(json.data, json.length, digest)))
        status = wpk_error(error, "Invalid Ed25519 registry signature for '%s'", r->id);
    if (status == WPK_OK) status = parse_index(r, json.data, json.length, &next, error);
    time_t now = time(NULL);
    if (status == WPK_OK && (now < 0 || next.expires <= (uint64_t)now))
        status = wpk_error(error, "Signed registry index for '%s' has expired", r->id);
    if (status == WPK_OK && (next.generation < r->floor || next.generation < r->generation ||
        (next.generation == r->generation && strcmp(digest, r->digest))))
        status = wpk_error(error, "Registry rollback or changed index at the same generation for '%s'", r->id);
    if (status == WPK_OK && !immutable(&old, &next))
        status = wpk_error(error, "Registry '%s' changed or removed a published version", r->id);
    if (status == WPK_OK && !cache_path(r, digest, path))
        status = wpk_error(error, "Registry cache path is too long");
    if (status == WPK_OK) {
        Cached cache = {r, &json, &signature};
        status = wpk_atomic_write(path, write_index, &cache, error);
    }
    if (status == WPK_OK) {
        char prior[WPK_SHA256];
        strcpy(prior, r->digest);
        strcpy(r->digest, digest);
        r->generation = next.generation;
        status = commit_registry(r, error);
        if (status == WPK_OK) {
            if (*prior && strcmp(prior, digest) && cache_path(r, prior, path)) wpk_remove(path, 0);
            printf("Synchronized %s: generation %llu (%zu versions)\n", r->id,
                   (unsigned long long)r->generation, next.packages.count);
        }
    }
    free(json.data);
    free(signature.data);
    free(old.packages.items);
    free(next.packages.items);
    return status;
}

static WpkStatus configure(const char *store, int rotate, const char *id, const char *url,
                            const char *key, const char *floor, int dry_run, WpkError *error) {
    Registry r;
    WpkStatus status = load_registry(store, id, &r, error);
    uint64_t minimum;
    if (status == WPK_ERROR) return status;
    if (!key_valid(key) || !decimal(floor, &minimum) || !minimum)
        return wpk_error(error, "Expected a hex Ed25519 public key and a positive minimum generation");
    if (!strcmp(id, "official") && (rotate || !url || strcmp(url, WPK_OFFICIAL_URL) ||
        strcmp(key, WPK_OFFICIAL_KEY) || strcmp(floor, WPK_OFFICIAL_FLOOR)))
        return wpk_error(error, "Official trust must match the signed distribution");
    if (rotate) {
        if (status != WPK_OK || minimum < r.floor || minimum < r.generation)
            return wpk_error(error, "Key rotation must retain the recorded generation floor");
    } else {
        if (status == WPK_OK) return wpk_error(error, "Registry '%s' is already configured", id);
        if (!url || !wpk_https_url(url) || strlen(url) + sizeof "/index.json" >= WPK_REMOTE_URL)
            return wpk_error(error, "Expected an HTTPS registry base URL");
        strcpy(r.id, id);
        strcpy(r.url, url);
    }
    strcpy(r.key, key);
    r.floor = minimum;
    if (dry_run) { printf("Would change trust for '%s'\n", id); return WPK_OK; }
    if (wpk_mkdirs(r.directory, error) != WPK_OK) return WPK_ERROR;
    status = commit_registry(&r, error);
    if (status == WPK_OK) printf("%s registry '%s'\n", rotate ? "Rotated key for" : "Added", id);
    return status;
}

static WpkStatus registry_names(const char *store, WpkNames *names, WpkError *error) {
    *names = (WpkNames){0};
    char directory[WPK_PATH];
    if (!wpk_join(directory, store, "registries")) return wpk_error(error, "Registry path is too long");
    if (wpk_kind(directory) == WPK_ABSENT) return WPK_OK;
    return wpk_list(directory, names, error);
}

WpkStatus wpk_remote_collect(const char *store, const WpkNames *sources, WpkRemotes *remotes, WpkError *error) {
    *remotes = (WpkRemotes){0};
    WpkStatus status = WPK_OK;
    for (size_t i = 0; i < sources->count && status == WPK_OK; ++i) {
        Registry r;
        WpkStatus loaded = load_registry(store, sources->items[i], &r, error);
        if (loaded == WPK_ERROR) { status = loaded; break; }
        if (loaded == WPK_MISSING || r.disabled) continue;
        Index index;
        int trusted;
        loaded = cached_index(&r, &index, &trusted, error);
        if (loaded == WPK_ERROR) { status = loaded; break; }
        size_t count = index.packages.count;
        if (count > WPK_MAX_PACKAGES - remotes->count)
            status = wpk_error(error, "Too many versions across configured registries");
        else if (count) {
            WpkRemote *next = realloc(remotes->items, (remotes->count + count) * sizeof *next);
            if (!next) status = wpk_error(error, "Cannot allocate registry candidates");
            else {
                remotes->items = next;
                for (size_t j = 0; j < count; ++j) index.packages.items[j].fresh = trusted;
                memcpy(next + remotes->count, index.packages.items, count * sizeof *next);
                remotes->count += count;
            }
        }
        free(index.packages.items);
    }
    if (status != WPK_OK) { free(remotes->items); *remotes = (WpkRemotes){0}; }
    return status;
}

const WpkRemote *wpk_remote_find(const WpkRemotes *remotes, const WpkPackage *package) {
    for (size_t i = 0; i < remotes->count; ++i) {
        const WpkPackage *candidate = &remotes->items[i].package;
        if (!wpk_identity_compare(candidate, package) ||
            (*package->build.source && !strcmp(candidate->digest, package->build.source) &&
             !strcmp(candidate->source, package->source) && !strcmp(candidate->name, package->name) &&
             !strcmp(candidate->version, package->version))) return &remotes->items[i];
    }
    return NULL;
}

static WpkStatus show_index(const Registry *r, WpkRegistryCommand action, const char *query, WpkError *error) {
    if (r->disabled) return wpk_error(error, "Registry '%s' is disabled", r->id);
    Index index;
    int trusted;
    WpkStatus status = cached_index(r, &index, &trusted, error);
    if (status != WPK_OK) return status == WPK_MISSING ? wpk_error(error, "Synchronize registry '%s' first", r->id) : status;
    int found = 0;
    for (size_t i = 0; i < index.packages.count; ++i) {
        const WpkRemote *candidate = &index.packages.items[i];
        const WpkPackage *p = &candidate->package;
        if (action == WPK_REG_INFO ? strcmp(query, p->name) != 0 : query && !strstr(p->name, query)) continue;
        ++found;
        printf("%s/%s@%s%s\n", r->id, p->name, p->version, trusted ? "" : " (stale)");
        if (action == WPK_REG_INFO)
            printf("  %s\n  %s\n  snapshot sha256:%s\n", candidate->archive_url, p->source, p->digest);
    }
    free(index.packages.items);
    return found || action != WPK_REG_INFO ? WPK_OK : wpk_error(error, "Package not found in registry '%s'", r->id);
}

WpkStatus wpk_registry_cli(const WpkEnvironment *env, WpkRegistryCommand action, const char *id,
                           const char *url, const char *key, const char *floor, const char *query,
                           int offline, int dry_run, WpkError *error) {
    char store[WPK_PATH], guard[WPK_PATH];
    if (wpk_directory_path(env->store, store, error) != WPK_OK) return WPK_ERROR;
    if (!wpk_join(guard, store, ".install.lock")) return wpk_error(error, "Registry lock path is too long");
    int toggle = action == WPK_REG_ENABLE || action == WPK_REG_DISABLE;
    int write = !dry_run && (toggle || action == WPK_REG_ADD || action == WPK_REG_ROTATE ||
                             (action == WPK_REG_SYNC && !offline));
    if (write && wpk_mkdirs(store, error) != WPK_OK) return WPK_ERROR;
    WpkLock lock;
    int locked = write || wpk_kind(guard) != WPK_ABSENT;
    if (locked && (write ? wpk_lock(guard, &lock, error) : wpk_lock_read(guard, &lock, error)) != WPK_OK)
        return WPK_ERROR;
    WpkStatus status = WPK_OK;
    if (action == WPK_REG_ADD || action == WPK_REG_ROTATE) status = configure(store, action == WPK_REG_ROTATE, id, url, key, floor, dry_run, error);
    else if (action == WPK_REG_LIST) {
        WpkNames names;
        status = registry_names(store, &names, error);
        for (size_t i = 0; i < names.count && status == WPK_OK; ++i) {
            Registry r;
            if (!wpk_package_name(names.items[i])) continue;
            WpkStatus loaded = load_registry(store, names.items[i], &r, error);
            if (loaded == WPK_ERROR) status = loaded;
            if (loaded == WPK_OK) printf("%s %s (generation %llu%s)\n", r.id, r.url,
                                         (unsigned long long)r.generation, r.disabled ? ", disabled" : "");
        }
        wpk_names_free(&names);
    } else {
        Registry r;
        status = load_registry(store, id, &r, error);
        if (status == WPK_MISSING) status = wpk_error(error, "Registry '%s' is not configured", id);
        if (status == WPK_OK && toggle) {
            r.disabled = action == WPK_REG_DISABLE;
            if (!dry_run) status = commit_registry(&r, error);
            if (status == WPK_OK) printf("%s registry '%s'%s\n",
                r.disabled ? "Disable" : "Enable", id, dry_run ? " (dry run)" : "");
        } else if (status == WPK_OK) {
            status = action == WPK_REG_SYNC ? sync_registry(&r, offline, dry_run, error) :
                show_index(&r, action, query, error);
        }
    }
    if (locked) wpk_unlock(&lock);
    return status;
}
