// SPDX-License-Identifier: GPL-3.0-only
#ifndef WNDPKG_PACKAGE_H
#define WNDPKG_PACKAGE_H

#include <stddef.h>
#include <stdio.h>

enum { WPK_PATH = 4096, WPK_NAME = 64, WPK_VERSION = 128, WPK_SHA256 = 65 };
enum { WPK_RANGE = 384, WPK_MAX_DEPS = 32, WPK_MAX_PACKAGES = 1024 };
enum { WPK_STORE_ID = 33 };
enum { WPK_SOURCE = 384, WPK_REMOTE_URL = 256 };
enum { WPK_TARGET = 48, WPK_ARTIFACT_PATH = 512, WPK_MAX_ARTIFACTS = 8 };

typedef enum { WPK_ERROR = -1, WPK_MISSING, WPK_OK } WpkStatus;
typedef struct { char text[512]; } WpkError;

typedef struct {
    char name[WPK_NAME];
    char range[WPK_RANGE];
} WpkRequirement;

typedef struct {
    char target[WPK_TARGET];
    char path[WPK_ARTIFACT_PATH];
    char digest[WPK_SHA256];
} WpkArtifact;

enum { WPK_FFI_LIBS = 16 };
typedef struct {
    char target[WPK_TARGET], api[WPK_SHA256], plan[WPK_SHA256];
    char capability[WPK_NAME];
    char system_version[WPK_NAME];
    char libraries[WPK_FFI_LIBS][WPK_NAME];
    size_t count;
} WpkFfiPlan;

typedef struct {
    char system[8];
    char output[WPK_ARTIFACT_PATH];
    char source[WPK_SHA256];
    char target[WPK_TARGET];
} WpkSourceBuild;

typedef struct {
    char name[WPK_NAME];
    char version[WPK_VERSION];
    char digest[WPK_SHA256];
    char entry[WPK_PATH];
    char source[WPK_SOURCE];
    char wind[WPK_RANGE];
    WpkArtifact artifacts[WPK_MAX_ARTIFACTS];
    WpkFfiPlan ffi;
    size_t nartifacts;
    WpkSourceBuild build;
    WpkRequirement deps[WPK_MAX_DEPS];
    size_t ndeps;
} WpkPackage;

typedef struct {
    char root[WPK_PATH];
    char lock[WPK_PATH];
    char store[WPK_PATH];
} WpkEnvironment;

typedef struct {
    WpkEnvironment env;
    WpkPackage *items;
    size_t count;
    WpkRequirement *roots;
    size_t nroots;
    int schema;
    int multi;
    char managed[WPK_STORE_ID];
    char sdk[WPK_SHA256];
} WpkSelection;

typedef struct WpkReader { void *lock; char compiler[WPK_PATH]; } WpkReader;
WpkStatus wpk_sdk(WpkSelection *plan, int preparing, WpkReader *reader, WpkError *error);

typedef enum { WPK_DEFAULT, WPK_LOCAL, WPK_GLOBAL } WpkScope;

int wpk_semver_valid(const char *text);
/* Оба аргумента должны пройти wpk_semver_valid. */
int wpk_semver_compare(const char *left, const char *right);
int wpk_requirement_valid(const char *range);
int wpk_requirement_matches(const char *range, const char *version, const char *digest);
int wpk_package_matches(const char *range, const WpkPackage *package);
int wpk_package_name(const char *name);
int wpk_entry_path(const char *entry);
int wpk_artifact_valid(const WpkArtifact *artifact);
int wpk_shared(const char *path);
int wpk_import_library(const char *path);
int wpk_artifact_set(const WpkPackage *package);
typedef int (*WpkSharedNeed)(const char *name, void *context);
int wpk_check_shared(FILE *file, const WpkArtifact *artifact, WpkSharedNeed need, void *context);
int wpk_digest(FILE *file, const char *text, char digest[WPK_SHA256]);
int wpk_build_valid(const WpkSourceBuild *build);
const char *wpk_native_target(void);
const WpkArtifact *wpk_native_artifact(const WpkPackage *package);

WpkStatus wpk_environment(WpkEnvironment *env, const char *directory, WpkScope scope,
                          const char *store, WpkError *error);
WpkStatus wpk_selection_load(WpkSelection *selection, const WpkEnvironment *env, WpkError *error);
WpkStatus wpk_read_environment(WpkSelection *selection, const WpkEnvironment *env, WpkReader *reader, WpkError *error);
void wpk_reader_close(WpkReader *reader);
const WpkPackage *wpk_selection_find(const WpkSelection *selection, const char *name);
int wpk_has_requirement(const WpkRequirement *items, size_t count, const char *name);
WpkStatus wpk_package_root(const WpkSelection *selection, const WpkPackage *package,
                           char root[WPK_PATH], WpkError *error);
WpkStatus wpk_verify_snapshot(const char *path, const char *digest, WpkError *error);
typedef struct WpkSourceIndex WpkSourceIndex;
WpkStatus wpk_snapshot_sources(const char *path, const char *digest, WpkSourceIndex **index, WpkError *error);
int wpk_snapshot_source_size(const WpkSourceIndex *index, const char *member, size_t *size);
int wpk_snapshot_source_matches(const WpkSourceIndex *index, const char *member, const void *bytes, size_t size);
void wpk_snapshot_sources_free(WpkSourceIndex *index);
WpkStatus wpk_source_path(const char *root, const char *entry, char path[WPK_PATH], WpkError *error);
WpkStatus wpk_source_open(const char *root, const char *entry, char path[WPK_PATH], FILE **stream, WpkError *error);
WpkStatus wpk_artifact_open(const char *root, const WpkArtifact *artifact, char path[WPK_PATH], FILE **stream, WpkError *error);
int wpk_path_absent(const char *path);
typedef int (*WpkSourceVisitor)(const char *path, FILE *stream, void *context);
WpkStatus wpk_visit_sources(const char *root, WpkSourceVisitor visit, void *context, WpkError *error);
void wpk_selection_free(WpkSelection *selection);

#endif
