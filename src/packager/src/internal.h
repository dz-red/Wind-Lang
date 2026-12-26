// SPDX-License-Identifier: GPL-3.0-only
#ifndef WNDPKG_INTERNAL_H
#define WNDPKG_INTERNAL_H

#include "wndpkg/package.h"
#include "wndpkg/ffi.h"
#include "toml.h"
#include <stdint.h>
#include <stdio.h>

typedef struct {
    uint32_t state[8];
    unsigned char pending[64];
    uint64_t bytes;
} WpkSha256;

void wpk_sha256_init(WpkSha256 *hash);
void wpk_sha256_update(WpkSha256 *hash, const void *data, size_t size);
void wpk_sha256_finish(WpkSha256 *hash, unsigned char digest[32]);
void wpk_sha256_hex(const unsigned char bytes[32], char digest[WPK_SHA256]);

int wpk_plan_digest(const WpkPackage *pkg, char digest[WPK_SHA256]);
int wpk_library_name(const char *name);
const char *wpk_capability_library(const char *name);
const char *wpk_system_hint(const char *library, char hint[128]);
int wpk_identifier(const char *name);
int wpk_api_valid(const WpkApi *api, int hybrid);
char *wpk_api_encode(const WpkApi *api, const char *target);
enum { WPK_API_GENERATE, WPK_API_CHECK, WPK_API_DRY_RUN };
WpkStatus wpk_prepare_api(const char *root, WpkPackage *pkg, int check, WpkError *error);
WpkStatus wpk_select_build(const char *root, WpkPackage *pkg, int signed_source, WpkError *error);
int wpk_vm(char **arguments, FILE *output);
WpkStatus wpk_verify_runtime_links(const WpkSelection *plan, WpkError *error);
WpkStatus wpk_read_prepared(const char *root, WpkPackage *pkg, WpkError *error);
int wpk_generate_cli(int argc, char **argv);
WpkStatus wpk_read_toml(const char *path, toml_table_t **out, WpkError *error);

typedef enum { WPK_ABSENT, WPK_FILE, WPK_DIR, WPK_UNSAFE, WPK_IO } WpkFileKind;
typedef struct { char **items; size_t count; } WpkNames;
enum { WPK_MAX_DEPTH = 24, WPK_MAX_ENTRIES = 16384 };
enum { WPK_MAX_DEPENDENCY_DEPTH = 128, WPK_VISITING = WPK_MAX_DEPENDENCY_DEPTH + 2 };
typedef struct {
#ifdef _WIN32
    void *handle;
    void **ancestors;
    size_t count;
    char path[WPK_PATH];
#else
    int fd;
#endif
} WpkDir;

WpkStatus wpk_error(WpkError *error, const char *format, ...);
int wpk_join(char out[WPK_PATH], const char *base, const char *suffix);
int wpk_desktop_image(FILE *file, const WpkArtifact *a, WpkSharedNeed need, void *context);
int wpk_desktop_object(FILE *file, long offset, long size, const WpkArtifact *a);
int wpk_absolute(const char *path);
int wpk_parent(char path[WPK_PATH]);
const char *wpk_leaf(const char *path);
int wpk_component(const char *name);
int wpk_snapshot_ignored(const char *name);
int wpk_path_equal(const char *a, const char *b);
int wpk_case_order(const char *a, const char *b);
WpkFileKind wpk_kind(const char *path);
WpkStatus wpk_fullpath(const char *path, char out[WPK_PATH], WpkError *error);
WpkStatus wpk_directory_path(const char *path, char out[WPK_PATH], WpkError *error);
WpkStatus wpk_dir_open(const char *path, WpkDir *dir, WpkError *error);
WpkFileKind wpk_dir_entry(const WpkDir *dir, const char *name, WpkDir *child, FILE **stream);
WpkStatus wpk_dir_list(const WpkDir *dir, WpkNames *names, WpkError *error);
int wpk_dir_create(const WpkDir *dir, const char *name, WpkDir *child);
FILE *wpk_dir_write(const WpkDir *dir, const char *name);
int wpk_dir_sync(const WpkDir *dir);
int wpk_dir_same(const WpkDir *a, const WpkDir *b);
void wpk_dir_close(WpkDir *dir);
int wpk_sync_directory(const char *path);
WpkStatus wpk_mkdirs(const char *path, WpkError *error);
WpkStatus wpk_list(const char *path, WpkNames *names, WpkError *error);
void wpk_names_free(WpkNames *names);
FILE *wpk_open_read(const char *path);
FILE *wpk_open_new(const char *path);
WpkStatus wpk_stage_directory(const char *parent, char out[WPK_PATH], WpkError *error);
int wpk_publish(const char *from, const char *to, int replace);
void wpk_remove(const char *path, int directory);
int wpk_flush(FILE *stream);

typedef struct { void *handle; int fd; } WpkLock;
WpkStatus wpk_lock(const char *path, WpkLock *lock, WpkError *error);
WpkStatus wpk_lock_read(const char *path, WpkLock *lock, WpkError *error);
void wpk_unlock(WpkLock *lock);

WpkStatus wpk_object_path(const char *store, const char *digest, char out[WPK_PATH], WpkError *error);
WpkStatus wpk_manifest(const char *root, const char *default_name, WpkPackage *package, WpkError *error);
WpkStatus wpk_manifest_open(const WpkDir *dir, const char *root, const char *default_name,
                            WpkPackage *package, WpkError *error);
int wpk_package_compare(const void *a, const void *b);
int wpk_identity_compare(const void *a, const void *b);
int wpk_requirement_compare(const void *a, const void *b);
int wpk_digest_valid(const char *digest);
int wpk_source_valid(const char *source);
int wpk_git_source(const char *source, char url[WPK_REMOTE_URL], char commit[65]);
int wpk_https_url(const char *url);
int wpk_origin_registry(const char *source, char id[WPK_NAME]);
const char *wpk_registry_requirement(const char *range, char id[WPK_NAME]);
WpkStatus wpk_selection_write(FILE *out, const WpkSelection *selection, WpkError *error);
WpkStatus wpk_combine(FILE *out, int count, char **paths, WpkError *error);
const char *wpk_target_abi(const char *target);
WpkStatus wpk_catalog_load(WpkSelection *catalog, const WpkEnvironment *env, WpkError *error);
WpkStatus wpk_catalog_write(FILE *out, const WpkSelection *catalog, WpkError *error);
typedef struct { char (*paths)[WPK_PATH]; size_t count; WpkRequirement *roots; size_t nroots; } WpkBatch;
WpkStatus wpk_batch_read(const char *path, WpkBatch *batch, WpkError *error);
void wpk_batch_free(WpkBatch *batch);

WpkStatus wpk_resolve(const WpkSelection *previous, const WpkSelection *catalog,
                      const WpkRequirement *roots, size_t nroots, const char *refresh,
                      const char *wind_version, WpkSelection *result, WpkError *error);
WpkStatus wpk_normal_environment(const WpkEnvironment *env, WpkEnvironment *out, WpkError *error);
WpkStatus wpk_managed_id(const char *store, char id[WPK_STORE_ID], WpkError *error);
WpkStatus wpk_registered_locks(const char *store, WpkNames *names, WpkError *error);
int wpk_registered(const WpkNames *names, const char *lock);

typedef WpkStatus (*WpkWrite)(FILE *file, const void *value, WpkError *error);
WpkStatus wpk_atomic_write(const char *path, WpkWrite write, const void *value, WpkError *error);
WpkStatus wpk_prepare_source(const char *path, const char *store, char source[WPK_PATH], WpkError *error);
WpkStatus wpk_stage_source(const char *source, const char *objects, char stage[WPK_PATH],
                           WpkPackage *package, int dry_run, WpkError *error);
WpkStatus wpk_publish_source(const char *store, const char *objects, const char *stage,
                             const WpkPackage *package, WpkError *error);
WpkStatus wpk_copy_snapshot(const WpkDir *source, const char *destination, char digest[WPK_SHA256],
                           WpkError *error);
WpkStatus wpk_snapshot_file(FILE *input, const WpkDir *destination, const char *name,
                           uint64_t *total, unsigned char digest[32], WpkError *error);
WpkStatus wpk_snapshot_digest(const char *path, char digest[WPK_SHA256], WpkError *error);
WpkStatus wpk_check_package_entries(const char *root, const WpkPackage *package, WpkError *error);
WpkStatus wpk_wind_path(char out[WPK_PATH], WpkError *error);
void wpk_build_doctor(void);
WpkStatus wpk_run_source_build(const char *root, const WpkSourceBuild *build, const char *scratch, FILE *archive, WpkError *error);
WpkStatus wpk_validate_plan(const WpkSelection *selection, WpkError *error);
WpkStatus wpk_artifact_member_open(const char *root, const char *entry, char path[WPK_PATH], FILE **stream, WpkError *error);
void wpk_discard_tree(const char *root);
WpkStatus wpk_write_lock(FILE *file, const void *value, WpkError *error);
WpkStatus wpk_write_catalog(FILE *file, const void *value, WpkError *error);
WpkStatus wpk_store_init(const WpkEnvironment *env, int dry_run, WpkError *error);
WpkStatus wpk_store_register(const WpkEnvironment *env, int dry_run, WpkError *error);
WpkStatus wpk_store_unregister(const WpkEnvironment *env, const char *path, int dry_run, WpkError *error);
WpkStatus wpk_gc(const WpkEnvironment *env, int dry_run, WpkError *error);
WpkStatus wpk_recover_store(const WpkEnvironment *env, int dry_run, WpkError *error);

#endif
