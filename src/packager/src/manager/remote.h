// SPDX-License-Identifier: GPL-3.0-only
#ifndef WNDPKG_REMOTE_H
#define WNDPKG_REMOTE_H

#include "internal.h"
#include <stdint.h>

enum { WPK_INDEX_BYTES = 2 * 1024 * 1024, WPK_DOWNLOAD_BYTES = 128 * 1024 * 1024 };

typedef struct { unsigned char *data; size_t length; } WpkBytes;

typedef struct {
    WpkPackage package;
    char archive_url[WPK_REMOTE_URL];
    char archive_digest[WPK_SHA256];
    int fresh;
} WpkRemote;

typedef struct { WpkRemote *items; size_t count; } WpkRemotes;

typedef enum {
    WPK_REG_ADD, WPK_REG_ROTATE, WPK_REG_DISABLE, WPK_REG_ENABLE, WPK_REG_LIST, WPK_REG_SYNC, WPK_REG_SEARCH, WPK_REG_INFO
} WpkRegistryCommand;

WpkStatus wpk_registry_cli(const WpkEnvironment *env, WpkRegistryCommand action, const char *id,
                           const char *url, const char *key, const char *floor, const char *query,
                           int offline, int dry_run, WpkError *error);
WpkStatus wpk_remote_collect(const char *store, const WpkNames *sources, WpkRemotes *remotes, WpkError *error);
WpkStatus wpk_clean_downloads(const WpkEnvironment *env, int dry_run, WpkError *error);
const WpkRemote *wpk_remote_find(const WpkRemotes *remotes, const WpkPackage *package);
WpkStatus wpk_remote_materialize(const char *store, const char *objects, const WpkRemote *remote,
                                  WpkPackage *installed, int offline, WpkError *error);
WpkStatus wpk_remote_cached(const char *store, const WpkRemote *remote, WpkError *error);
WpkStatus wpk_http_bytes(const char *url, size_t limit, WpkBytes *bytes, WpkError *error);
WpkStatus wpk_http_file(const char *url, FILE *file, size_t limit, WpkError *error);
WpkStatus wpk_read_bytes(const char *path, size_t limit, WpkBytes *bytes, WpkError *error);
int wpk_sha256(const void *data, size_t length, char digest[WPK_SHA256]);
WpkStatus wpk_sha256_file(const char *path, size_t limit, char digest[WPK_SHA256], WpkError *error);
WpkStatus wpk_unpack(const char *archive, const char *directory, WpkError *error);
WpkStatus wpk_publish_preview(const char *archive, const char *url, WpkError *error);
WpkStatus wpk_check_index(const char *path, WpkError *error);
WpkStatus wpk_official(const WpkEnvironment *env, WpkError *error);
int wpk_archive_member(const char *path, int directory, char out[WPK_PATH]);
WpkStatus wpk_stage_registry(const char *source, const char *objects, char stage[WPK_PATH],
                              const WpkPackage *expected, WpkPackage *installed, WpkError *error);
WpkStatus wpk_verify_registry_manifest(const char *root, WpkPackage *expected, WpkError *error);
WpkStatus wpk_stage_git(const char *tree, const char *url, const char *objects, char stage[WPK_PATH],
                        WpkPackage *package, WpkError *error);
WpkStatus wpk_fetch_git(const char *store, const char *source, char work[WPK_PATH],
                        char tree[WPK_PATH], WpkError *error);

#endif
