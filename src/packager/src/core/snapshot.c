// SPDX-License-Identifier: GPL-3.0-only
#include "internal.h"
#include <stdlib.h>
#include <string.h>

#define SNAPSHOT_MAX_BYTES (UINT64_C(256) * 1024 * 1024)

typedef struct {
    char *path;
    size_t size;
    unsigned char digest[32];
} SourceRecord;

struct WpkSourceIndex {
    SourceRecord *items;
    size_t count, capacity;
};

typedef struct {
    WpkSha256 tree;
    WpkError *error;
    uint64_t bytes;
    size_t entries;
    WpkSourceIndex *sources;
} Snapshot;

static int names_order(const void *a, const void *b) {
    return wpk_case_order(*(char *const *)a, *(char *const *)b);
}

static int byte_order(const void *a, const void *b) {
    return strcmp(*(char *const *)a, *(char *const *)b);
}

static int source_order(const void *a, const void *b) {
    const SourceRecord *x = a, *y = b;
    return strcmp(x->path, y->path);
}

static int record_source(WpkSourceIndex *index, const char *path, size_t size, const unsigned char digest[32]) {
    if (index->count == index->capacity) {
        size_t capacity = index->capacity ? index->capacity * 2 : 16;
        SourceRecord *items = realloc(index->items, capacity * sizeof *items);
        if (!items) return 0;
        index->items = items;
        index->capacity = capacity;
    }
    char *copy = malloc(strlen(path) + 1);
    if (!copy) return 0;
    SourceRecord *record = &index->items[index->count++];
    record->path = strcpy(copy, path);
    record->size = size;
    memcpy(record->digest, digest, sizeof record->digest);
    return 1;
}

static const SourceRecord *find_source(const WpkSourceIndex *index, const char *member) {
    if (!index->count) return NULL;
    SourceRecord key = {.path = (char *)member};
    return bsearch(&key, index->items, index->count, sizeof *index->items, source_order);
}

int wpk_snapshot_source_size(const WpkSourceIndex *index, const char *member, size_t *size) {
    const SourceRecord *record = find_source(index, member);
    if (!record) return 0;
    *size = record->size;
    return 1;
}

int wpk_snapshot_source_matches(const WpkSourceIndex *index, const char *member, const void *bytes, size_t size) {
    const SourceRecord *record = find_source(index, member);
    if (!record || record->size != size) return 0;
    WpkSha256 hash;
    unsigned char digest[32];
    wpk_sha256_init(&hash);
    wpk_sha256_update(&hash, bytes, size);
    wpk_sha256_finish(&hash, digest);
    return !memcmp(digest, record->digest, sizeof digest);
}

void wpk_snapshot_sources_free(WpkSourceIndex *index) {
    if (!index) return;
    for (size_t i = 0; i < index->count; ++i) free(index->items[i].path);
    free(index->items);
    free(index);
}

WpkStatus wpk_snapshot_file(FILE *in, const WpkDir *destination, const char *name,
                           uint64_t *total, unsigned char digest[32], WpkError *error) {
    FILE *out = destination ? wpk_dir_write(destination, name) : NULL;
    WpkSha256 hash;
    wpk_sha256_init(&hash);
    int ok = in && (!destination || out);
    unsigned char buffer[16384];
    while (ok) {
        size_t n = fread(buffer, 1, sizeof buffer, in);
        if (n > SNAPSHOT_MAX_BYTES - *total) { ok = 0; break; }
        *total += n;
        wpk_sha256_update(&hash, buffer, n);
        ok = !out || fwrite(buffer, 1, n, out) == n;
        if (n < sizeof buffer) break;
    }
    if (ok) ok = !ferror(in) && (!out || wpk_flush(out));
    if (ok) wpk_sha256_finish(&hash, digest);
    if (in) fclose(in);
    if (out && fclose(out)) ok = 0;
    return ok ? WPK_OK : wpk_error(error, "Cannot copy or hash snapshot file within limits: %s", name);
}

static void hash_record(WpkSha256 *hash, int directory, const char *path, const unsigned char digest[32]) {
    size_t n = strlen(path);
    unsigned char prefix[] = {directory ? 'D' : 'F', (unsigned char)(n >> 8), (unsigned char)n};
    wpk_sha256_update(hash, prefix, sizeof prefix);
    wpk_sha256_update(hash, path, n);
    if (!directory) wpk_sha256_update(hash, digest, 32);
}

static WpkStatus walk(Snapshot *s, const WpkDir *source, const WpkDir *destination, const char *relative, int depth) {
    if (depth > WPK_MAX_DEPTH) return wpk_error(s->error, "Snapshot directory depth exceeds the limit");
    WpkNames names;
    if (wpk_dir_list(source, &names, s->error) != WPK_OK) return WPK_ERROR;
    WpkStatus status = WPK_OK;
    if (names.count > 1) qsort(names.items, names.count, sizeof *names.items, names_order);
    for (size_t i = 1; i < names.count; ++i) {
        if (wpk_case_order(names.items[i - 1], names.items[i])) continue;
        status = wpk_error(s->error, "Case-insensitive snapshot path collision: %s", names.items[i]);
        break;
    }
    if (names.count > 1) qsort(names.items, names.count, sizeof *names.items, byte_order);
    for (size_t i = 0; i < names.count && status == WPK_OK; ++i) {
        const char *name = names.items[i];
        if (wpk_snapshot_ignored(name)) continue;
        char key[WPK_PATH];
        if (!wpk_component(name) || !wpk_join(key, relative, name) || ++s->entries > WPK_MAX_ENTRIES) {
            status = wpk_error(s->error, "Invalid path or too many snapshot entries: %s", name);
            break;
        }
        if (!depth && !wpk_case_order(name, "wind.toml") && strcmp(name, "wind.toml")) {
            status = wpk_error(s->error, "Package manifest must be named exactly wind.toml");
            break;
        }
        WpkDir from, to;
        FILE *input;
        WpkFileKind kind = wpk_dir_entry(source, name, &from, &input);
        unsigned char digest[32];
        if (kind == WPK_FILE) {
            uint64_t before = s->bytes;
            status = wpk_snapshot_file(input, destination, name, &s->bytes, digest, s->error);
            if (status == WPK_OK && s->sources && wpk_entry_path(key) &&
                !record_source(s->sources, key, (size_t)(s->bytes - before), digest))
                status = wpk_error(s->error, "Cannot index verified package sources");
        }
        else if (kind != WPK_DIR)
            status = wpk_error(s->error, "Snapshot entry is not a regular file or directory: %s", key);
        if (status == WPK_OK) hash_record(&s->tree, kind == WPK_DIR, key, digest);
        if (kind == WPK_DIR) {
            if (status == WPK_OK) {
                if (destination && !wpk_dir_create(destination, name, &to))
                    status = wpk_error(s->error, "Cannot create staged directory: %s", key);
                else {
                    status = walk(s, &from, destination ? &to : NULL, key, depth + 1);
                    if (destination) wpk_dir_close(&to);
                }
            }
            wpk_dir_close(&from);
        }
    }
    wpk_names_free(&names);
    if (status == WPK_OK && destination && !wpk_dir_sync(destination))
        return wpk_error(s->error, "Cannot synchronize staged snapshot directory: %s", relative);
    return status;
}

static WpkStatus copy_snapshot(const WpkDir *source, const char *destination, char digest[WPK_SHA256],
                               WpkSourceIndex *sources, WpkError *error) {
    WpkDir dir;
    if (destination && wpk_dir_open(destination, &dir, error) != WPK_OK) return WPK_ERROR;
    Snapshot s = {.error = error, .sources = sources};
    wpk_sha256_init(&s.tree);
    const char domain[] = "wndpkg-local-snapshot-v1";
    wpk_sha256_update(&s.tree, domain, sizeof domain);
    WpkStatus status = walk(&s, source, destination ? &dir : NULL, "", 0);
    if (destination) wpk_dir_close(&dir);
    if (status == WPK_OK) {
        unsigned char bytes[32];
        wpk_sha256_finish(&s.tree, bytes);
        wpk_sha256_hex(bytes, digest);
    }
    return status;
}

WpkStatus wpk_copy_snapshot(const WpkDir *source, const char *destination, char digest[WPK_SHA256],
                            WpkError *error) {
    return copy_snapshot(source, destination, digest, NULL, error);
}

WpkStatus wpk_snapshot_digest(const char *path, char digest[WPK_SHA256], WpkError *error) {
    WpkDir dir;
    if (wpk_dir_open(path, &dir, error) != WPK_OK) return WPK_ERROR;
    WpkStatus status = wpk_copy_snapshot(&dir, NULL, digest, error);
    wpk_dir_close(&dir);
    return status;
}

WpkStatus wpk_verify_snapshot(const char *path, const char *expected, WpkError *error) {
    char digest[WPK_SHA256];
    WpkStatus status = wpk_snapshot_digest(path, digest, error);
    if (status != WPK_OK) return status;
    if (strcmp(digest, expected)) return wpk_error(error, "Stored snapshot digest mismatch: %s", path);
    return WPK_OK;
}

WpkStatus wpk_snapshot_sources(const char *path, const char *expected, WpkSourceIndex **out, WpkError *error) {
    *out = NULL;
    WpkSourceIndex *index = calloc(1, sizeof *index);
    if (!index) return wpk_error(error, "Cannot allocate verified package source index");
    WpkDir dir;
    WpkStatus status = wpk_dir_open(path, &dir, error);
    if (status == WPK_OK) {
        char digest[WPK_SHA256];
        status = copy_snapshot(&dir, NULL, digest, index, error);
        wpk_dir_close(&dir);
        if (status == WPK_OK && strcmp(digest, expected))
            status = wpk_error(error, "Stored snapshot digest mismatch: %s", path);
    }
    if (status != WPK_OK) {
        wpk_snapshot_sources_free(index);
        return status;
    }
    if (index->count > 1) qsort(index->items, index->count, sizeof *index->items, source_order);
    *out = index;
    return WPK_OK;
}
