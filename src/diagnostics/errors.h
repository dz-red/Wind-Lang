// SPDX-License-Identifier: GPL-3.0-only

#ifndef WIND_ERRORS_H
#define WIND_ERRORS_H

#include <stddef.h>
#include <stdio.h>

#define C_RST "\033[0m"
#define C_RED "\033[1;31m"
#define C_GRN "\033[1;32m"
#define C_YEL "\033[1;33m"
#define C_CYN "\033[1;36m"

extern const char *current_file;

typedef enum { DIAG_NORMAL, DIAG_COMPACT, DIAG_LEARN, DIAG_SIMPLE, DIAG_JSON } WindDiagMode;
typedef enum {
    WD_LEX = 1000, WD_PARSE = 1002,
    WD_RETURN = 2001, WD_CODEGEN = 2002, WD_INTERPOLATION = 2003, WD_UNINITIALIZED = 2004,
    WD_MODULE = 3001, WD_IO = 3002, WD_GCC = 3003, WD_NATIVE_CALL = 3004,
    WD_C_HEADER = 5003,
    WD_C_LIBRARY = 5004, WD_C_SIGNATURE = 5005,
    WD_TARGET_MODE = 6001, WD_TARGET_FEATURE = 6002, WD_TARGET_TYPE = 6003,
    WD_TARGET_PROFILE = 6004, WD_TARGET_OBJECT = 6005
} WindDiagCode;

typedef struct {
    int line, col, end_line, end_col;
} WindRange;

typedef struct WindSource {
    char *path, *text;
    struct WindSource *next;
    size_t size;
} WindSource;

typedef struct {
    WindDiagMode mode;
    unsigned count;
    WindSource *sources;
} WindDiagnostics;

typedef struct {
    WindDiagCode code;
    const WindSource *source;
    WindRange primary, secondary;
    const char *message, *title, *label, *secondary_label;
    const char *note, *explanation, *suggestions, *search_paths;
} WindDiagnostic;

WindSource *wind_source_open(WindDiagnostics *diags, const char *path);
WindSource *wind_source_read(WindDiagnostics *diags, const char *path, FILE *stream);
WindSource *wind_source_read_limit(WindDiagnostics *diags, const char *path, FILE *stream, size_t limit);
void wind_diag_emit(WindDiagnostics *diags, const WindDiagnostic *diag);
void wind_diag_summary(const WindDiagnostics *diags);
void wind_diag_free(WindDiagnostics *diags);
int wind_diag_mode(const char *value, WindDiagMode *mode);
int wind_diag_explain(const char *code);

#endif
