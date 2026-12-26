// SPDX-License-Identifier: GPL-3.0-only
#include "remote.h"
#include <archive.h>
#include <archive_entry.h>
#include <curl/curl.h>
#include <openssl/evp.h>
#include <stdlib.h>
#include <string.h>

typedef struct { FILE *file; WpkBytes *bytes; size_t limit, length, capacity; } Sink;

static size_t receive(char *buffer, size_t size, size_t count, void *context) {
    Sink *s = context;
    if (size && count > (s->limit - s->length) / size) return 0;
    size_t n = size * count;
    if (!n) return 0;
    if (s->file) {
        if (fwrite(buffer, 1, n, s->file) != n) return 0;
    } else {
        size_t needed = s->length + n + 1;
        if (needed > s->capacity) {
            size_t cap = needed + needed / 2;
            unsigned char *data = realloc(s->bytes->data, cap);
            if (!data) return 0;
            s->capacity = cap;
            s->bytes->data = data;
        }
        memcpy(s->bytes->data + s->length, buffer, n);
        s->bytes->length = s->length + n;
        s->bytes->data[s->bytes->length] = 0;
    }
    s->length += n;
    return n;
}

static WpkStatus request(const char *url, Sink *sink, WpkError *error) {
    if (!wpk_https_url(url)) return wpk_error(error, "Expected an HTTPS URL without credentials or fragments");
    if (curl_global_init(CURL_GLOBAL_DEFAULT) != CURLE_OK) return wpk_error(error, "Cannot initialize HTTPS");
    CURL *curl = curl_easy_init();
    CURLcode code = CURLE_FAILED_INIT;
    const char *ca = getenv("WNDPKG_CA_FILE");
    if (curl && curl_easy_setopt(curl, CURLOPT_URL, url) == CURLE_OK &&
#if LIBCURL_VERSION_NUM >= 0x075500
        curl_easy_setopt(curl, CURLOPT_PROTOCOLS_STR, "https") == CURLE_OK &&
#else
        curl_easy_setopt(curl, CURLOPT_PROTOCOLS, (long)CURLPROTO_HTTPS) == CURLE_OK &&
#endif
        curl_easy_setopt(curl, CURLOPT_SSL_VERIFYPEER, 1L) == CURLE_OK &&
        curl_easy_setopt(curl, CURLOPT_SSL_VERIFYHOST, 2L) == CURLE_OK &&
        curl_easy_setopt(curl, CURLOPT_FOLLOWLOCATION, 0L) == CURLE_OK &&
        curl_easy_setopt(curl, CURLOPT_FAILONERROR, 1L) == CURLE_OK &&
        curl_easy_setopt(curl, CURLOPT_CONNECTTIMEOUT, 10L) == CURLE_OK &&
        curl_easy_setopt(curl, CURLOPT_TIMEOUT, 90L) == CURLE_OK &&
        curl_easy_setopt(curl, CURLOPT_MAXFILESIZE_LARGE, (curl_off_t)sink->limit) == CURLE_OK &&
        curl_easy_setopt(curl, CURLOPT_WRITEFUNCTION, receive) == CURLE_OK &&
        curl_easy_setopt(curl, CURLOPT_WRITEDATA, sink) == CURLE_OK &&
        (!ca || !*ca || curl_easy_setopt(curl, CURLOPT_CAINFO, ca) == CURLE_OK)) {
        code = curl_easy_perform(curl);
        long response = 0;
        if (code == CURLE_OK && (curl_easy_getinfo(curl, CURLINFO_RESPONSE_CODE, &response) != CURLE_OK || response != 200))
            code = CURLE_HTTP_RETURNED_ERROR;
    }
    if (curl) curl_easy_cleanup(curl);
    curl_global_cleanup();
    return code == CURLE_OK ? WPK_OK : wpk_error(error, "HTTPS request failed for %s: %s", url, curl_easy_strerror(code));
}

WpkStatus wpk_http_bytes(const char *url, size_t limit, WpkBytes *bytes, WpkError *error) {
    *bytes = (WpkBytes){0};
    Sink sink = {.bytes = bytes, .limit = limit};
    WpkStatus status = request(url, &sink, error);
    if (status != WPK_OK) { free(bytes->data); *bytes = (WpkBytes){0}; }
    return status;
}

WpkStatus wpk_http_file(const char *url, FILE *file, size_t limit, WpkError *error) {
    Sink sink = {.file = file, .limit = limit};
    return request(url, &sink, error);
}

WpkStatus wpk_read_bytes(const char *path, size_t limit, WpkBytes *bytes, WpkError *error) {
    *bytes = (WpkBytes){0};
    FILE *file = wpk_open_read(path);
    if (!file) return wpk_error(error, "Cannot open file: %s", path);
    unsigned char *data = malloc(limit + 1);
    size_t n = data ? fread(data, 1, limit + 1, file) : 0;
    int ok = data && n <= limit && !ferror(file);
    fclose(file);
    if (!ok) {
        free(data);
        return wpk_error(error, "Cannot read file within the size limit: %s", path);
    }
    data[n] = 0;
    *bytes = (WpkBytes){data, n};
    return WPK_OK;
}

static void hex(const unsigned char bytes[32], char digest[WPK_SHA256]) {
    for (size_t i = 0; i < 32; ++i) snprintf(digest + i * 2, 3, "%02x", bytes[i]);
}

int wpk_sha256(const void *data, size_t length, char digest[WPK_SHA256]) {
    unsigned char bytes[32];
    if (!EVP_Digest(data, length, bytes, NULL, EVP_sha256(), NULL)) return 0;
    hex(bytes, digest);
    return 1;
}

WpkStatus wpk_sha256_file(const char *path, size_t limit, char digest[WPK_SHA256], WpkError *error) {
    FILE *input = wpk_open_read(path);
    EVP_MD_CTX *ctx = EVP_MD_CTX_new();
    int ok = input && ctx && EVP_DigestInit_ex(ctx, EVP_sha256(), NULL);
    unsigned char buffer[16384], bytes[32];
    while (ok) {
        size_t n = fread(buffer, 1, sizeof buffer, input);
        if (n > limit) { ok = 0; break; }
        limit -= n;
        ok = EVP_DigestUpdate(ctx, buffer, n);
        if (n < sizeof buffer) break;
    }
    if (ok) ok = !ferror(input) && EVP_DigestFinal_ex(ctx, bytes, NULL);
    EVP_MD_CTX_free(ctx);
    if (input) fclose(input);
    if (!ok) return wpk_error(error, "Cannot hash file within the size limit: %s", path);
    hex(bytes, digest);
    return WPK_OK;
}

int wpk_archive_member(const char *path, int directory, char out[WPK_PATH]) {
    if (!path) return 0;
    if (!strncmp(path, "./", 2)) path += 2;
    size_t n = strlen(path);
    if (!n || n >= WPK_PATH || *path == '/') return 0;
    memcpy(out, path, n + 1);
    if (directory && out[n - 1] == '/') out[--n] = '\0';
    if (!n) return 0;
    unsigned depth = 0;
    for (char *p = out; p;) {
        char *end = strchr(p, '/');
        if (end) *end = '\0';
        int ok = ++depth <= WPK_MAX_DEPTH && wpk_component(p) &&
            wpk_case_order(p, ".git") && wpk_case_order(p, "wind.lock") && wpk_case_order(p, "wind.lock.guard");
        if (!ok) return 0;
        if (end) *end++ = '/';
        p = end;
    }
    return 1;
}

static int extract_file(struct archive *reader, const WpkDir *dir, const char *name,
                        uint64_t *remaining, uint64_t expected) {
    FILE *file = wpk_dir_write(dir, name);
    if (!file) return 0;
    uint64_t written = 0;
    char buffer[16384];
    la_ssize_t n;
    int ok = 1;
    while ((n = archive_read_data(reader, buffer, sizeof buffer)) > 0) {
        if ((uint64_t)n > *remaining || (uint64_t)n > expected - written ||
            fwrite(buffer, 1, (size_t)n, file) != (size_t)n) { ok = 0; break; }
        *remaining -= (uint64_t)n;
        written += (uint64_t)n;
    }
    int closed = fclose(file);
    return ok && !closed && n == 0 && written == expected;
}

static int extract_member(struct archive *reader, const WpkDir *dir, char *member, int folder,
                          size_t *entries, uint64_t *remaining, uint64_t size) {
    char *rest = strchr(member, '/');
    if (!rest && !folder) {
        if (*entries == WPK_MAX_ENTRIES) return 0;
        ++*entries;
        return extract_file(reader, dir, member, remaining, size);
    }

    if (rest) *rest++ = '\0';
    WpkDir child;
    FILE *input;
    WpkFileKind kind = wpk_dir_entry(dir, member, &child, &input);
    if (input) fclose(input);
    if (kind == WPK_ABSENT) {
        if (*entries == WPK_MAX_ENTRIES || !wpk_dir_create(dir, member, &child)) return 0;
        ++*entries;
    } else if (kind != WPK_DIR) return 0;

    int ok = !rest || extract_member(reader, &child, rest, folder, entries, remaining, size);
    wpk_dir_close(&child);
    return ok;
}

static int names_order(const void *a, const void *b) {
    return wpk_case_order(*(char *const *)a, *(char *const *)b);
}

static int unique_paths(char **names, size_t count) {
    if (count > 1) qsort(names, count, sizeof *names, names_order);
    for (size_t i = 1; i < count; ++i) {
        const char *a = names[i - 1], *b = names[i];
        if (!wpk_case_order(a, b)) return 0;
        size_t n;
        while ((n = strcspn(a, "/")) == strcspn(b, "/") && a[n] == '/' && b[n] == '/') {
            char left[256], right[256];
            memcpy(left, a, n); left[n] = '\0';
            memcpy(right, b, n); right[n] = '\0';
            if (wpk_case_order(left, right)) break;
            if (strcmp(left, right)) return 0;
            a += n + 1;
            b += n + 1;
        }
        /* Явная запись каталога может предшествовать неявной. */
        size_t na = strcspn(a, "/"), nb = strcspn(b, "/");
        if (na == nb && (!a[na] || !b[nb]) && (a[na] || b[nb])) {
            char left[256], right[256];
            memcpy(left, a, na); left[na] = '\0';
            memcpy(right, b, nb); right[nb] = '\0';
            if (!wpk_case_order(left, right) && strcmp(left, right)) return 0;
        }
    }
    return 1;
}

WpkStatus wpk_unpack(const char *path, const char *directory, WpkError *error) {
    FILE *file = wpk_open_read(path);
    struct archive *reader = archive_read_new();
    char **names = calloc(WPK_MAX_ENTRIES, sizeof *names);
    size_t used = 0, headers = 0, entries = 0;
    uint64_t remaining = UINT64_C(256) * 1024 * 1024;
    int ok = file && reader && names &&
        archive_read_support_filter_gzip(reader) == ARCHIVE_OK &&
        archive_read_support_format_tar(reader) == ARCHIVE_OK &&
        archive_read_support_format_zip(reader) == ARCHIVE_OK &&
        archive_read_open_FILE(reader, file) == ARCHIVE_OK;
    WpkDir root;
    int opened = ok && wpk_dir_open(directory, &root, error) == WPK_OK;
    ok = opened;
    int code = ARCHIVE_FATAL;
    struct archive_entry *entry;
    while (ok && (code = archive_read_next_header(reader, &entry)) == ARCHIVE_OK) {
        if (++headers > WPK_MAX_ENTRIES) { ok = 0; break; }
        int folder = archive_entry_filetype(entry) == AE_IFDIR;
        const char *raw = archive_entry_pathname(entry);
        if (folder && !archive_entry_size(entry) && raw && (!strcmp(raw, "./") || !strcmp(raw, ".")) &&
            !archive_entry_hardlink(entry) && !archive_entry_symlink(entry)) continue;
        char member[WPK_PATH], output[WPK_PATH];
        la_int64_t size = archive_entry_size(entry);
        ok = (folder || archive_entry_filetype(entry) == AE_IFREG) && !archive_entry_is_encrypted(entry) &&
             !archive_entry_hardlink(entry) && !archive_entry_symlink(entry) && !archive_entry_sparse_count(entry) &&
             used < WPK_MAX_ENTRIES && size >= 0 && (!folder || size == 0) && (uint64_t)size <= remaining &&
             wpk_archive_member(raw, folder, member) && wpk_join(output, directory, member);
        if (!ok) break;
        names[used] = malloc(strlen(member) + 1);
        if (!names[used]) { ok = 0; break; }
        strcpy(names[used++], member);
        ok = extract_member(reader, &root, member, folder, &entries, &remaining, (uint64_t)size);
    }
    if (opened) wpk_dir_close(&root);
    if (reader) archive_read_free(reader);
    if (file) fclose(file);
    if (ok && code == ARCHIVE_EOF) ok = unique_paths(names, used);
    while (used) free(names[--used]);
    free(names);
    return ok && code == ARCHIVE_EOF ? WPK_OK :
        wpk_error(error, "Unsafe, unsupported or oversized archive: %s", path);
}

static WpkStatus archive_cache(const char *store, const WpkRemote *remote, int offline,
                                char path[WPK_PATH], WpkError *error) {
    char directory[WPK_PATH], staged[WPK_PATH], file[WPK_PATH], hash[WPK_SHA256];
    if (!wpk_join(directory, store, "downloads/sha256") || !wpk_join(path, directory, remote->archive_digest))
        return wpk_error(error, "Archive cache path is too long");
    if (wpk_kind(path) != WPK_ABSENT) {
        if (wpk_sha256_file(path, WPK_DOWNLOAD_BYTES, hash, error) != WPK_OK) return WPK_ERROR;
        return !strcmp(hash, remote->archive_digest) ? WPK_OK : wpk_error(error, "Cached archive SHA-256 mismatch");
    }
    if (offline) return wpk_error(error, "Verified archive is not available offline: %s", remote->archive_digest);
    if (wpk_mkdirs(directory, error) != WPK_OK || wpk_stage_directory(directory, staged, error) != WPK_OK)
        return WPK_ERROR;
    WpkStatus status = WPK_ERROR;
    if (!wpk_join(file, staged, "archive")) wpk_error(error, "Archive staging path is too long");
    else {
        FILE *out = wpk_open_new(file);
        if (!out) wpk_error(error, "Cannot create archive staging file");
        else {
            status = wpk_http_file(remote->archive_url, out, WPK_DOWNLOAD_BYTES, error);
            int ok = status == WPK_OK && wpk_flush(out);
            int closed = fclose(out);
            if (status == WPK_OK && (!ok || closed)) status = wpk_error(error, "Cannot flush staged archive");
            if (status == WPK_OK) status = wpk_sha256_file(file, WPK_DOWNLOAD_BYTES, hash, error);
            if (status == WPK_OK && strcmp(hash, remote->archive_digest))
                status = wpk_error(error, "Downloaded archive SHA-256 mismatch");
            if (status == WPK_OK && (!wpk_publish(file, path, 0) || !wpk_sync_directory(directory)))
                status = wpk_error(error, "Cannot publish verified archive");
        }
    }
    wpk_discard_tree(staged);
    return status;
}

WpkStatus wpk_remote_cached(const char *store, const WpkRemote *remote, WpkError *error) {
    char path[WPK_PATH];
    return archive_cache(store, remote, 1, path, error);
}

WpkStatus wpk_remote_materialize(const char *store, const char *objects, const WpkRemote *remote,
                                  WpkPackage *installed, int offline, WpkError *error) {
    char archive[WPK_PATH], staging[WPK_PATH], stage[WPK_PATH] = "";
    char pinned[WPK_SHA256] = {0};
    if (*installed->build.source) strcpy(pinned, installed->digest);
    WpkStatus status = archive_cache(store, remote, offline, archive, error);
    if (status != WPK_OK || (status = wpk_stage_directory(objects, staging, error)) != WPK_OK) return status;
    status = wpk_unpack(archive, staging, error);
    if (status == WPK_OK) status = wpk_stage_registry(staging, objects, stage, &remote->package, installed, error);
    if (status == WPK_OK && *pinned && strcmp(pinned, installed->digest))
        status = wpk_error(error, "Source build does not reproduce the pinned native snapshot");
    if (status == WPK_OK) status = wpk_publish_source(store, objects, stage, installed, error);
    if (*stage && wpk_kind(stage) == WPK_DIR) wpk_discard_tree(stage);
    wpk_discard_tree(staging);
    return status;
}

WpkStatus wpk_clean_downloads(const WpkEnvironment *env, int dry_run, WpkError *error) {
    char directory[WPK_PATH], guard[WPK_PATH];
    if (!wpk_join(directory, env->store, "downloads/sha256") || !wpk_join(guard, env->store, ".install.lock"))
        return wpk_error(error, "Download cache path is too long");
    if (wpk_kind(directory) == WPK_ABSENT) return WPK_OK;
    WpkLock lock;
    if ((dry_run ? wpk_lock_read(guard, &lock, error) : wpk_lock(guard, &lock, error)) != WPK_OK) return WPK_ERROR;
    WpkNames names;
    WpkStatus status = wpk_list(directory, &names, error);
    for (size_t i = 0; i < names.count && status == WPK_OK; ++i) {
        if (!wpk_digest_valid(names.items[i])) continue;
        char file[WPK_PATH];
        if (!wpk_join(file, directory, names.items[i]) || wpk_kind(file) != WPK_FILE) {
            status = wpk_error(error, "Unsafe entry in the download cache: %s", names.items[i]);
            break;
        }
        if (!dry_run) wpk_remove(file, 0);
        if (!dry_run && wpk_kind(file) != WPK_ABSENT) status = wpk_error(error, "Cannot remove downloaded archive: %s", file);
        else printf("%s downloaded sha256:%s\n", dry_run ? "Would remove" : "Removed", names.items[i]);
    }
    wpk_names_free(&names);
    if (!dry_run && status == WPK_OK && !wpk_sync_directory(directory))
        status = wpk_error(error, "Cannot synchronize the download cache directory");
    wpk_unlock(&lock);
    return status;
}
