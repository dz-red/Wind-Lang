// SPDX-License-Identifier: GPL-3.0-only
#ifndef WNDPKG_FFI_H
#define WNDPKG_FFI_H
#include "package.h"

enum {
    WPK_API_FUNCTIONS = 128,
    WPK_API_TYPES = 32,
    WPK_API_ARGS = 16,
    WPK_API_FIELDS = 32,
    WPK_API_LIMIT = 512 * 1024
};
#define WPK_API_FILE "wind.api.toml"
#ifdef _WIN64
#define WPK_API_ABI "c-llp64-le-v1"
#else
#define WPK_API_ABI "c-lp64-le-v1"
#endif

typedef enum {
    WP_VOID,
    WP_INT,
    WP_DOUBLE,
    WP_CSTR,
    WP_SIZE,
    WP_INTS,
    WP_CONST_INTS,
    WP_DOUBLES,
    WP_CONST_DOUBLES,
    WP_BYTES,
    WP_CONST_BYTES,
    WP_U8,
    WP_CONST_U8,
    WP_RECORD,
    WP_HANDLE,
    WP_CALLBACK,
    WP_UINT,
    WP_UCHAR,
    WP_CONST_HANDLE,
    WP_MUT_CSTR,
    WP_OUT_HANDLE,
    WP_NULL_CSTR_OUT,
    WP_KIND_COUNT
} WpkKind;

typedef struct {
    WpkKind kind;
    unsigned id;
} WpkType;
typedef struct {
    char name[WPK_NAME], c_name[WPK_NAME], create[WPK_NAME], close[WPK_NAME];
    WpkKind kind;
    int is_tag, count, size, alignment;
    char fields[WPK_API_FIELDS][WPK_NAME];
    int offsets[WPK_API_FIELDS];
    WpkKind types[WPK_API_FIELDS], result;
} WpkNamedType;

typedef enum {
    WPK_MAIN_ONLY, WPK_THREAD_BOUND, WPK_SERIALIZED, WPK_THREAD_SAFE, WPK_TRANSFERABLE
} WpkThreadPolicy;

typedef struct {
    char name[WPK_NAME], symbol[WPK_NAME];
    WpkThreadPolicy threading;
    int exported, count, discard_result;
    WpkType result, args[WPK_API_ARGS];
    unsigned lengths[WPK_API_ARGS];
    char off[WPK_NAME];
} WpkFunction;

typedef struct {
    WpkNamedType types[WPK_API_TYPES];
    WpkFunction functions[WPK_API_FUNCTIONS];
    int ntypes, count;
} WpkApi;

WpkStatus wpk_api_open(const char *root, const WpkPackage *package, char path[WPK_PATH], FILE **stream,
                       WpkError *error);
WpkStatus wpk_api_decode(const char *data, const WpkPackage *package, WpkApi *api, WpkError *error);
int wpk_check_digest(FILE *file, const char *expected);
const char *wpk_c_type(WpkKind kind);
int wpk_is_handle(WpkKind kind);
#endif
