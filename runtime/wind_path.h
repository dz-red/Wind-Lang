// SPDX-License-Identifier: GPL-3.0-only
// Дополнительное разрешение: LICENSES/Wind-Output-and-Runtime-Exception.txt.
#ifndef WIND_PATH_H
#define WIND_PATH_H

#include <stdio.h>
#ifdef _WIN32
#include <errno.h>
#include <stdlib.h>
#include <windows.h>

static inline wchar_t *wind_path_wide(const char *text) {
    int n = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, text, -1, NULL, 0);
    if (!n) return NULL;
    wchar_t *value = malloc((size_t)n * sizeof *value);
    if (value && !MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, text, -1, value, n)) {
        free(value);
        return NULL;
    }
    return value;
}

static inline char *wind_path_utf8(const wchar_t *text) {
    int n = WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, text, -1, NULL, 0, NULL, NULL);
    if (!n) return NULL;
    char *value = malloc((size_t)n);
    if (value && !WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, text, -1, value, n, NULL, NULL)) {
        free(value);
        return NULL;
    }
    return value;
}

static inline FILE *wind_fopen(const char *path, const char *mode) {
    wchar_t *p = wind_path_wide(path), *m = wind_path_wide(mode);
    FILE *f = NULL;
    if (p && m) f = _wfopen(p, m);
    else errno = EINVAL;
    free(p);
    free(m);
    return f;
}
#else
#define wind_fopen fopen
#endif
#endif
