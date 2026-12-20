// SPDX-License-Identifier: GPL-3.0-only

#ifndef WIND_CIMPORTS_H
#define WIND_CIMPORTS_H

#include "lexer/lexer.h"
#include "diagnostics/errors.h"

enum { WIND_C_MAX_PARAMS = 16 };

typedef struct WindCHeader WindCHeader;
typedef struct WindCOwnership WindCOwnership;
typedef struct WindCResource WindCResource;
typedef struct WindCSubscription WindCSubscription;

enum { WIND_C_RECORD_FIELDS = 32, WIND_C_RECORD_NAME = 128 };

typedef struct {
    char name[WIND_C_RECORD_NAME];
    TokenKind type;
    long long offset;
} WindCField;

typedef struct WindCRecord {
    char c_type[WIND_C_RECORD_NAME + sizeof "struct "];
    int nfields;
    long long size, alignment;
    WindCField fields[WIND_C_RECORD_FIELDS];
} WindCRecord;

typedef struct {
    TokenKind result;
    int nargs;
    TokenKind args[WIND_C_MAX_PARAMS];
} WindCCallback;

struct WindCSubscription {
    char *start, *stop;
    int validated;
    WindCCallback callback;
    WindCSubscription *next;
};

typedef struct {
    char tag[WIND_C_RECORD_NAME];
    int read_only;
} WindCPointer;

typedef struct {
    const char *name, *symbol;
    TokenKind result;
    int copy_string;
    int nargs;
    TokenKind args[WIND_C_MAX_PARAMS];
    unsigned char buffer_lengths[WIND_C_MAX_PARAMS];
    WindCCallback callbacks[WIND_C_MAX_PARAMS];
    const WindCRecord *result_record, *arg_records[WIND_C_MAX_PARAMS];
    const WindCResource *result_resource, *arg_resources[WIND_C_MAX_PARAMS];
    WindCPointer result_pointer, arg_pointers[WIND_C_MAX_PARAMS];
    int consumes_resource;
    const WindCSubscription *subscription;
    int stops_subscription;
    WindRange range;
} WindCFunction;

typedef struct {
    const char *name, *header, *library;
    const char *package_header, *package_archive;
    const char *runtime_header, *runtime_source;
    const WindCFunction *functions;
    const WindSource *source;
    WindRange header_range, library_range;
    int auto_header;
    WindCHeader *parsed_header;
    WindCOwnership *ownership;
    WindCResource *resources;
    WindCSubscription *subscriptions;
} WindCModule;

const WindCFunction *wind_c_function(const WindCModule *module, const char *name);
TokenKind wind_c_buffer_element(TokenKind type);
int wind_c_byte_buffer(TokenKind type);
int wind_c_has_callbacks(const WindCModule *module);
const char *wind_c_resource_name(const WindCResource *resource);
const WindCFunction *wind_c_resolve(const WindCModule *module, const char *name,
                                   WindDiagnostics *diags, const WindSource *source, WindRange range);
const WindCModule *wind_c_load(const char *name, const WindSource *entry,
                                const WindSource *source, WindRange range, WindDiagnostics *diags);
const WindCModule *wind_c_parse_binding(const char *name, const WindSource *source, WindDiagnostics *diags);
void wind_c_package_files(const WindCModule *module, const char *header, const char *archive);
void wind_c_free(const WindCModule *module);
void wind_c_emit_header(FILE *out, const WindCModule *module, int import_index);
void wind_c_emit_checks(FILE *out, const WindCModule *module, int import_index);

#endif
