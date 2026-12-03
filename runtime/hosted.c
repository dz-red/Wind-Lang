// SPDX-License-Identifier: GPL-3.0-only
// Дополнительное разрешение: LICENSES/Wind-Output-and-Runtime-Exception.txt.

#include "hosted.h"
#include "hosted_numeric.h"
#include "wind_path.h"
#include <math.h>
#ifdef WIND_USE_BOEHM
#include <gc.h>
#define wind_str_alloc GC_MALLOC
#else
#include "strings_gc.h"
#endif
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

char *wstr_cat(const char *a, const char *b) {
    size_t la = strlen(a), lb = strlen(b);
    char *r = wind_str_alloc(la + lb + 1);
    memcpy(r, a, la);
    memcpy(r + la, b, lb + 1);
    return r;
}

char *wstr_build(const char *fmt, ...) {
    va_list a, b;
    va_start(a, fmt);
    va_copy(b, a);
    int n = vsnprintf(NULL, 0, fmt, a);
    va_end(a);
    char *r = wind_str_alloc((size_t)n + 1);
    vsnprintf(r, (size_t)n + 1, fmt, b);
    va_end(b);
    return r;
}

char *wstr_from_int(long value) { return wstr_build("%ld", value); }
char *wstr_from_frac(double value) { return wstr_build("%g", value); }
int wstr_to_int(const char *text) {
    int32_t result;
    if (!wind_parse_int32(text, &result)) {
        fputs("Wind: invalid or out-of-range integer string\n", stderr);
        exit(EXIT_FAILURE);
    }
    return result;
}

int wfrac_to_int(double value) {
    int32_t result;
    if (!wind_frac_to_int32(value, &result)) {
        fputs("Wind: frac to int conversion out of range\n", stderr);
        exit(EXIT_FAILURE);
    }
    return result;
}
double wstr_to_frac(const char *text) { return strtod(text, NULL); }

#ifdef WIND_USE_BOEHM
char *wstr_at(const char *text, int index) {
    if (!text || index < 0 || (size_t)index >= strlen(text)) {
        fprintf(stderr, "str index %d out of range\n", index);
        exit(1);
    }
    char *r = wind_str_alloc(2);
    r[0] = text[index];
    r[1] = 0;
    return r;
}
#endif

long _wtime_now(void) { return (long)time(NULL); }

double _wtime_clock(void) {
#ifdef _WIN32
    LARGE_INTEGER ticks, rate;
    if (!QueryPerformanceFrequency(&rate) || !QueryPerformanceCounter(&ticks)) return 0;
    return (double)ticks.QuadPart / (double)rate.QuadPart;
#else
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (double)ts.tv_sec + (double)ts.tv_nsec / 1e9;
#endif
}

void _wtime_sleep(double seconds) {
#ifdef _WIN32
    if (!isfinite(seconds) || seconds < 0 || seconds > 2147483647.0) return;
    while (seconds >= 86400.0) {
        Sleep(86400000);
        seconds -= 86400.0;
    }
    Sleep((DWORD)ceil(seconds * 1000.0));
#else
    struct timespec ts;
    ts.tv_sec = (time_t)seconds;
    ts.tv_nsec = (long)((seconds - (double)ts.tv_sec) * 1e9);
    nanosleep(&ts, NULL);
#endif
}

char *_wf_read(const char *path) {
    FILE *f = wind_fopen(path, "rb");
    if (!f) { fprintf(stderr, "file.read: cannot open %s\n", path); exit(1); }
    fseek(f, 0, SEEK_END);
    long size = ftell(f);
    fseek(f, 0, SEEK_SET);
    if (size < 0) size = 0;
    char *buf = wind_str_alloc((size_t)size + 1);
    buf[fread(buf, 1, (size_t)size, f)] = 0;
    fclose(f);
    return buf;
}

static void write_file(const char *path, const char *text, const char *mode, const char *operation) {
    FILE *f = wind_fopen(path, mode);
    if (!f) { fprintf(stderr, "file.%s: cannot open %s\n", operation, path); exit(1); }
    if (text) fputs(text, f);
    fclose(f);
}

void _wf_write(const char *path, const char *text) { write_file(path, text, "w", "write"); }
void _wf_append(const char *path, const char *text) { write_file(path, text, "a", "append"); }

int _wf_exists(const char *path) {
    FILE *f = wind_fopen(path, "r");
    if (!f) return 0;
    fclose(f);
    return 1;
}
