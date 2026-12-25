// SPDX-License-Identifier: GPL-3.0-only
#ifndef WIND_READER_H
#define WIND_READER_H
#include "ffi/cimports.h"

typedef struct WindCHeader WindCHeader;
typedef enum {
    C_HEADER_OK, C_HEADER_UNAVAILABLE, C_HEADER_NOT_FOUND, C_HEADER_INVALID,
    C_HEADER_NO_FUNCTION, C_HEADER_UNSUPPORTED
} WindCHeaderStatus;

/* Локальный обмен с процессом той же сборки, без указателей и путей в снимке. */
enum { WIND_READER_MAGIC = 0x57435201 };
typedef struct {
    unsigned magic;
    WindCHeaderStatus status;
    char detail[384];
} WindReaderReply;
typedef struct {
    WindCHeaderStatus status;
    int count;
    TokenKind result, args[WIND_C_MAX_PARAMS];
    WindCPointer pointer, pointers[WIND_C_MAX_PARAMS];
    WindCCallback callbacks[WIND_C_MAX_PARAMS];
    WindCRecord record, records[WIND_C_MAX_PARAMS];
} WindReaderSignature;
#endif
