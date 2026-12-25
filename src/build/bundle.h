// SPDX-License-Identifier: GPL-3.0-only
#ifndef WIND_BUNDLE_H
#define WIND_BUNDLE_H
#include "ast/ast.h"
#include "wndpkg/package.h"

enum { WIND_FILES = WPK_MAX_ARTIFACTS * WIND_MAX_NATIVE_IMPORTS };
typedef struct {
    char temp[WPK_PATH], libs[WPK_PATH], dest[WPK_PATH], option[128];
    char *files[WIND_FILES];
    const char *sources[WIND_FILES];
    const char *hashes[WIND_FILES];
    int count, shared, temporary_result;
} WindBundle;

char *wind_stage_library(WindBundle *b, const char *output, const char *path, const char *hash);
int wind_bundle_link(WindBundle *b, const char *output, char **args, int index, FILE *log);
void wind_bundle_clean(WindBundle *b);
#endif
