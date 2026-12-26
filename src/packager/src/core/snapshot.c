// SPDX-License-Identifier: GPL-3.0-only
#include "internal.h"
#include <stdlib.h>
#include <string.h>

#define SNAPSHOT_MAX_BYTES (UINT64_C(256) * 1024 * 1024)

typedef struct {
    WpkSha256 tree;
    WpkError *error;
    uint64_t bytes;
    size_t entries;
} Snapshot;

static int names_order(const void *a, const void *b) {
    return wpk_case_order(*(char *const *)a, *(char *const *)b);
}

static int byte_order(const void *a, const void *b) {
    return strcmp(*(char *const *)a, *(char *const *)b);
}

static int excluded(const char *name) {
    return !wpk_case_order(name, ".git") || !wpk_case_order(name, "wind.lock") ||
           !wpk_case_order(name, "wind.lock.guard");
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
        if (excluded(name)) continue;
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
        if (kind == WPK_FILE) status = wpk_snapshot_file(input, destination, name, &s->bytes, digest, s->error);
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

WpkStatus wpk_copy_snapshot(const WpkDir *source, const char *destination, char digest[WPK_SHA256],
                            WpkError *error) {
    WpkDir dir;
    if (destination && wpk_dir_open(destination, &dir, error) != WPK_OK) return WPK_ERROR;
    Snapshot s = {.error = error};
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
