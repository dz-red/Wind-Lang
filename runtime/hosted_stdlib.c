// SPDX-License-Identifier: GPL-3.0-only
// Дополнительное разрешение: LICENSES/Wind-Output-and-Runtime-Exception.txt.
#ifdef _WIN32
#define _CRT_RAND_S
#else
#define _POSIX_C_SOURCE 200809L
#ifdef __APPLE__
#define _DARWIN_C_SOURCE
#endif
#endif
#include "hosted_stdlib.h"
#include "hosted_alloc.h"
#include "wind_path.h"
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#ifdef _WIN32
#include <io.h>
#else
#include <sched.h>
#include <sys/stat.h>
#include <unistd.h>
#endif

static char *copy_text(const char *text, size_t count) {
    char *result = wind_str_alloc(count + 1);
    memcpy(result, text, count);
    result[count] = '\0';
    return result;
}

int _wstd_size(const char *text) {
    size_t size = strlen(text);
    if (size > INT_MAX) _wt_fatal("string exceeds the stdlib byte limit");
    return (int)size;
}

int _wstd_contains(const char *text, const char *part) { return strstr(text, part) != NULL; }

char *_wstd_slice(const char *text, int start, int count) {
    int size = _wstd_size(text);
    if (start < 0 || count < 0 || start > size || count > size - start)
        _wt_fatal("string slice is out of bounds");
    return copy_text(text + start, (size_t)count);
}

int _wstd_byte(const char *text, int index) {
    if (index < 0 || index >= _wstd_size(text)) _wt_fatal("byte index is out of bounds");
    return (unsigned char)text[index];
}

char *_wstd_hex(const char *text) {
    const char digits[] = "0123456789abcdef";
    size_t size = (size_t)_wstd_size(text);
    char *result = wind_str_alloc(2 * size + 1);
    for (size_t i = 0; i < size; i++) {
        unsigned char byte = (unsigned char)text[i];
        result[2 * i] = digits[byte >> 4];
        result[2 * i + 1] = digits[byte & 15];
    }
    result[2 * size] = '\0';
    return result;
}

int _wstd_random_int(int limit) {
    if (limit <= 0) _wt_fatal("random.int_below requires a positive limit");
    uint32_t bound = (uint32_t)limit, threshold = (0u - bound) % bound, value;
#ifndef _WIN32
    FILE *source = fopen("/dev/urandom", "rb");
    if (!source) _wt_fatal("cannot open the system random source");
#endif
    do {
#ifdef _WIN32
        unsigned int bits;
        if (rand_s(&bits)) _wt_fatal("cannot read the system random source");
        value = bits;
#else
        if (fread(&value, sizeof value, 1, source) != 1) {
            fclose(source);
            _wt_fatal("cannot read the system random source");
        }
#endif
    } while (value < threshold);
#ifndef _WIN32
    fclose(source);
#endif
    return (int)(value % bound);
}

static int separator(char c) {
#ifdef _WIN32
    if (c == '\\') return 1;
#endif
    return c == '/';
}

char *_wstd_basename(const char *path) {
    size_t end = strlen(path), start;
    while (end && separator(path[end - 1])) end--;
    for (start = end; start && !separator(path[start - 1]); start--) {}
    return copy_text(path + start, end - start);
}

char *_wstd_join(const char *dir, const char *name) {
    size_t left = (size_t)_wstd_size(dir), right = (size_t)_wstd_size(name);
    if (!left || !right) return copy_text(left ? dir : name, left + right);
    if (separator(name[0])
#ifdef _WIN32
        || (right >= 2 && name[1] == ':')
#endif
    ) return copy_text(name, right);
    int add = !separator(dir[left - 1]);
    if (left + right + add > INT_MAX) _wt_fatal("path exceeds the stdlib byte limit");
    char *result = wind_str_alloc(left + right + add + 1);
    memcpy(result, dir, left);
    if (add) result[left++] = '/';
    memcpy(result + left, name, right + 1);
    return result;
}

#ifdef _WIN32
static DWORD attributes(const char *path) {
    wchar_t *wide = wind_path_wide(path);
    DWORD attrs = wide ? GetFileAttributesW(wide) : INVALID_FILE_ATTRIBUTES;
    free(wide);
    return attrs;
}
#endif

int _wstd_exists(const char *path) {
#ifdef _WIN32
    return attributes(path) != INVALID_FILE_ATTRIBUTES;
#else
    struct stat s;
    return stat(path, &s) == 0;
#endif
}

int _wstd_is_dir(const char *path) {
#ifdef _WIN32
    DWORD attrs = attributes(path);
    return attrs != INVALID_FILE_ATTRIBUTES && (attrs & FILE_ATTRIBUTE_DIRECTORY) != 0;
#else
    struct stat s;
    return !stat(path, &s) && S_ISDIR(s.st_mode);
#endif
}

int _wstd_mkdir(const char *path) {
#ifdef _WIN32
    wchar_t *wide = wind_path_wide(path);
    int ok = wide && CreateDirectoryW(wide, NULL);
    free(wide);
    return ok;
#else
    return mkdir(path, 0777) == 0;
#endif
}

int _wstd_remove_file(const char *path) {
#ifdef _WIN32
    wchar_t *wide = wind_path_wide(path);
    int ok = wide && DeleteFileW(wide);
    free(wide);
    return ok;
#else
    return unlink(path) == 0;
#endif
}

char *_wstd_cwd(void) {
#ifdef _WIN32
    wchar_t path[4096];
    DWORD size = GetCurrentDirectoryW(4096, path);
    char *utf8 = size && size < 4096 ? wind_path_utf8(path) : NULL;
    if (!utf8) _wt_fatal("cannot read the current directory");
    char *result = copy_text(utf8, strlen(utf8));
    free(utf8);
    return result;
#else
    char path[4096];
    if (!getcwd(path, sizeof path)) _wt_fatal("cannot read the current directory");
    return copy_text(path, strlen(path));
#endif
}

char *_wstd_platform(void) {
#ifdef _WIN32
    return "windows";
#elif defined(__APPLE__)
    return "macos";
#elif defined(__linux__)
    return "linux";
#else
    return "other";
#endif
}

int _wstd_is_tty(void) {
#ifdef _WIN32
    return _isatty(_fileno(stdout)) != 0;
#else
    return isatty(STDOUT_FILENO) != 0;
#endif
}

int _wstd_cpus(void) {
#ifdef _WIN32
    DWORD count = GetActiveProcessorCount(ALL_PROCESSOR_GROUPS);
#else
    long count = sysconf(_SC_NPROCESSORS_ONLN);
#endif
    return count > 0 && count <= INT_MAX ? (int)count : 1;
}

void _wstd_yield(void) {
#ifdef _WIN32
    SwitchToThread();
#else
    sched_yield();
#endif
}
