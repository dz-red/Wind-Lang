// SPDX-License-Identifier: GPL-3.0-only

#ifndef WIND_CIMPORTS_H
#define WIND_CIMPORTS_H

#include "lexer/lexer.h"
#include "diagnostics/errors.h"

enum { WIND_C_MAX_PARAMS = 16 };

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
    int worker_safe, serialized, transferable;
    int copy_string;
    int discard_result;
    int out_handle;
    int private_member;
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
    enum { WIND_LINK_ARTIFACT, WIND_LINK_SYSTEM } kind;
    char *name;
    char digest[65];
} WindNativeLink;

typedef struct {
    const char *name;
    const char *runtime_header, *runtime_source;
    const WindCFunction *functions;
    const WindSource *source;
    WindCResource *resources;
    WindCSubscription *subscriptions;
    WindCRecord *records;
    int nrecords, nlinks;
    WindNativeLink *links;
} WindCModule;

const WindCFunction *wind_c_function(const WindCModule *module, const char *name);
TokenKind wind_c_buffer_element(TokenKind type);
int wind_c_byte_buffer(TokenKind type);
int wind_c_has_callbacks(const WindCModule *module);
const char *wind_c_resource_name(const WindCResource *resource);
const char *wind_c_resource_close(const WindCResource *resource);
void wind_c_free(const WindCModule *module);
void wind_c_emit_header(FILE *out, const WindCModule *module, int import_index);
void wind_c_emit_checks(FILE *out, const WindCModule *module, int import_index);

#endif
