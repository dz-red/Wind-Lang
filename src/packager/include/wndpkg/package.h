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
    char binding[WPK_PATH];
    char source[WPK_SOURCE];
    char wind[WPK_RANGE];
    WpkArtifact artifacts[WPK_MAX_ARTIFACTS];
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
    char managed[WPK_STORE_ID];
} WpkSelection;

typedef struct WpkReader { void *lock; } WpkReader;

typedef enum { WPK_DEFAULT, WPK_LOCAL, WPK_GLOBAL } WpkScope;

int wpk_semver_valid(const char *text);
/* Оба аргумента должны пройти wpk_semver_valid. */
int wpk_semver_compare(const char *left, const char *right);
int wpk_requirement_valid(const char *range);
int wpk_requirement_matches(const char *range, const char *version, const char *digest);
int wpk_package_matches(const char *range, const WpkPackage *package);
int wpk_package_name(const char *name);
int wpk_entry_path(const char *entry);
int wpk_binding_path(const char *entry);
int wpk_artifact_valid(const WpkArtifact *artifact);
int wpk_artifact_compare(const void *left, const void *right);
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
WpkStatus wpk_source_path(const char *root, const char *entry, char path[WPK_PATH], WpkError *error);
WpkStatus wpk_source_open(const char *root, const char *entry, char path[WPK_PATH], FILE **stream, WpkError *error);
WpkStatus wpk_binding_open(const char *root, const char *entry, char path[WPK_PATH], FILE **stream, WpkError *error);
WpkStatus wpk_native_header_open(const char *root, const char *header, char path[WPK_PATH], FILE **stream, WpkError *error);
WpkStatus wpk_artifact_open(const char *root, const WpkArtifact *artifact, char path[WPK_PATH], FILE **stream, WpkError *error);
int wpk_path_absent(const char *path);
typedef int (*WpkSourceVisitor)(const char *path, FILE *stream, void *context);
WpkStatus wpk_visit_sources(const char *root, WpkSourceVisitor visit, void *context, WpkError *error);
void wpk_selection_free(WpkSelection *selection);

#endif
